/*
 * Host test of the DHCP client exchange in dhcp.c. The IOP and ministack
 * calls it makes are faked here: a fake clock that DelayThread advances, a
 * fake UDP layer that records what the client sends, and a scripted DHCP
 * server whose replies are delivered through the client's RX handler, the
 * way the smap RX thread would.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* macOS libc defines these as macros, ministack has its own inline ones */
#undef htons
#undef ntohs
#undef htonl
#undef ntohl

#include "check.h"
#include "dhcp.h"
#include "ministack_arp.h"
#include "ministack_ip.h"
#include "ministack_udp.h"
#include "smap.h"
#include "sysmem.h"
#include "thbase.h"

static const uint8_t MAC[6] = {0x00, 0x15, 0xc1, 0xaa, 0xbb, 0xcc};
#define SERVER   0xc0a80301u
#define OFFERED  0xc0a80332u
#define DEFAULT  0xc0a8010au

/* ---- fake IOP ---- */

static uint64_t now_us;
static int allocs;
int stub_intr_off;

void *AllocSysMemory(int mode, int size, void *ptr)
{
    (void)mode;
    (void)ptr;
    CHECK(stub_intr_off);
    allocs++;
    return malloc(size);
}

int FreeSysMemory(void *ptr)
{
    CHECK(stub_intr_off);
    allocs--;
    free(ptr);
    return 0;
}

void GetSystemTime(iop_sys_clock_t *clk)
{
    clk->lo = (u32)now_us;
    clk->hi = (u32)(now_us >> 32);
}

void SysClock2USec(iop_sys_clock_t *clk, u32 *sec, u32 *usec)
{
    uint64_t t = ((uint64_t)clk->hi << 32) | clk->lo;
    *sec = (u32)(t / 1000000);
    *usec = (u32)(t % 1000000);
}

int SMAPGetMACAddress(uint8_t *buffer)
{
    memcpy(buffer, MAC, 6);
    return 0;
}

/* The frame being "received": 44-byte header, then the DHCP message from
 * its third byte. The rest is 0xee, like stale FIFO contents. */
static uint8_t fifo[44 + DHCP_MAX_MSG + 64];

void smap_fifo_read(uint16_t offset, void *dst, uint32_t bytes)
{
    CHECK_EQ(offset, 44);
    CHECK(bytes % 4 == 0);
    CHECK(offset + bytes <= sizeof(fifo));
    memcpy(dst, &fifo[offset], bytes);
}

/* ---- fake ministack ---- */

static uint32_t my_ip;
void ms_ip_set_ip(uint32_t ip) { my_ip = ip; }
uint32_t ms_ip_get_ip(void) { return my_ip; }

static udp_socket_t sock;
static int bound;

udp_socket_t *udp_bind(uint16_t port_src, udp_port_handler handler, void *handler_arg)
{
    if (bound)
        return NULL;
    bound = 1;
    sock.port_src = port_src;
    sock.handler = handler;
    sock.handler_arg = handler_arg;
    return &sock;
}

void udp_unbind(udp_socket_t *socket)
{
    CHECK(socket == &sock);
    bound = 0;
    sock.handler = NULL;
}

static int announces, announce_while_bound;
static uint32_t announce_ip;
void arp_announce(void)
{
    announces++;
    announce_ip = my_ip;
    if (bound)
        announce_while_bound = 1;
}

/* Every message the client sent */
typedef struct
{
    uint8_t type;
    uint32_t xid, req_ip, server_id, src_ip, dst_ip;
    uint16_t dst_port, src_port;
    uint64_t at_us;
} sent_t;
static sent_t sent[64];
static int nsent;

static uint32_t init_src_ip, init_dst_ip;
static uint16_t init_dst_port;

