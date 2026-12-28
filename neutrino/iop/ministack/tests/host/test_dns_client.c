/*
 * Host test of the DNS lookup exchange in dns.c, against the same kind of
 * fakes as test_dhcp_client.c: a clock that DelayThread advances, a UDP
 * layer that records queries, and a scripted DNS server whose replies reach
 * the resolver through its RX handler, as the smap RX thread would deliver
 * them.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef htons
#undef ntohs
#undef htonl
#undef ntohl

#include "check.h"
#include "dns.h"
#include "ministack_ip.h"
#include "ministack_udp.h"
#include "smap.h"
#include "sysmem.h"
#include "thbase.h"

static const uint8_t MAC[6] = {0x00, 0x04, 0x1f, 0x65, 0x44, 0x1c};
#define DNS_SRV  0xc0a80301u
#define ANSWER   0x683be69du
#define NAME     "ps2.example.com"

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

static uint8_t fifo[44 + DNS_MAX_MSG + 64];

void smap_fifo_read(uint16_t offset, void *dst, uint32_t bytes)
{
    CHECK_EQ(offset, 44);
    CHECK(bytes % 4 == 0);
    CHECK(offset + bytes <= sizeof(fifo));
    memcpy(dst, &fifo[offset], bytes);
}

/* ---- fake ministack ---- */

static udp_socket_t sock;
static int bound, binds;

udp_socket_t *udp_bind(uint16_t port_src, udp_port_handler handler, void *handler_arg)
{
    if (bound)
        return NULL;
    bound = 1;
    binds++;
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

typedef struct
{
    uint16_t id, src_port, dst_port;
    uint32_t dst_ip;
    uint64_t at_us;
    char qname[64];
} sent_t;
static sent_t sent[16];
static int nsent;
static uint32_t init_dst_ip;
static uint16_t init_dst_port;

void udp_packet_init(udp_packet_t *pkt, uint32_t ip_dst, uint16_t port_dst)
{
    (void)pkt;
    init_dst_ip = ip_dst;
    init_dst_port = port_dst;
}

static void server_on(const sent_t *s);

int udp_packet_send_ll(udp_socket_t *socket, udp_packet_t *pkt, uint16_t pktdatasize,
                       const void *data, uint16_t datasize)
{
    uint8_t m[DNS_MAX_QUERY];
    sent_t *s;
    int i, o;

    CHECK_EQ(pktdatasize, 2);
    CHECK(((uintptr_t)data & 3) == 0);
    CHECK(2 + datasize <= (int)sizeof(m));
    memcpy(m, &pkt->align, 2);
    memcpy(&m[2], data, datasize);
    if (nsent >= 16)
        return -1;
    s = &sent[nsent++];
    memset(s, 0, sizeof(*s));
    s->id = (uint16_t)(m[0] << 8 | m[1]);
    s->src_port = socket->port_src;
    s->dst_ip = init_dst_ip;
    s->dst_port = init_dst_port;
    s->at_us = now_us;
    for (i = 12, o = 0; m[i] != 0 && o < 60; i += 1 + m[i]) {
        if (o)
            s->qname[o++] = '.';
        memcpy(&s->qname[o], &m[i + 1], m[i]);
        o += m[i];
    }
    server_on(s);
    return 0;
}

/* ---- scripted server ---- */

typedef struct
{
    uint64_t at_us;
    uint8_t m[DNS_MAX_MSG];
    int len;
    uint32_t src_ip;
    uint16_t src_port;
} reply_t;
static reply_t queue[16];
static int nqueue;

static reply_t *reply_new(uint32_t delay_ms, uint16_t id, uint16_t flags, const char *qname, uint32_t addr)
{
    reply_t *r = &queue[nqueue++];
    const char *p = qname;
    int n = 12;

    memset(r, 0, sizeof(*r));
    r->at_us = now_us + (uint64_t)delay_ms * 1000;
    r->src_ip = DNS_SRV;
    r->src_port = 53;
    r->m[0] = id >> 8;
    r->m[1] = (uint8_t)id;
    r->m[2] = flags >> 8;
    r->m[3] = (uint8_t)flags;
    r->m[5] = 1;
    while (*p) {
        const char *dot = strchr(p, '.');
        int len = dot ? (int)(dot - p) : (int)strlen(p);
        r->m[n++] = (uint8_t)len;
        memcpy(&r->m[n], p, len);
        n += len;
        p += len + (dot ? 1 : 0);
    }
    r->m[n++] = 0;
    r->m[n++] = 0; r->m[n++] = 1;
    r->m[n++] = 0; r->m[n++] = 1;
    if (addr) {
        static const uint8_t rec[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 1, 0x2c, 0, 4};
        r->m[7] = 1;
        memcpy(&r->m[n], rec, sizeof(rec));
        n += sizeof(rec);
        r->m[n++] = addr >> 24;
        r->m[n++] = addr >> 16;
        r->m[n++] = addr >> 8;
        r->m[n++] = (uint8_t)addr;
    }
    r->len = n;
    return r;
}

static void deliver(const reply_t *r)
{
    udp_packet_t hdr;

    memset(&hdr, 0, sizeof(hdr));
    hdr.ip.hlen = 0x45;
    hdr.ip.proto = 0x11;
    hdr.ip.addr_src.addr[0] = r->src_ip >> 24;
    hdr.ip.addr_src.addr[1] = r->src_ip >> 16;
    hdr.ip.addr_src.addr[2] = r->src_ip >> 8;
    hdr.ip.addr_src.addr[3] = (uint8_t)r->src_ip;
    hdr.udp.port_src = htons(r->src_port);
    hdr.udp.port_dst = htons(sock.port_src);
    hdr.ip.len = htons(20 + 8 + r->len);
    hdr.udp.len = htons(8 + r->len);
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

static enum {
    SRV_NORMAL,
    SRV_SILENT,
    SRV_DROP_FIRST,
    SRV_NXDOMAIN,
    SRV_SPOOFS_FIRST,
    SRV_SERVFAIL,
} scenario;

static void server_on(const sent_t *s)
{
    reply_t *r;

    switch (scenario) {
        case SRV_SILENT:
            return;
        case SRV_DROP_FIRST:
            if (nsent == 1)
                return;
            break;
        case SRV_NXDOMAIN:
            reply_new(20, s->id, 0x8183, s->qname, 0);
            return;
        case SRV_SERVFAIL:
            reply_new(20, s->id, 0x8182, s->qname, 0);
            return;
        case SRV_SPOOFS_FIRST:
            /* answers that are not from the server, from another port,
             * for another id or another name: all ignored */
            r = reply_new(5, s->id, 0x8180, s->qname, 0x01010101);
            r->src_ip = 0x01020304;
            r = reply_new(6, s->id, 0x8180, s->qname, 0x01010102);
            r->src_port = 5353;
            reply_new(7, (uint16_t)(s->id + 1), 0x8180, s->qname, 0x01010103);
            reply_new(8, s->id, 0x8180, "evil.example.org", 0x01010104);
            break;
        default:
            break;
    }
    reply_new(30, s->id, 0x8180, s->qname, ANSWER);
}

static void reset(int sc)
{
    scenario = sc;
    nsent = 0;
    nqueue = 0;
    binds = 0;
    now_us += 123457; /* a different id and port for each lookup */
    dns_set_server(DNS_SRV);
}

static void check_clean(void)
{
    CHECK_EQ(allocs, 0);
    CHECK(!bound);
}

/* ---- tests ---- */

static void test_answer(void)
{
    uint32_t ip = 0;
    uint64_t t0;

    reset(SRV_NORMAL);
    t0 = now_us;
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_OK);
    CHECK_EQ(ip, ANSWER);
    CHECK_EQ(nsent, 1);
    CHECK_EQ(sent[0].dst_ip, DNS_SRV);
    CHECK_EQ(sent[0].dst_port, 53);
    CHECK(sent[0].src_port >= 49152 && sent[0].src_port < 61440);
    CHECK(!strcmp(sent[0].qname, NAME));
    CHECK(now_us - t0 < 100 * 1000);
    check_clean();
}

static void test_ids_differ(void)
{
    uint32_t ip;
    uint16_t id1, port1;

    reset(SRV_NORMAL);
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_OK);
    id1 = sent[0].id;
    port1 = sent[0].src_port;
    reset(SRV_NORMAL);
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_OK);
    CHECK(sent[0].id != id1 || sent[0].src_port != port1);
    check_clean();
}

