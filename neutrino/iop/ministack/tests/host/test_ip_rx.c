/*
 * Host test of the IPv4 and UDP receive path: only whole packets reach a
 * bound port. ministack doesn't reassemble, so a fragment passed on would
 * be read as a packet with the wrong data at its end.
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
#include "ministack_udp.h"
#include "smap.h"

/* ---- fakes ---- */

int SMAPGetMACAddress(uint8_t *buffer)
{
    memset(buffer, 0, 6);
    return 0;
}

void smap_fifo_read(uint16_t offset, void *dst, uint32_t bytes)
{
    (void)offset;
    (void)dst;
    (void)bytes;
}

int arp_resolve(uint32_t ip, uint8_t mac[6])
{
    (void)ip;
    (void)mac;
    return -1;
}

int eth_packet_send_ll(eth_packet_t *pkt, uint16_t pktdatasize, const void *data, uint16_t datasize)
{
    (void)pkt;
    (void)pktdatasize;
    (void)data;
    (void)datasize;
    return 0;
}

static int got;
static int on_udp(udp_socket_t *socket, void *arg, const uint8_t *hdr, uint16_t hdr_len)
{
    (void)socket;
    (void)arg;
    (void)hdr;
    (void)hdr_len;
    got++;
    return 0;
}

/* ---- helpers ---- */

/* Receives one UDP header for port 62977. Returns 1 if the port got it. */
static int rx(uint8_t vhl, uint16_t ip_len, uint16_t frag, uint8_t proto, uint16_t udp_len)
{
    uint32_t buf[16] = {0}; /* the pre-read header is 4-aligned */
    uint8_t *f = (uint8_t *)buf;
    f[12] = 0x08;
    f[14] = vhl;
    f[16] = ip_len >> 8; f[17] = (uint8_t)ip_len;
    f[20] = frag >> 8; f[21] = (uint8_t)frag;
    f[22] = 64;
    f[23] = proto;
    f[36] = 62977 >> 8; f[37] = 62977 & 0xff;
    f[38] = udp_len >> 8; f[39] = (uint8_t)udp_len;
    got = 0;
    handle_rx_ipv4(f, sizeof(udp_packet_t));
    return got;
}

/* ---- tests ---- */

static void test_whole_packets(void)
{
    CHECK_EQ(rx(0x45, 1450, 0x0000, 17, 1430), 1);
    CHECK_EQ(rx(0x45, 1450, 0x4000, 17, 1430), 1); /* don't fragment */
    CHECK_EQ(rx(0x45, 28, 0, 17, 8), 1);
    CHECK_EQ(rx(0x45, 1450, 0, 6, 1430), 0); /* TCP */
}

static void test_fragments(void)
{
    /* 1450 bytes cut for a 1420-byte tunnel */
    CHECK_EQ(rx(0x45, 1420, 0x2000, 17, 1430), 0); /* first: more fragments */
    CHECK_EQ(rx(0x45, 50, 175, 17, 1430), 0);      /* last: its data looks like a UDP header */
    CHECK_EQ(rx(0x45, 50, 0x0100, 17, 1430), 0);   /* offset in the high byte only */
}

static void test_bad_lengths(void)
{
    CHECK_EQ(rx(0x45, 1420, 0, 17, 1430), 0); /* UDP longer than its IP packet */
    CHECK_EQ(rx(0x45, 10, 0, 17, 8), 0);
    CHECK_EQ(rx(0x46, 1450, 0, 17, 1430), 0); /* IP options move the UDP header */
}

int main(void)
{
    CHECK(udp_bind(62977, on_udp, NULL) != NULL);
    RUN(test_whole_packets);
    RUN(test_fragments);
    RUN(test_bad_lengths);
    return DONE("test_ip_rx");
}
