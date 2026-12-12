/*
 * ministack's network configuration, as the EE reads it.
 *
 * ministack fills it at module start (static ip= or a DHCP lease). udpfs_ioman
 * returns it to the EE through devctl("udpfs:", UDPFS_DEVCTL_GET_NETCFG), so a
 * loader can pass a leased address on to the next ministack load (ip=a.b.c.d)
 * instead of running DHCP again after an IOP reboot.
 *
 * Shared by IOP and EE code: keep it to fixed-size types.
 * Addresses are host byte order (192.168.1.2 == 0xC0A80102).
 */
#ifndef MINISTACK_NETCFG_H
#define MINISTACK_NETCFG_H

#include <stdint.h>

#define MS_NETCFG_DHCP     0x1 /* ip was leased by DHCP; otherwise static or the default */
#define MS_NETCFG_DNS_LAST 0x2 /* dns_last is set. Test this, not dns_last != 0: an
                                * older ministack's netcfg ends before dns_last, so
                                * a newer udpfs_ioman copies 4 bytes past it */

typedef struct
{
    uint32_t ip;
    uint32_t mask;    /* from the lease, 0 if unknown */
    uint32_t router;  /* from the lease, 0 if unknown */
    uint32_t server;  /* DHCP server, 0 if static */
    uint32_t lease_s; /* lease time granted, 0 if static */
    uint32_t flags;   /* MS_NETCFG_* */
    uint32_t dns;     /* DNS server (dns= or the lease), 0 if none. Added
                       * last: an EE built before it asks for the first 24
                       * bytes only (MS_NETCFG_V1_SIZE) */
    uint32_t dns_last; /* with MS_NETCFG_DNS_LAST: the address the last
                        * successful ms_dns_resolve gave. The EE loader hands
                        * it to the in-game udpfs, so the in-game ministack
                        * needs no resolver. Added last, like dns. */
} ms_netcfg_t;

#define MS_NETCFG_V1_SIZE 24

/* devctl on "udpfs:" (udpfs_ioman): buf = ms_netcfg_t, buflen >= MS_NETCFG_V1_SIZE;
 * min(buflen, sizeof(ms_netcfg_t)) bytes are written */
#define UDPFS_DEVCTL_GET_NETCFG 0x5501

/* devctl on "udpfs:" (udpfs_ioman): live link numbers for a launcher's
 * status line. buf = udpfs_live_stats_t, and min(buflen, sizeof) bytes are
 * written. Counters are free-running and wrap: take deltas */
#define UDPFS_DEVCTL_GET_STATS 0x5502
typedef struct
{
    uint32_t connected; /* 1 while a session is up */
    uint32_t srtt_ms;   /* smoothed round-trip time */
    uint32_t retx;      /* retransmitted packets */
    uint32_t rd_bytes;  /* bytes returned by read() */
    uint32_t rd_us;     /* microseconds spent inside read() */
} udpfs_live_stats_t;

#endif