static void test_retransmit(void)
{
    uint32_t ip = 0;

    reset(SRV_DROP_FIRST);
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_OK);
    CHECK_EQ(ip, ANSWER);
    CHECK_EQ(nsent, 2);
    CHECK_EQ(sent[1].id, sent[0].id); /* the same query again */
    CHECK(sent[1].at_us - sent[0].at_us >= 1000 * 1000);
    CHECK(sent[1].at_us - sent[0].at_us < 1100 * 1000);
    check_clean();
}

static void test_silent(void)
{
    uint32_t ip = 7;
    uint64_t t0;

    reset(SRV_SILENT);
    t0 = now_us;
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_NOT_OURS);
    CHECK_EQ(nsent, 4);
    CHECK(now_us - t0 >= 10 * 1000 * 1000);
    CHECK(now_us - t0 < 11 * 1000 * 1000);
    check_clean();
}

static void test_no_such_name(void)
{
    uint32_t ip = 7;

    reset(SRV_NXDOMAIN);
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_NO_ADDR);
    CHECK_EQ(nsent, 1); /* a definite answer: no retransmit */
    check_clean();

    reset(SRV_SERVFAIL);
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_FAILED);
    CHECK_EQ(nsent, 1);
    check_clean();
}

static void test_spoofs_ignored(void)
{
    uint32_t ip = 0;

    reset(SRV_SPOOFS_FIRST);
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_OK);
    CHECK_EQ(ip, ANSWER);
    CHECK_EQ(nsent, 1);
    check_clean();
}

static void test_nothing_sent(void)
{
    uint32_t ip = 7;

    reset(SRV_NORMAL);
    dns_set_server(0);
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_FAILED);
    reset(SRV_NORMAL);
    CHECK_EQ(dns_resolve("10.0.0.1", &ip), DNS_NO_ADDR);
    CHECK_EQ(dns_resolve("bad name", &ip), DNS_NO_ADDR);
    CHECK_EQ(nsent, 0);
    CHECK_EQ(binds, 0);
    check_clean();

    /* the UDP port slots are full */
    reset(SRV_NORMAL);
    bound = 1;
    CHECK_EQ(dns_resolve(NAME, &ip), DNS_FAILED);
    CHECK_EQ(nsent, 0);
    bound = 0;
    check_clean();
}

int main(void)
{
    RUN(test_answer);
    RUN(test_ids_differ);
    RUN(test_retransmit);
    RUN(test_silent);
    RUN(test_no_such_name);
    RUN(test_spoofs_ignored);
    RUN(test_nothing_sent);
    return DONE("test_dns_client");
}
