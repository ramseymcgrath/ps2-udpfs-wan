/*
 * DHCP client: one blocking exchange at module start (see dhcp.h).
 *
 * Threads:
 *   - caller (_start): builds and sends every message, waits for replies.
 *   - smap RX thread: dhcp_rx reads and parses a reply, then queues it
 *     (dhcp_state_t.q, tagged with the xid it matched). It never sends.
 * The queue is guarded by disabling interrupts, which keeps the RX thread
 * (woken by the adapter interrupt) from running during a push or pop.
 *
 * Buffers are allocated for the exchange and freed afterwards, so the client
 * costs no resident RAM beyond its code.
 */
#include <intrman.h>
#include <sysmem.h>
#include <sysclib.h>
#include <thbase.h>

#include "dhcp.h"
#include "main.h"
#include "ministack_arp.h"
#include "ministack_ip.h"
#include "ministack_udp.h"
#include "ms_xfer.h"
#include "smap.h"

#define RXQ_LEN 4 /* replies waiting for the caller, more are dropped */

/* Everything the exchange needs, allocated for it: no resident RAM.
 * Message buffers as ms_xfer.h describes: tx + 2 and rx + 2 hold a message
 * whose bytes from the third on are 4-byte aligned. */
typedef struct
{
    udp_packet_t pkt;
    uint8_t tx[2 + DHCP_MIN_MSG + 2] MS_XFER_BUF;
    uint8_t rx[2 + DHCP_MAX_MSG + 4] MS_XFER_BUF;
    struct
    {
        dhcp_reply_t r;
        uint32_t xid; /* transaction the reply was parsed for */
    } q[RXQ_LEN];
    unsigned int q_head, q_count;
    udp_socket_t *sock;
    volatile uint32_t xid;
    uint8_t mac[6];
} dhcp_state_t;
MS_XFER_CHECK(dhcp_state_t, tx);
MS_XFER_CHECK(dhcp_state_t, rx);

static dhcp_state_t *g_s; /* non-NULL while an exchange runs */

static int dhcp_rx(udp_socket_t *socket, void *arg, const uint8_t *hdr, uint16_t hdr_len)
{
    dhcp_state_t *s = g_s;
    dhcp_reply_t r;
    uint32_t xid;
    uint16_t n;
    int st;

    (void)socket;
    (void)arg;

    if (s == NULL)
        return -1;
    xid = s->xid; /* a reply parsed for an older xid is dropped at pop */
    n = ms_xfer_recv(hdr, hdr_len, DHCP_SERVER_PORT, DHCP_OPTS_OFF, DHCP_MAX_MSG, &s->rx[2]);
    if (n == 0 || dhcp_parse(&s->rx[2], n, xid, s->mac, &r) != 0)
        return -1;

    CpuSuspendIntr(&st);
    if (s->q_count < RXQ_LEN) {
        unsigned int slot = (s->q_head + s->q_count) % RXQ_LEN;
        s->q[slot].r = r;
        s->q[slot].xid = xid;
        s->q_count++;
    }
    CpuResumeIntr(st);
    return 0;
}

/* Take the oldest queued reply for the current transaction. */
static int dhcp_pop(dhcp_reply_t *out)
{
    dhcp_state_t *s = g_s;
    int st, ok = 0;

    CpuSuspendIntr(&st);
    while (s->q_count > 0) {
        unsigned int slot = s->q_head;
        s->q_head = (s->q_head + 1) % RXQ_LEN;
        s->q_count--;
        if (s->q[slot].xid == s->xid) {
            *out = s->q[slot].r;
            ok = 1;
            break;
        }
    }
    CpuResumeIntr(st);
    return ok;
}

static void dhcp_send(uint8_t type, uint32_t req_ip, uint32_t server_id, uint32_t t0)
{
    dhcp_state_t *s = g_s;
    uint32_t secs = (ms_now_ms() - t0) / 1000;
    int n;

    n = dhcp_build(&s->tx[2], sizeof(s->tx) - 2, type, s->xid,
                   secs > 0xffff ? 0xffff : (uint16_t)secs, s->mac, req_ip, server_id);
    /* Our address is 0.0.0.0 here, which udp_packet_init puts in the source */
    if (n > 0)
        ms_xfer_send(s->sock, &s->pkt, 0xFFFFFFFF, DHCP_SERVER_PORT, &s->tx[2], (uint16_t)n);
}

/* Wait up to timeout_ms for a reply of type want (or a NAK when nak_ok).
 * server != 0: ignore replies that name another server (RFC 2131 4.4.1:
 * after SELECTING, only the chosen server's ACK/NAK counts). */
static int dhcp_wait(uint8_t want, int nak_ok, uint32_t server, uint32_t timeout_ms,
                     dhcp_reply_t *out)
{
    uint32_t start = ms_now_ms();

    for (;;) {
        /* Checked before the timeout so a reply that arrived during the
         * last sleep is taken instead of triggering another retransmit */
        if (dhcp_pop(out)) {
            if (server != 0 && out->server_id != 0 && out->server_id != server)
                continue;
            if (out->type == want || (nak_ok && out->type == DHCPNAK))
                return out->type;
            continue; /* e.g. a second OFFER while waiting for the ACK */
        }
        if (ms_now_ms() - start >= timeout_ms)
            return -1;
        DelayThread(10 * 1000);
    }
}