void udp_packet_init(udp_packet_t *pkt, uint32_t ip_dst, uint16_t port_dst)
{
    (void)pkt;
    init_src_ip = my_ip;
    init_dst_ip = ip_dst;
    init_dst_port = port_dst;
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

static void server_on(const sent_t *s); /* the scenario's server */

int udp_packet_send_ll(udp_socket_t *socket, udp_packet_t *pkt, uint16_t pktdatasize,
                       const void *data, uint16_t datasize)
{
    uint8_t m[DHCP_MAX_MSG];
    sent_t *s;
    int i;

    CHECK_EQ(pktdatasize, 2);
    CHECK(((uintptr_t)data & 3) == 0); /* smap copies 32-bit words */
    CHECK(2 + datasize <= (int)sizeof(m));
    memcpy(m, &pkt->align, 2);
    memcpy(&m[2], data, datasize);
    if (nsent >= 64)
        return -1;
    s = &sent[nsent++];
    memset(s, 0, sizeof(*s));
    s->xid = rd32(&m[4]);
    s->src_ip = init_src_ip;
    s->dst_ip = init_dst_ip;
    s->dst_port = init_dst_port;
    s->src_port = socket->port_src;
    s->at_us = now_us;
    for (i = DHCP_OPTS_OFF; i < 2 + datasize && m[i] != 255;) {
        if (m[i] == 0) {
            i++;
            continue;
        }
        if (m[i] == 53)
            s->type = m[i + 2];
        if (m[i] == 50)
            s->req_ip = rd32(&m[i + 2]);
        if (m[i] == 54)
            s->server_id = rd32(&m[i + 2]);
        i += 2 + m[i + 1];
    }
    server_on(s);
    return 0;
}

/* ---- scripted server: queued replies ---- */

typedef struct
{
    uint64_t at_us;
    uint8_t m[DHCP_MAX_MSG];
    int len;
    uint16_t src_port;
    int udp_len_extra; /* claim a UDP length beyond the IP datagram */
} reply_t;
static reply_t queue[16];
static int nqueue;

static reply_t *reply_new(uint32_t delay_ms, uint32_t xid, uint8_t type, uint32_t yiaddr)
{
    reply_t *r = &queue[nqueue++];
    memset(r, 0, sizeof(*r));
    r->at_us = now_us + (uint64_t)delay_ms * 1000;
    r->src_port = 67;
    r->m[0] = 2;
    r->m[1] = 1;
    r->m[2] = 6;
    wr32(&r->m[4], xid);
    wr32(&r->m[16], yiaddr);
    memcpy(&r->m[28], MAC, 6);
    r->m[236] = 99;
    r->m[237] = 130;
    r->m[238] = 83;
    r->m[239] = 99;
    r->len = DHCP_OPTS_OFF;
    r->m[r->len++] = 53;
    r->m[r->len++] = 1;
    r->m[r->len++] = type;
    r->m[r->len++] = 54;
    r->m[r->len++] = 4;
    wr32(&r->m[r->len], SERVER);
    r->len += 4;
    r->m[r->len++] = 51;
    r->m[r->len++] = 4;
    wr32(&r->m[r->len], 3600);
    r->len += 4;
    r->m[r->len++] = 255;
    if (r->len < 300)
        r->len = 300;
    return r;
}

/* option 54 sits right after the 3-byte option 53 in reply_new */
static void set_server(reply_t *r, uint32_t sid)
{
    wr32(&r->m[DHCP_OPTS_OFF + 3 + 2], sid);
}

static void deliver(const reply_t *r)
{
    udp_packet_t hdr;

    memset(&hdr, 0, sizeof(hdr));
    hdr.ip.hlen = 0x45;
    hdr.ip.proto = 0x11;
    hdr.udp.port_src = htons(r->src_port);
    hdr.udp.port_dst = htons(68);
    hdr.ip.len = htons(20 + 8 + r->len);
    hdr.udp.len = htons(8 + r->len + r->udp_len_extra);
    memcpy(&hdr.align, r->m, 2);

    memset(fifo, 0xee, sizeof(fifo));
    memcpy(fifo, &hdr, 44);
    memcpy(&fifo[44], &r->m[2], r->len - 2);
    if (bound && sock.handler)
        sock.handler(&sock, sock.handler_arg, (const uint8_t *)&hdr, 44);
}

int DelayThread(int usec)
{
    int i;
    CHECK(!stub_intr_off);
    now_us += usec;
    for (i = 0; i < nqueue; i++) {
        if (queue[i].at_us <= now_us) {
            reply_t r = queue[i];
            memmove(&queue[i], &queue[i + 1], (nqueue - i - 1) * sizeof(queue[0]));
            nqueue--;
            i--;
            deliver(&r);
        }
    }
    return 0;
}

/* ---- scenarios ---- */

static enum {
    SRV_NORMAL,
    SRV_SILENT,
    SRV_DROP_FIRST_DISCOVERS,
    SRV_NAK_FIRST_REQUEST,
    SRV_REBOOT_ACK,
    SRV_REBOOT_NAK,
    SRV_NOISE,
    SRV_ACK_OTHER_ADDR,
    SRV_SLOW_OFFER,
    SRV_ROGUE_ACK,
    SRV_BURST,
    SRV_BAD_UDP_LEN,
    SRV_LATE_OLD_XID,
} scenario;
static uint32_t first_xid;
static int discovers, requests;

static void server_on(const sent_t *s)
{
    if (s->type == DHCPDISCOVER)
        discovers++;
    if (s->type == DHCPREQUEST)
        requests++;

    switch (scenario) {
        case SRV_SILENT:
            return;
        case SRV_DROP_FIRST_DISCOVERS:
            if (s->type == DHCPDISCOVER && discovers <= 2)
                return;
            break;
        case SRV_NAK_FIRST_REQUEST:
            if (s->type == DHCPREQUEST && requests == 1) {
                reply_new(5, s->xid, DHCPNAK, 0);
                return;
            }
            break;
        case SRV_REBOOT_ACK:
        case SRV_REBOOT_NAK:
            if (s->type == DHCPREQUEST && s->server_id == 0) { /* INIT-REBOOT */
                if (scenario == SRV_REBOOT_ACK)
                    reply_new(5, s->xid, DHCPACK, s->req_ip);
                else
                    reply_new(5, s->xid, DHCPNAK, 0);
                return;
            }
            break;
        case SRV_NOISE:
            /* replies the client must ignore, ahead of the real ones */
            reply_new(1, s->xid + 1, DHCPOFFER, 0x0a000001);              /* other xid */
            reply_new(2, s->xid, DHCPOFFER, 0x0a000002)->src_port = 6767; /* not from port 67 */
            break;
        case SRV_SLOW_OFFER:
            /* dnsmasq pings an address for up to 3 s before offering it,
             * and does not answer the retries meanwhile */
            if (s->type == DHCPDISCOVER) {
                if (discovers == 1)
                    reply_new(3000, s->xid, DHCPOFFER, OFFERED);
                return;
            }
            break;
        case SRV_ROGUE_ACK:
            /* another server ACKs the same address before the chosen one */
            if (s->type == DHCPREQUEST) {
                set_server(reply_new(2, s->xid, DHCPACK, OFFERED), 0x0a0a0a0a);
                set_server(reply_new(3, s->xid, DHCPNAK, 0), 0x0a0a0a0a);
                reply_new(20, s->xid, DHCPACK, OFFERED);
                return;
            }
            break;
        case SRV_BURST:
            /* a duplicate OFFER and the ACK land within one 10 ms poll */
            if (s->type == DHCPREQUEST) {
                reply_new(1, s->xid, DHCPOFFER, OFFERED);
                reply_new(2, s->xid, DHCPACK, OFFERED);
                return;
            }
            break;
        case SRV_BAD_UDP_LEN:
            /* first OFFER claims more UDP payload than the IP datagram holds */
            if (s->type == DHCPDISCOVER && discovers == 1) {
                reply_new(20, s->xid, DHCPOFFER, OFFERED)->udp_len_extra = 100;
                return;
            }
            break;
        case SRV_LATE_OLD_XID:
            /* INIT-REBOOT goes unanswered, then its NAK arrives during DISCOVER */
            if (s->type == DHCPREQUEST && s->server_id == 0) {
                if (requests == 1) {
                    first_xid = s->xid;
                    reply_new(3500, s->xid, DHCPNAK, 0);
                }
                return;
            }
            if (s->type == DHCPDISCOVER) {
                reply_new(600, s->xid, DHCPOFFER, OFFERED);
                return;
            }
            break;
        case SRV_ACK_OTHER_ADDR:
            if (s->type == DHCPREQUEST) {
                reply_new(5, s->xid, DHCPACK, OFFERED + 1);
                return;
            }
            break;
        default:
            break;
    }

    if (s->type == DHCPDISCOVER)
        reply_new(20, s->xid, DHCPOFFER, OFFERED);
    else if (s->type == DHCPREQUEST)
        reply_new(20, s->xid, DHCPACK, s->req_ip);
}

static void reset(int sc)
{
    scenario = sc;
    now_us = 1000000;
    allocs = 0;
    my_ip = DEFAULT;
    bound = 0;
    announces = 0;
    announce_while_bound = 0;
    announce_ip = 0xffffffff;
    nsent = 0;
    nqueue = 0;
    discovers = requests = 0;
}

static void check_common_end(void)
{
    CHECK_EQ(allocs, 0);              /* buffers freed */
    CHECK_EQ(bound, 0);               /* port 68 released */
    CHECK_EQ(announces, 1);
    CHECK_EQ(announce_while_bound, 0); /* quiesce after unbind */
}

static void check_sent_shape(void)
{
    int i;
    for (i = 0; i < nsent; i++) {
        CHECK_EQ(sent[i].src_ip, 0);
        CHECK_EQ(sent[i].dst_ip, 0xffffffff);
        CHECK_EQ(sent[i].dst_port, 67);
        CHECK_EQ(sent[i].src_port, 68);
    }
}

static void test_normal(void)
{
    dhcp_reply_t l;

    reset(SRV_NORMAL);
    CHECK_EQ(dhcp_acquire(0, &l), 0);
    CHECK_EQ(my_ip, OFFERED);
    CHECK_EQ(l.yiaddr, OFFERED);
    CHECK_EQ(l.server_id, SERVER);
    CHECK_EQ(l.lease_s, 3600);
    CHECK_EQ(nsent, 2);
    CHECK_EQ(sent[0].type, DHCPDISCOVER);
    CHECK_EQ(sent[1].type, DHCPREQUEST);
    CHECK_EQ(sent[1].req_ip, OFFERED);
    CHECK_EQ(sent[1].server_id, SERVER);
    CHECK_EQ(sent[0].xid, sent[1].xid);
    CHECK_EQ(announce_ip, OFFERED);
    check_sent_shape();
    check_common_end();
}

static void test_no_server(void)
{
    uint64_t t0;

    reset(SRV_SILENT);
    t0 = now_us;
    CHECK_EQ(dhcp_acquire(0, NULL), -1);
    CHECK_EQ(my_ip, DEFAULT); /* restored */
    CHECK_EQ(nsent, 5);       /* DISCOVER x5 */
    CHECK((now_us - t0) / 1000 >= 15000);
    CHECK((now_us - t0) / 1000 <= 15200);
    CHECK_EQ(announce_ip, 0); /* the quiesce frame claimed no address */
    check_sent_shape();
    check_common_end();
}

static void test_retry_timing(void)
{
    reset(SRV_DROP_FIRST_DISCOVERS);
    CHECK_EQ(dhcp_acquire(0, NULL), 0);
    CHECK_EQ(my_ip, OFFERED);
    CHECK_EQ(nsent, 4); /* 3 DISCOVER + REQUEST */
    /* backoff 1 s then 2 s (+ at most one 10 ms poll each) */
    CHECK(sent[1].at_us - sent[0].at_us >= 1000000 && sent[1].at_us - sent[0].at_us <= 1010000);
    CHECK(sent[2].at_us - sent[1].at_us >= 2000000 && sent[2].at_us - sent[1].at_us <= 2010000);
    check_common_end();
}

static void test_nak_restarts(void)
{
    reset(SRV_NAK_FIRST_REQUEST);
    CHECK_EQ(dhcp_acquire(0, NULL), 0);
    CHECK_EQ(my_ip, OFFERED);
    CHECK_EQ(nsent, 4); /* DISCOVER REQUEST(NAK) DISCOVER REQUEST */
    CHECK_EQ(sent[2].type, DHCPDISCOVER);
    CHECK(sent[2].xid != sent[0].xid); /* new transaction */
    check_common_end();
}

static void test_init_reboot_ack(void)
{
    reset(SRV_REBOOT_ACK);
    CHECK_EQ(dhcp_acquire(0xc0a80377u, NULL), 0);
    CHECK_EQ(my_ip, 0xc0a80377u);
    CHECK_EQ(nsent, 1);
    CHECK_EQ(sent[0].type, DHCPREQUEST);
    CHECK_EQ(sent[0].req_ip, 0xc0a80377u);
    CHECK_EQ(sent[0].server_id, 0);
    check_common_end();
}

static void test_init_reboot_nak(void)
{
    reset(SRV_REBOOT_NAK);
    CHECK_EQ(dhcp_acquire(0xc0a80377u, NULL), 0);
    CHECK_EQ(my_ip, OFFERED);
    CHECK_EQ(nsent, 3); /* REQUEST(NAK) DISCOVER REQUEST */
    CHECK_EQ(sent[1].type, DHCPDISCOVER);
    check_common_end();
}

static void test_init_reboot_silent(void)
{
    reset(SRV_SILENT);
    CHECK_EQ(dhcp_acquire(0xc0a80377u, NULL), -1);
    CHECK_EQ(nsent, 2 + 5); /* 2 INIT-REBOOT REQUESTs, then 5 DISCOVERs */
    CHECK_EQ(sent[2].type, DHCPDISCOVER);
    CHECK_EQ(my_ip, DEFAULT);
    check_common_end();
}

static void test_ignores_noise(void)
{
    reset(SRV_NOISE);
    CHECK_EQ(dhcp_acquire(0, NULL), 0);
    CHECK_EQ(my_ip, OFFERED);
    check_common_end();
}

static void test_ack_for_other_address(void)
{
    reset(SRV_ACK_OTHER_ADDR);
    CHECK_EQ(dhcp_acquire(0, NULL), -1); /* never accepted, restarts run out */
    CHECK_EQ(my_ip, DEFAULT);
    CHECK_EQ(discovers, 3);
    check_common_end();
}

static void test_slow_offer(void)
{
    uint64_t t0;

    reset(SRV_SLOW_OFFER);
    t0 = now_us;
    CHECK_EQ(dhcp_acquire(0, NULL), 0);
    CHECK_EQ(my_ip, OFFERED);
    CHECK_EQ(discovers, 2);                    /* at 0 s and 1 s, the offer lands at 3 s */
    CHECK_EQ(sent[nsent - 1].type, DHCPREQUEST);
    CHECK_EQ(sent[nsent - 1].xid, sent[0].xid); /* retries keep the xid */
    CHECK((now_us - t0) / 1000 < 3200);
    check_common_end();
}

static void test_rogue_server_ignored(void)
{
    dhcp_reply_t l;

    reset(SRV_ROGUE_ACK);
    CHECK_EQ(dhcp_acquire(0, &l), 0);
    CHECK_EQ(my_ip, OFFERED);
    CHECK_EQ(l.server_id, SERVER); /* not the rogue's */
    CHECK_EQ(nsent, 2);            /* the rogue NAK did not restart */
    check_common_end();
}

static void test_burst_not_dropped(void)
{
    uint64_t t0;

    reset(SRV_BURST);
    t0 = now_us;
    CHECK_EQ(dhcp_acquire(0, NULL), 0);
    CHECK_EQ(nsent, 2);                       /* no REQUEST retransmit */
    CHECK((now_us - t0) / 1000 < 200);
    check_common_end();
}

static void test_bad_udp_len_ignored(void)
{
    reset(SRV_BAD_UDP_LEN);
    CHECK_EQ(dhcp_acquire(0, NULL), 0);
    CHECK_EQ(discovers, 2); /* the bogus OFFER was dropped, the retry's taken */
    CHECK_EQ(my_ip, OFFERED);
    check_common_end();
}

static void test_late_reply_for_old_xid(void)
{
    reset(SRV_LATE_OLD_XID);
    CHECK_EQ(dhcp_acquire(0xc0a80377u, NULL), 0);
    CHECK_EQ(my_ip, OFFERED);
    CHECK(sent[nsent - 1].xid != first_xid);
    CHECK_EQ(sent[nsent - 1].type, DHCPREQUEST); /* not restarted by the stale NAK */
    CHECK_EQ(discovers, 1);
    check_common_end();
}

int main(void)
{
    RUN(test_normal);
    RUN(test_no_server);
    RUN(test_retry_timing);
    RUN(test_nak_restarts);
    RUN(test_init_reboot_ack);
    RUN(test_init_reboot_nak);
    RUN(test_init_reboot_silent);
    RUN(test_ignores_noise);
    RUN(test_ack_for_other_address);
    RUN(test_slow_offer);
    RUN(test_rogue_server_ignored);
    RUN(test_burst_not_dropped);
    RUN(test_bad_udp_len_ignored);
    RUN(test_late_reply_for_old_xid);
    return DONE("test_dhcp_client");
}
