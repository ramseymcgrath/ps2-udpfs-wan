/*
 * Host test of ministack_arp.c: the table, and the exact bytes of the
 * requests and replies it sends (RFC 826 over Ethernet), against fakes for
 * the MAC, our address, the clock and the wire.
 */
#include <stdint.h>
#include <string.h>

#undef htons
#undef ntohs
#undef htonl
#undef ntohl

#include "check.h"
#include "ministack_arp.h"
#include "ministack_ip.h"
#include "smap.h"
#include "thbase.h"

static const uint8_t MAC[6] = {0x00, 0x04, 0x1f, 0x65, 0x44, 0x1c};
static const uint8_t PEER[6] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01};
#define ME   0xc0a8010au /* 192.168.1.10 */
#define PEER_IP 0xc0a80105u

/* ---- fakes ---- */

static uint32_t my_ip = ME;
uint32_t ms_ip_get_ip(void) { return my_ip; }

int SMAPGetMACAddress(uint8_t *buffer)
{
    memcpy(buffer, MAC, 6);
    return 0;
}

void smap_fifo_read(uint16_t offset, void *dst, uint32_t bytes)
{
    (void)offset;
    (void)dst;
    (void)bytes;
}

static int delays;
int DelayThread(int usec)
{
    (void)usec;
    delays++;
    return 0;
}

static uint8_t frames[8][64];
static int nframes;

int eth_packet_send_ll(eth_packet_t *pkt, uint16_t pktdatasize, const void *data, uint16_t datasize)
{
    CHECK_EQ(pktdatasize, 28);
    CHECK(data == NULL && datasize == 0);
    CHECK(((uintptr_t)pkt & 3) == 0); /* smap moves words */
    if (nframes < 8)
        memcpy(frames[nframes], pkt, 14 + 28);
    nframes++;
    return 0;
}

/* ---- helpers ---- */

static void reset(void)
{
    nframes = 0;
    delays = 0;
    memset(frames, 0, sizeof(frames));
}

/* An ARP frame as the wire carries it */
static void mk_arp(uint8_t *f, const uint8_t *eth_dst, const uint8_t *eth_src, uint16_t oper,
                   const uint8_t *smac, uint32_t sip, const uint8_t *tmac, uint32_t tip)
{
    static const uint8_t zero[6];
    memcpy(f, eth_dst, 6);
    memcpy(f + 6, eth_src, 6);
    f[12] = 0x08; f[13] = 0x06;
    f[14] = 0x00; f[15] = 0x01; /* ethernet */
    f[16] = 0x08; f[17] = 0x00; /* IPv4 */
    f[18] = 6; f[19] = 4;
    f[20] = 0; f[21] = (uint8_t)oper;
    memcpy(f + 22, smac, 6);
    f[28] = sip >> 24; f[29] = sip >> 16; f[30] = sip >> 8; f[31] = sip;
    memcpy(f + 32, tmac ? tmac : zero, 6);
    f[38] = tip >> 24; f[39] = tip >> 16; f[40] = tip >> 8; f[41] = tip;
}

static void rx(const uint8_t *f)
{
    /* the RX path hands over a 4-aligned pre-read header */
    uint32_t buf[16];
    memcpy(buf, f, 42);
    handle_rx_arp((const uint8_t *)buf);
}

/* ---- tests ---- */

static void test_request_bytes(void)
{
    static const uint8_t bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    uint8_t want[42], mac[6];

    reset();
    CHECK_EQ(arp_resolve(0xc0a80114u, mac), -1); /* nobody answers */
    CHECK_EQ(nframes, 5);
    CHECK_EQ(delays, 5);
    mk_arp(want, bcast, MAC, 1, MAC, ME, NULL, 0xc0a80114u);
    CHECK(memcmp(frames[0], want, 42) == 0);
    CHECK(memcmp(frames[4], want, 42) == 0);

    reset();
    arp_announce();
    CHECK_EQ(nframes, 1);
    mk_arp(want, bcast, MAC, 1, MAC, ME, NULL, ME);
    CHECK(memcmp(frames[0], want, 42) == 0);
}

