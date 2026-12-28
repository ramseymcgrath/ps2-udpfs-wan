/*
 * DNS stub resolver: one blocking lookup at a time (see dns.h).
 *
 * Threads:
 *   - caller: sends the query and its retransmits, waits for the answer.
 *   - smap RX thread: dns_rx reads and parses a reply and stores the result.
 *     It never sends.
 * Shared state is guarded by disabling interrupts, which keeps the RX thread
 * (woken by the adapter interrupt) from running meanwhile.
 *
 * Buffers are allocated per lookup and freed afterwards, so the resolver
 * costs no resident RAM beyond its code: ministack stays loaded in-game.
 */
#include <intrman.h>
#include <stdint.h>
#include <sysmem.h>
#include <sysclib.h>
#include <thbase.h>

#include "dns.h"
#include "main.h"
#include "ministack_ip.h"
#include "ministack_udp.h"
#include "ms_xfer.h"
#include "smap.h"

/* Everything a lookup needs, allocated for it: no resident RAM but the
 * server address and g_b. Message buffers as ms_xfer.h describes. */
typedef struct
{
    udp_packet_t pkt;
    uint8_t tx[2 + DNS_MAX_QUERY + 2] MS_XFER_BUF;
    uint8_t rx[2 + DNS_MAX_MSG + 4] MS_XFER_BUF;
    const char *name;
    uint32_t ip;
    volatile int result; /* DNS_NOT_OURS until a reply is parsed */
    volatile int in_rx;  /* dns_rx is using this */
    uint16_t id;
} dns_bufs_t;
MS_XFER_CHECK(dns_bufs_t, tx);
MS_XFER_CHECK(dns_bufs_t, rx);

/* Wait after each send, 10 s in all */
static const uint16_t wait_ms[] = {1000, 2000, 3000, 4000};

static uint32_t g_server;
static dns_bufs_t *g_b; /* non-NULL while a lookup runs */

void dns_set_server(uint32_t server)
{
    g_server = server;
}

uint32_t dns_get_server(void)
{
    return g_server;
}

static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static int dns_rx(udp_socket_t *socket, void *arg, const uint8_t *hdr, uint16_t hdr_len)
{
    const udp_packet_t *p = (const udp_packet_t *)hdr;
    uint32_t src, ip = 0;
    uint16_t n;
    dns_bufs_t *b;
    int st, r;

    (void)socket;
    (void)arg;

    CpuSuspendIntr(&st);
    b = g_b;
    if (b != NULL)
        b->in_rx = 1;
    CpuResumeIntr(st);
    if (b == NULL)
        return -1;

    r = DNS_NOT_OURS;
    src = ((uint32_t)p->ip.addr_src.addr[0] << 24) | ((uint32_t)p->ip.addr_src.addr[1] << 16) |
          ((uint32_t)p->ip.addr_src.addr[2] << 8) | p->ip.addr_src.addr[3];
    /* Only from the server we asked, port 53. A reply over DNS_MAX_MSG is
     * cut, so its answer may be lost. */
    if (hdr_len >= MS_XFER_PRE_READ && src == g_server &&
        (n = ms_xfer_recv(hdr, hdr_len, DNS_PORT, 12, DNS_MAX_MSG, &b->rx[2])) != 0) {
        r = dns_parse(&b->rx[2], n, b->id, b->name, &ip);
        if (r != DNS_NOT_OURS) {
            CpuSuspendIntr(&st);
            if (b->result == DNS_NOT_OURS) {
                b->ip = ip;
                b->result = r;
            }
            CpuResumeIntr(st);
        }
    }
    b->in_rx = 0;
    return r == DNS_NOT_OURS ? -1 : 0;
}

int dns_resolve(const char *name, uint32_t *ip)
{
    udp_socket_t *sock;
    dns_bufs_t *b;
    uint32_t seed;
    uint16_t port;
    unsigned int i;
    int n, st, busy, result;

    if (!dns_name_ok(name)) {
        M_PRINTF("dns: \"%s\" is not a host name\n", name);
        return DNS_NO_ADDR;
    }
    if (g_server == 0) {
        M_PRINTF("dns: no DNS server (DHCP gave none; set dns=) for %s\n", name);
        return DNS_FAILED;
    }

    /* sysmem is not thread safe */
    CpuSuspendIntr(&st);
    b = AllocSysMemory(ALLOC_FIRST, sizeof(*b), NULL);
    CpuResumeIntr(st);
    if (b == NULL) {
        M_PRINTF("dns: out of memory\n");
        return DNS_FAILED;
    }
    memset(b, 0, sizeof(*b));

    /* A random id and source port: a reply must match both, which is what
     * keeps a stranger from answering for the server */
    SMAPGetMACAddress(b->tx);
    seed = mix32(ms_now_ms() ^ ((uint32_t)b->tx[3] << 16 | (uint32_t)b->tx[4] << 8 | b->tx[5]));
    seed = mix32(seed ^ (uint32_t)(uintptr_t)b ^ (uint32_t)(uintptr_t)&seed);
    port = (uint16_t)(0xC000 + (seed >> 16) % 0x3000); /* 49152..61439 */
    b->name = name;
    b->id = (uint16_t)seed;
    b->result = DNS_NOT_OURS;

    CpuSuspendIntr(&st);
    busy = g_b != NULL;
    if (!busy)
        g_b = b;
    CpuResumeIntr(st);
    if (busy) {
        CpuSuspendIntr(&st);
        FreeSysMemory(b);
        CpuResumeIntr(st);
        M_PRINTF("dns: another lookup is running\n");
        return DNS_FAILED;
    }

    sock = udp_bind(port, dns_rx, NULL);
    n = dns_build_query(&b->tx[2], sizeof(b->tx) - 2, b->id, name);
    result = DNS_NOT_OURS;
    if (sock == NULL) {
        M_PRINTF("dns: no free UDP port slot\n");
        result = DNS_FAILED;
    } else if (n > 0) {
        for (i = 0; i < sizeof(wait_ms) / sizeof(wait_ms[0]) && result == DNS_NOT_OURS; i++) {
            uint32_t start = ms_now_ms();
            ms_xfer_send(sock, &b->pkt, g_server, DNS_PORT, &b->tx[2], (uint16_t)n);
            while (ms_now_ms() - start < wait_ms[i]) {
                if (b->result != DNS_NOT_OURS)
                    break;
                DelayThread(10 * 1000);
            }
            result = b->result;
        }
    }

    if (sock != NULL)
        udp_unbind(sock);
    /* No dns_rx can start using b now. Wait out one that already is. */
    CpuSuspendIntr(&st);
    result = b->result != DNS_NOT_OURS ? b->result : result;
    *ip = b->ip;
    g_b = NULL;
    CpuResumeIntr(st);
    while (b->in_rx)
        DelayThread(1000);
    CpuSuspendIntr(&st);
    FreeSysMemory(b);
    CpuResumeIntr(st);

    switch (result) {
        case DNS_OK:
            ms_print_ip("dns: ", name, " is", *ip);
            break;
        case DNS_NO_ADDR:
            M_PRINTF("dns: %s has no IPv4 address\n", name);
            break;
        case DNS_NOT_OURS:
            ms_print_ip("dns: ", name, " not resolved: no reply from", g_server);
            break;
        default:
            ms_print_ip("dns: ", name, " not resolved: failure reported by", g_server);
            break;
    }
    return result;
}
