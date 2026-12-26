#include "ministack_arp.h"
#include "ministack_ip.h"
#include "smap.h" /* for SMAPGetMACAddress, smap_transmit (via eth_packet_send_ll) */

#include <sysclib.h>
#include <thbase.h>  /* for DelayThread */


typedef struct {
    uint8_t  mac[6];
    volatile uint32_t ip; /* 0 = free. The smap RX thread changes entries at any time */
} arp_entry_t;
#define MS_ARP_ENTRIES 8
static arp_entry_t arp_table[MS_ARP_ENTRIES];

static arp_entry_t *arp_find(uint32_t ip)
{
    int i;

    for (i=0; i<MS_ARP_ENTRIES; i++) {
        if (arp_table[i].ip == ip)
            return &arp_table[i];
    }
    return NULL;
}

int arp_add_entry(uint32_t ip, const uint8_t mac[6])
{
    // Update the existing entry, or take a free one (ip 0). When the table is
    // full, the entries are replaced in turn
    static int next;
    arp_entry_t *e = arp_find(ip);

    if (e == NULL)
        e = arp_find(0);
    if (e == NULL) {
        e = &arp_table[next];
        next = (next + 1) % MS_ARP_ENTRIES;
        e->ip = 0;
    }
    memcpy(e->mac, mac, 6);
    e->ip = ip;
    return 0;
}

int arp_lookup(uint32_t ip, uint8_t mac[6])
{
    arp_entry_t *e = arp_find(ip);

    if (e == NULL)
        return -1;
    memcpy(mac, e->mac, 6);
    return e->ip == ip ? 0 : -1; // replaced while it was copied
}

/*
 * Send a request (mac NULL: broadcast, target MAC zero) or a reply to mac,
 * from our address, about target_ip.
 * The packet is on the stack: smap_transmit copies it out before returning,
 * and callers (any sender's thread, and the smap RX thread for replies) do
 * not share a buffer.
 */
static void arp_send(uint16_t oper, const uint8_t *mac, uint32_t target_ip)
{
    arp_packet_t p;

    if (mac != NULL) {
        memcpy(p.eth.addr_dst, mac, 6);
        memcpy(p.arp.target_mac, mac, 6);
    } else {
        memset(p.eth.addr_dst, 0xff, 6);
        memset(p.arp.target_mac, 0, 6);
    }
    SMAPGetMACAddress(p.eth.addr_src);
    memcpy(p.arp.sender_mac, p.eth.addr_src, 6);
    p.eth.type = htons(ETH_TYPE_ARP);
    p.arp.htype = htons(1); // ethernet
    p.arp.ptype = htons(ETH_TYPE_IPV4);
    p.arp.hlen = 6;
    p.arp.plen = 4;
    p.arp.oper = htons(oper);
    p.arp.sender_ip = htonl(ms_ip_get_ip());
    p.arp.target_ip = htonl(target_ip);
    eth_packet_send_ll((eth_packet_t *)&p, sizeof(arp_header_t), NULL, 0);
}

int arp_resolve(uint32_t ip, uint8_t mac[6])
{
    int retry;

    if (arp_lookup(ip, mac) == 0)
        return 0;

    for (retry=0; retry<5; retry++) {
        arp_send(1, NULL, ip); // request
        DelayThread(100 * 1000); // 100ms
        if (arp_lookup(ip, mac) == 0)
            return 0;
    }
    return -1;
}

void arp_announce(void)
{
    arp_send(1, NULL, ms_ip_get_ip());
}

int handle_rx_arp(const uint8_t *hdr)
{
    const arp_packet_t *req = (const arp_packet_t *)hdr;
    uint32_t sender_ip = ntohl(req->arp.sender_ip);
    int for_us = ms_ip_get_ip() != 0 && ntohl(req->arp.target_ip) == ms_ip_get_ip();

    // Learn the sender of packets for us. Other hosts would fill the table, so
    // their packets only update an entry that is already there
    if (sender_ip != 0 && (for_us || arp_find(sender_ip) != NULL))
        arp_add_entry(sender_ip, req->arp.sender_mac);

    // A request for our address: answer from it (the request's target)
    if (ntohs(req->arp.oper) == 1 && for_us)
        arp_send(2, req->arp.sender_mac, sender_ip); // reply

    return -1;
}
