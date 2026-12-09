/* Shared by dhcp.c and dns.c: see ms_xfer.h */
#include <sysclib.h>
#include <thbase.h>

#include "main.h"
#include "ms_xfer.h"
#include "smap.h"

uint32_t ms_now_ms(void)
{
    iop_sys_clock_t clk;
    u32 sec, usec;

    GetSystemTime(&clk);
    SysClock2USec(&clk, &sec, &usec);
    return sec * 1000 + usec / 1000;
}

void ms_xfer_send(udp_socket_t *sock, udp_packet_t *pkt, uint32_t ip, uint16_t port, const uint8_t *msg,
                  uint16_t n)
{
    /* Initialised for each send: it resolves the next hop's MAC, which may
     * have failed the time before */
    udp_packet_init(pkt, ip, port);
    memcpy(&pkt->align, msg, 2);
    udp_packet_send_ll(sock, pkt, 2, msg + 2, (uint16_t)(n - 2));
}

uint16_t ms_xfer_recv(const uint8_t *hdr, uint16_t hdr_len, uint16_t src_port, uint16_t min, uint16_t max,
                      uint8_t *msg)
{
    const udp_packet_t *p = (const udp_packet_t *)hdr;
    uint16_t iplen = ntohs(p->ip.len), ulen = ntohs(p->udp.len), n;

    if (hdr_len < MS_XFER_PRE_READ || p->ip.hlen != 0x45 || ntohs(p->udp.port_src) != src_port ||
        ulen < 8 + min || iplen < 20 + 8 || ulen > iplen - 20)
        return 0;
    n = ulen - 8;
    if (n > max)
        n = max; /* a longer message is cut */
    /* The frame is read front to back only: take the first two bytes from
     * the pre-read header and continue at offset 44. */
    memcpy(msg, &p->align, 2);
    smap_fifo_read(MS_XFER_PRE_READ, msg + 2, (n - 2 + 3) & ~3u);
    return n;
}

void ms_print_ip(const char *a, const char *b, const char *c, uint32_t ip)
{
    M_PRINTF("%s%s%s %u.%u.%u.%u\n", a, b, c, (unsigned)(ip >> 24), (unsigned)(ip >> 16) & 0xff,
             (unsigned)(ip >> 8) & 0xff, (unsigned)ip & 0xff);
}
