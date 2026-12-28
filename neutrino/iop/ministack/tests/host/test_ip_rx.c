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

static uint8_t sent[64]; /* headers of the last packet transmitted */

int eth_packet_send_ll(eth_packet_t *pkt, uint16_t pktdatasize, const void *data, uint16_t datasize)
{
    (void)data;
    (void)datasize;
    if (pktdatasize <= sizeof(sent) - sizeof(eth_header_t))
        memcpy(sent, pkt, sizeof(eth_header_t) + pktdatasize);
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

/* Receives one UDP header for port 62977 in a frame of frame_len bytes.
 * Returns 1 if the port got it. */
static int rx_frame(uint16_t frame_len, uint8_t vhl, uint16_t ip_len, uint16_t frag, uint8_t proto,
                    uint16_t udp_len)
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
    handle_rx_ipv4(frame_len, f, sizeof(udp_packet_t));
    return got;
}

/* The same in a frame exactly as long as its IP header claims */
static int rx(uint8_t vhl, uint16_t ip_len, uint16_t frag, uint8_t proto, uint16_t udp_len)
{
    return rx_frame(14 + ip_len, vhl, ip_len, frag, proto, udp_len);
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

static void test_frame_length(void)
{
    CHECK_EQ(rx_frame(590, 0x45, 576, 0, 17, 556), 1); /* exact */
    CHECK_EQ(rx_frame(594, 0x45, 576, 0, 17, 556), 1); /* FCS left on */
    CHECK_EQ(rx_frame(60, 0x45, 28, 0, 17, 8), 1);     /* padded */
    CHECK_EQ(rx_frame(589, 0x45, 576, 0, 17, 556), 0); /* one byte short */
    CHECK_EQ(rx_frame(60, 0x45, 576, 0, 17, 556), 0);
    CHECK_EQ(rx_frame(60, 0x45, 0xffff, 0, 17, 8), 0); /* no 16-bit wrap */
}

static void test_short_udp(void)
{
    CHECK_EQ(rx(0x45, 28, 0, 17, 7), 0);
    CHECK_EQ(rx(0x45, 1450, 0, 17, 0), 0);
}

static void test_tx_dont_fragment(void)
{
    udp_packet_t pkt;
    udp_socket_t sock = {62977, NULL, NULL};
    uint32_t sum = 0;
    int i;

    memset(&pkt, 0xee, sizeof(pkt));
    udp_packet_init(&pkt, IP_ADDR(192, 168, 1, 2), 62977);
    udp_packet_send(&sock, &pkt, 2);

    /* IP header starts at byte 14: flags and fragment offset are its bytes 6 and 7 */
    CHECK_EQ(sent[20], 0x40);
    CHECK_EQ(sent[21], 0);
    /* The checksum covers the header with the bit set */
    for (i = 14; i < 34; i += 2)
        sum += (sent[i] << 8) | sent[i + 1];
    sum = (sum >> 16) + (sum & 0xffff);
    sum = (sum >> 16) + (sum & 0xffff);
    CHECK_EQ(sum, 0xffff);
}

int main(void)
{
    CHECK(udp_bind(62977, on_udp, NULL) != NULL);
    RUN(test_whole_packets);
    RUN(test_fragments);
    RUN(test_bad_lengths);
    RUN(test_frame_length);
    RUN(test_short_udp);
    RUN(test_tx_dont_fragment);
    return DONE("test_ip_rx");
}