static void test_reply_bytes_and_learning(void)
{
    uint8_t f[42], want[42], mac[6];

    reset();
    mk_arp(f, (const uint8_t[6]){0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, PEER, 1, PEER, PEER_IP, NULL, ME);
    rx(f);
    CHECK_EQ(nframes, 1);
    mk_arp(want, PEER, MAC, 2, MAC, ME, PEER, PEER_IP);
    CHECK(memcmp(frames[0], want, 42) == 0);
    /* the sender was learned */
    CHECK_EQ(arp_lookup(PEER_IP, mac), 0);
    CHECK(memcmp(mac, PEER, 6) == 0);
    reset();
    CHECK_EQ(arp_resolve(PEER_IP, mac), 0);
    CHECK_EQ(nframes, 0);
}

static void test_not_for_us(void)
{
    uint8_t f[42], mac[6];
    static const uint8_t other[6] = {0x02, 0, 0, 0, 0, 0x22};

    reset();
    /* a request for another host: neither learned nor answered */
    mk_arp(f, (const uint8_t[6]){0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, other, 1, other, 0xc0a80122u, NULL, 0xc0a80123u);
    rx(f);
    CHECK_EQ(nframes, 0);
    CHECK_EQ(arp_lookup(0xc0a80122u, mac), -1);
    /* a reply to us is learned, not answered */
    mk_arp(f, MAC, other, 2, other, 0xc0a80124u, MAC, ME);
    rx(f);
    CHECK_EQ(nframes, 0);
    CHECK_EQ(arp_lookup(0xc0a80124u, mac), 0);
    /* a known host's new MAC is taken from any packet */
    mk_arp(f, (const uint8_t[6]){0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, PEER, 1, PEER, 0xc0a80124u, NULL, 0xc0a80124u);
    rx(f);
    CHECK_EQ(arp_lookup(0xc0a80124u, mac), 0);
    CHECK(memcmp(mac, PEER, 6) == 0);
    /* without an address (DHCP running) we answer nothing */
    my_ip = 0;
    mk_arp(f, (const uint8_t[6]){0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, other, 1, other, 0xc0a80122u, NULL, 0);
    rx(f);
    CHECK_EQ(nframes, 0);
    my_ip = ME;
}

static void test_probe_answered_not_learned(void)
{
    uint8_t f[42], want[42];
    static const uint8_t prober[6] = {0x02, 0, 0, 0, 0, 0x33};

    reset();
    /* RFC 5227 probe: sender 0.0.0.0 asking for our address */
    mk_arp(f, (const uint8_t[6]){0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, prober, 1, prober, 0, NULL, ME);
    rx(f);
    CHECK_EQ(nframes, 1);
    mk_arp(want, prober, MAC, 2, MAC, ME, prober, 0);
    CHECK(memcmp(frames[0], want, 42) == 0);
}

static void test_update_and_full_table(void)
{
    uint8_t mac[6], m[6] = {0x02, 0, 0, 0, 0, 0};
    uint32_t ip;

    /* an entry is updated in place */
    m[5] = 0x99;
    CHECK_EQ(arp_add_entry(PEER_IP, m), 0);
    CHECK_EQ(arp_lookup(PEER_IP, mac), 0);
    CHECK(memcmp(mac, m, 6) == 0);
    /* a full table (8 entries) makes room for a new one */
    for (ip = 0x0a000001u; ip < 0x0a000010u; ip++) {
        m[5] = (uint8_t)ip;
        CHECK_EQ(arp_add_entry(ip, m), 0);
        CHECK_EQ(arp_lookup(ip, mac), 0);
        CHECK(memcmp(mac, m, 6) == 0);
    }
    /* the last ones added are still there */
    for (ip = 0x0a000009u; ip < 0x0a000010u; ip++)
        CHECK_EQ(arp_lookup(ip, mac), 0);
    m[5] = 0x77;
    CHECK_EQ(arp_add_entry(PEER_IP, m), 0);
    CHECK_EQ(arp_lookup(PEER_IP, mac), 0);
    CHECK_EQ(mac[5], 0x77);
}

int main(void)
{
    RUN(test_request_bytes);
    RUN(test_reply_bytes_and_learning);
    RUN(test_not_for_us);
    RUN(test_probe_answered_not_learned);
    RUN(test_update_and_full_table);
    return DONE("test_arp");
}
