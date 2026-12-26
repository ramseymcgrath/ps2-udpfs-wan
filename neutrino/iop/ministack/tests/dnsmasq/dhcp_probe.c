/*
 * Interop check of dhcp_proto.c against a real DHCP server (Linux only).
 *
 * Sends the messages ministack builds and parses the server's replies with
 * ministack's parser. Replies are taken from a raw socket by MAC and UDP
 * port, the way ministack receives them before it has an address: the
 * server sends them to the offered IP, which this host does not own.
 *
 * Usage: dhcp_probe <iface>
 * Runs: DISCOVER/OFFER/REQUEST/ACK, INIT-REBOOT of the leased address
 * (expects ACK), INIT-REBOOT of an address outside the pool (expects NAK).
 * Waits 6 s per reply: dnsmasq pings an address for up to 3 s before
 * offering it.
 */
#define _DEFAULT_SOURCE
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "dhcp_proto.h"

static uint8_t mac[6];
static int tx_fd, rx_fd;

static void ip_str(uint32_t ip, char *s)
{
    sprintf(s, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff);
}

static void send_msg(uint8_t type, uint32_t xid, uint32_t req_ip, uint32_t sid)
{
    uint8_t m[DHCP_MIN_MSG];
    struct sockaddr_in to = {0};
    int n = dhcp_build(m, sizeof(m), type, xid, 0, mac, req_ip, sid);

    to.sin_family = AF_INET;
    to.sin_port = htons(DHCP_SERVER_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    if (sendto(tx_fd, m, n, 0, (struct sockaddr *)&to, sizeof(to)) != n) {
        perror("sendto");
        exit(2);
    }
}

/* Wait for a parsed reply to xid. Returns its type, or -1 on timeout. */
static int recv_reply(uint32_t xid, int timeout_ms, dhcp_reply_t *r)
{
    uint8_t f[2048];
    struct timespec t0, t;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        struct pollfd p = {rx_fd, POLLIN, 0};
        int left, n, ihl;
        const uint8_t *udp;

        clock_gettime(CLOCK_MONOTONIC, &t);
        left = timeout_ms - (int)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
        if (left <= 0 || poll(&p, 1, left) <= 0)
            return -1;
        n = recv(rx_fd, f, sizeof(f), 0);
        if (n < 14 + 20 + 8 || f[12] != 0x08 || f[13] != 0x00 || f[14 + 9] != 17)
            continue;
        ihl = (f[14] & 0x0f) * 4;
        udp = &f[14 + ihl];
        if (14 + ihl + 8 > n || ((udp[0] << 8) | udp[1]) != 67 || ((udp[2] << 8) | udp[3]) != 68)
            continue;
        if (dhcp_parse(udp + 8, n - 14 - ihl - 8, xid, mac, r) == 0)
            return r->type;
    }
}

static int fails;
#define EXPECT(c, ...)                         \
    do {                                       \
        if (c) {                               \
            printf("PASS " __VA_ARGS__);       \
        } else {                               \
            printf("FAIL " __VA_ARGS__);       \
            fails++;                           \
        }                                      \
        printf("\n");                          \
    } while (0)

int main(int argc, char **argv)
{
    struct ifreq ifr = {0};
    struct sockaddr_ll ll = {0};
    struct sockaddr_in me = {0};
    dhcp_reply_t offer, ack, r;
    char a[16], b[16];
    int one = 1, t;
    uint32_t xid;

    if (argc != 2) {
        fprintf(stderr, "usage: dhcp_probe <iface>\n");
        return 2;
    }
    srand(getpid() ^ time(NULL));

    tx_fd = socket(AF_INET, SOCK_DGRAM, 0);
    strncpy(ifr.ifr_name, argv[1], IFNAMSIZ - 1);
    if (ioctl(tx_fd, SIOCGIFHWADDR, &ifr) < 0) {
        perror("SIOCGIFHWADDR");
        return 2;
    }
    memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);
    setsockopt(tx_fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    setsockopt(tx_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(tx_fd, SOL_SOCKET, SO_BINDTODEVICE, argv[1], strlen(argv[1]));
    me.sin_family = AF_INET;
    me.sin_port = htons(DHCP_CLIENT_PORT);
    if (bind(tx_fd, (struct sockaddr *)&me, sizeof(me)) < 0) {
        perror("bind :68");
        return 2;
    }

    rx_fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_IP));
    if (ioctl(rx_fd, SIOCGIFINDEX, &ifr) < 0) {
        perror("SIOCGIFINDEX");
        return 2;
    }
    ll.sll_family = AF_PACKET;
    ll.sll_protocol = htons(ETH_P_IP);
    ll.sll_ifindex = ifr.ifr_ifindex;
    if (bind(rx_fd, (struct sockaddr *)&ll, sizeof(ll)) < 0) {
        perror("bind raw");
        return 2;
    }

    /* 1. full exchange */
    xid = rand();
    send_msg(DHCPDISCOVER, xid, 0, 0);
    t = recv_reply(xid, 6000, &offer);
    ip_str(offer.yiaddr, a);
    ip_str(offer.server_id, b);
    EXPECT(t == DHCPOFFER, "DISCOVER -> OFFER %s from %s", t == DHCPOFFER ? a : "-", t == DHCPOFFER ? b : "-");
    if (t != DHCPOFFER)
        return 1;
    send_msg(DHCPREQUEST, xid, offer.yiaddr, offer.server_id);
    t = recv_reply(xid, 6000, &ack);
    EXPECT(t == DHCPACK && ack.yiaddr == offer.yiaddr, "REQUEST (selecting) -> ACK %s", a);
    EXPECT(ack.lease_s > 0 && ack.mask != 0 && ack.router != 0,
           "ACK carries lease %u s, mask, router", ack.lease_s);

    /* 2. INIT-REBOOT of the address we hold */
    xid = rand();
    send_msg(DHCPREQUEST, xid, ack.yiaddr, 0);
    t = recv_reply(xid, 6000, &r);
    EXPECT(t == DHCPACK && r.yiaddr == ack.yiaddr, "INIT-REBOOT %s -> ACK", a);

    /* 3. INIT-REBOOT of an address the server will not give us */
    xid = rand();
    send_msg(DHCPREQUEST, xid, (ack.yiaddr & 0xffffff00) | 250, 0);
    t = recv_reply(xid, 6000, &r);
    EXPECT(t == DHCPNAK, "INIT-REBOOT of .250 (outside the pool) -> NAK");

    printf("%s\n", fails ? "FAILED" : "ALL PASSED");
    return fails ? 1 : 0;
}