static void new_xid(void)
{
    dhcp_state_t *s = g_s;
    int st;

    CpuSuspendIntr(&st);
    s->xid = (s->xid * 1103515245u + 12345u) ^ ms_now_ms();
    s->q_count = 0;
    CpuResumeIntr(st);
}

/* RFC 2131 4.1 suggests 4, 8, 16... s, but a console waiting at boot wants
 * faster first retries. Total: 15 s for DISCOVER, 7 s for REQUEST. */
static const uint16_t discover_ms[] = {1000, 2000, 4000, 4000, 4000};
static const uint16_t request_ms[]  = {1000, 2000, 4000};
#define MAX_RESTARTS 3

static int dhcp_run(uint32_t prev_ip, dhcp_reply_t *lease)
{
    uint32_t t0 = ms_now_ms();
    dhcp_reply_t offer, r;
    unsigned int i, cycle;

    if (prev_ip != 0) {
        /* INIT-REBOOT: confirm the previous address. On NAK or silence, fall
         * back to DISCOVER. */
        new_xid();
        for (i = 0; i < 2; i++) {
            int t;
            dhcp_send(DHCPREQUEST, prev_ip, 0, t0);
            t = dhcp_wait(DHCPACK, 1, 0, request_ms[i], &r);
            if (t == DHCPACK && r.yiaddr == prev_ip) {
                *lease = r;
                return 0;
            }
            if (t >= 0)
                break; /* NAK, or an ACK for another address */
        }
        M_PRINTF("dhcp: previous address not confirmed\n");
    }

    for (cycle = 0; cycle < MAX_RESTARTS; cycle++) {
        int got_offer = 0;

        new_xid();
        for (i = 0; i < sizeof(discover_ms) / sizeof(discover_ms[0]); i++) {
            dhcp_send(DHCPDISCOVER, 0, 0, t0);
            if (dhcp_wait(DHCPOFFER, 0, 0, discover_ms[i], &offer) == DHCPOFFER) {
                got_offer = 1;
                break;
            }
        }
        if (!got_offer) {
            M_PRINTF("dhcp: no offer\n");
            return -1;
        }

        for (i = 0; i < sizeof(request_ms) / sizeof(request_ms[0]); i++) {
            int t;
            dhcp_send(DHCPREQUEST, offer.yiaddr, offer.server_id, t0);
            t = dhcp_wait(DHCPACK, 1, offer.server_id, request_ms[i], &r);
            if (t == DHCPACK && r.yiaddr == offer.yiaddr) {
                if (r.server_id == 0)
                    r.server_id = offer.server_id;
                *lease = r;
                return 0;
            }
            if (t == DHCPNAK)
                break;
        }
        M_PRINTF("dhcp: request not acknowledged, restarting\n");
    }
    return -1;
}

int dhcp_acquire(uint32_t prev_ip, dhcp_reply_t *lease)
{
    uint32_t old_ip = ms_ip_get_ip();
    dhcp_state_t *s;
    dhcp_reply_t r;
    int ret, st;

    /* sysmem is not thread safe */
    CpuSuspendIntr(&st);
    s = AllocSysMemory(ALLOC_FIRST, sizeof(*s), NULL);
    CpuResumeIntr(st);
    if (s == NULL) {
        M_PRINTF("dhcp: out of memory\n");
        return -1;
    }
    memset(s, 0, sizeof(*s));

    SMAPGetMACAddress(s->mac);
    s->xid = ((uint32_t)s->mac[2] << 24) | ((uint32_t)s->mac[3] << 16) |
             ((uint32_t)s->mac[4] << 8) | s->mac[5];
    /* Set before the bind: dhcp_rx may run as soon as the port is bound */
    g_s = s;
    s->sock = udp_bind(DHCP_CLIENT_PORT, dhcp_rx, NULL);
    ret = -1;
    if (s->sock == NULL) {
        M_PRINTF("dhcp: no free UDP port slot\n");
    } else {
        ms_ip_set_ip(0);
        ret = dhcp_run(prev_ip, &r);
        if (ret == 0)
            ms_ip_set_ip(r.yiaddr);

        udp_unbind(s->sock);
        /* dhcp_rx runs in the smap RX thread while it holds the adapter's TX
         * lock. Sending anything waits for that lock, so once this returns no
         * dhcp_rx is still running, and none can start with the port unbound.
         * The frame is a gratuitous ARP for the leased address. On failure our
         * address is still 0.0.0.0 here, so it claims nothing. */
        arp_announce();
    }
    g_s = NULL;
    CpuSuspendIntr(&st);
    FreeSysMemory(s);
    CpuResumeIntr(st);

    if (ret != 0) {
        ms_ip_set_ip(old_ip);
        return -1;
    }

    ms_print_ip("dhcp: ", "address", "", r.yiaddr);
    if (r.mask)
        ms_print_ip("dhcp: ", "netmask", "", r.mask);
    if (r.router)
        ms_print_ip("dhcp: ", "router ", "", r.router);
    if (r.dns)
        ms_print_ip("dhcp: ", "dns    ", "", r.dns);
    ms_print_ip("dhcp: ", "server ", "", r.server_id);
    M_PRINTF("dhcp: lease %u s (not renewed)\n", (unsigned)r.lease_s);
    if (r.lease_s != 0 && r.lease_s < DHCP_SHORT_LEASE_S)
        M_PRINTF("dhcp: WARNING: %u min lease is not renewed; for long sessions "
                 "reserve this address on the DHCP server or use a static ip=\n",
                 (unsigned)(r.lease_s / 60));
    if (lease)
        *lease = r;
    return 0;
}
