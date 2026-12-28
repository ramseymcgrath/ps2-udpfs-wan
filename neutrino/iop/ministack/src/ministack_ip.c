#include "ministack_ip.h"
#include "ministack_arp.h"
#include "ministack_udp.h"
#include "ip_route.h"
#include "smap.h"

#include <stdio.h>


uint32_t ip_addr = IP_ADDR(192, 168, 1, 10);
static uint32_t ip_mask = 0; /* 0 = no route: all destinations on-link */
static uint32_t ip_gw   = 0;


void ip_packet_init(ip_packet_t *pkt, uint32_t ip_dest)
{
    SMAPGetMACAddress(pkt->eth.addr_src);
    pkt->eth.type = htons(ETH_TYPE_IPV4);
    if (ip_dest == 0xFFFFFFFF) {
        pkt->eth.addr_dst[0] = 0xff;
        pkt->eth.addr_dst[1] = 0xff;
        pkt->eth.addr_dst[2] = 0xff;
        pkt->eth.addr_dst[3] = 0xff;
        pkt->eth.addr_dst[4] = 0xff;
        pkt->eth.addr_dst[5] = 0xff;
    } else {
        /* Off-subnet destinations go to the router's MAC. If ARP gets no
         * answer, the destination MAC stays all zero, which callers can test. */
        pkt->eth.addr_dst[0] = 0;
        pkt->eth.addr_dst[1] = 0;
        pkt->eth.addr_dst[2] = 0;
        pkt->eth.addr_dst[3] = 0;
        pkt->eth.addr_dst[4] = 0;
        pkt->eth.addr_dst[5] = 0;
        arp_resolve(ip_next_hop(ip_dest, ip_addr, ip_mask, ip_gw), pkt->eth.addr_dst);
    }

    // IP
    pkt->ip.hlen             = 0x45;
    pkt->ip.tos              = 0;
    //pkt->ip_len              = ;
    pkt->ip.id               = 0;
    /* Don't Fragment: a tunnel with a smaller MTU drops a packet that is too
     * large, so udpfs payload probing only settles on a size the path carries
     * whole. id can stay 0 as nothing gets fragmented. */
    pkt->ip.flags            = 0x40;
    pkt->ip.frag_offset      = 0;
    pkt->ip.ttl              = 64;
    pkt->ip.proto            = IP_PROTOCOL_UDP;
    //pkt->ip_csum             = ;
    pkt->ip.addr_src.addr[0] = (ip_addr >> 24) & 0xff;
    pkt->ip.addr_src.addr[1] = (ip_addr >> 16) & 0xff;
    pkt->ip.addr_src.addr[2] = (ip_addr >>  8) & 0xff;
    pkt->ip.addr_src.addr[3] = (ip_addr      ) & 0xff;
    pkt->ip.addr_dst.addr[0] = (ip_dest >> 24) & 0xff;
    pkt->ip.addr_dst.addr[1] = (ip_dest >> 16) & 0xff;
    pkt->ip.addr_dst.addr[2] = (ip_dest >>  8) & 0xff;
    pkt->ip.addr_dst.addr[3] = (ip_dest      ) & 0xff;
}

static uint16_t ip_checksum(ip_header_t *ip)
{
    uint16_t *data = (uint16_t *)ip;
    int count = 10;
    uint32_t csum  = 0;

    while (count--)
        csum += *data++;
    csum = (csum >> 16) + (csum & 0xffff);
    csum = (csum >> 16) + (csum & 0xffff);

    return ~((uint16_t)csum & 0xffff);
}

int ip_packet_send_ll(ip_packet_t *pkt, uint16_t pktdatasize, const void *data, uint16_t datasize)
{
    pkt->ip.len  = htons(sizeof(ip_header_t) + pktdatasize + datasize);
    pkt->ip.csum = 0;
    pkt->ip.csum = ip_checksum(&pkt->ip);

    return eth_packet_send_ll((eth_packet_t *)pkt, sizeof(ip_header_t) + pktdatasize, data, datasize);
}

int handle_rx_ipv4(uint16_t len, const uint8_t *hdr, uint16_t hdr_len)
{
    const ip_packet_t *pkt = (const ip_packet_t *)hdr;

    /* Fragments aren't reassembled: drop them all (MF or an offset), as the
     * first one looks like a whole packet. The headers after this one are at
     * fixed offsets, so IP options are dropped too. */
    if (pkt->ip.hlen != 0x45 || (pkt->ip.flags & 0x3f) != 0 || pkt->ip.frag_offset != 0)
        return -1;

    /* A frame may be longer than its IP packet (padding, FCS). One that is
     * shorter than ip.len claims is dropped, as a handler would read past it
     * into the following frames. */
    if (sizeof(eth_header_t) + ntohs(pkt->ip.len) > len)
        return -1;

    switch (pkt->ip.proto) {
        case IP_PROTOCOL_UDP:
            return handle_rx_udp(hdr, hdr_len);
        default:
            //M_DEBUG("ministack: ipv4: protocol 0x%X\n", pkt->ip.proto);
            return -1;
    }
}

void ms_ip_set_ip(uint32_t ip)
{
    ip_addr = ip;
}

uint32_t ms_ip_get_ip(void)
{
    return ip_addr;
}

void ms_ip_set_route(uint32_t mask, uint32_t gw)
{
    ip_mask = mask;
    ip_gw   = gw;
}
