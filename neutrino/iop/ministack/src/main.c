#include <stdio.h>
#include <loadcore.h>
#include <irx.h>
#include <sysclib.h>

#include "main.h"
#include "smap.h"
#include "ministack_eth.h"
#include "ministack_ip.h"
#include "udptty.h"
#ifndef MINISTACK_LITE
#include "dhcp.h"
#include "dns.h"
#else
#include "dns_proto.h" /* DNS_FAILED */
#endif
#include "ip_route.h"
#include "ministack_netcfg.h"

IRX_ID(MODNAME, 0x1, 0x0);

extern struct irx_export_table _exp_mstack;

static ms_netcfg_t g_netcfg;

/* Exported: how we got our address (see ministack_netcfg.h) */
const ms_netcfg_t *ms_get_netcfg(void)
{
    return &g_netcfg;
}

#ifndef MINISTACK_LITE
/* Exported: look a host name up (see dns.h). The address is also kept in
 * the netcfg, so the EE loader can hand it to the in-game udpfs. */
int ms_dns_resolve(const char *name, uint32_t *ip)
{
    int r = dns_resolve(name, ip);
    if (r == 0) {
        g_netcfg.dns_last = *ip;
        g_netcfg.flags |= MS_NETCFG_DNS_LAST;
    }
    return r;
}
#else
/* Exported (slot 8, so importers of 1.2 still link): the lite build has no
 * resolver. The loader only picks it when nothing needs one. */
int ms_dns_resolve(const char *name, uint32_t *ip)
{
    (void)ip;
    M_PRINTF("lite: no DNS, cannot look up %s\n", name);
    return DNS_FAILED;
}
#endif

static uint32_t parse_ip(const char *sIP)
{
    int cp = 0, digits = 0;
    uint32_t part[4] = {0,0,0,0};

    while(*sIP != 0) {
        if(*sIP == '.') {
            if (digits == 0)
                return 0; // Empty part ("1..2.3")
            digits = 0;
            cp++;
            if (cp >= 4)
                return 0; // Too many dots
        } else if(*sIP >= '0' && *sIP <= '9') {
            digits++;
            part[cp] = (part[cp] * 10) + (*sIP - '0');
            if (part[cp] > 255)
                return 0; // Too big number
        } else {
            return 0; // Invalid character
        }
        sIP++;
    }

    if (cp != 3 || digits == 0)
        return 0; // Too little dots, or nothing after the last one

    return IP_ADDR((uint8_t)part[0], (uint8_t)part[1], (uint8_t)part[2], (uint8_t)part[3]);
}

/*
 * Arguments:
 *   ip=a.b.c.d          static address
 *   ip=dhcp             lease an address with DHCP
 *   dhcp_prev=a.b.c.d   with DHCP: confirm this earlier lease first
 *                       (INIT-REBOOT), so a reload keeps the same address
 *   dhcp_fallback=a.b.c.d  with DHCP: address to use when no lease is had
 *   mask=a.b.c.d        with a static ip=: subnet mask (default 255.255.255.0
 *                       when gw= is given)
 *   gw=a.b.c.d          with a static ip=: router for destinations outside
 *                       the subnet. It must be in our subnet itself.
 *                       Without it nothing is routed.
 *                       DHCP takes both from the lease instead.
 *   dns=a.b.c.d         DNS server for host names (udpfs server=). Used
 *                       with DHCP too, in place of the lease's.
 * Without ip=, or if DHCP fails without dhcp_fallback=, ministack uses its
 * built-in default address.
 * ministack_lite.irx (MINISTACK_LITE) takes the same arguments but has no
 * DHCP: ip=dhcp gives the dhcp_fallback= or default address, logged. It
 * ignores dhcp_prev= and dns= (it has no resolver).
 */
int _start(int argc, char *argv[])
{
    int i;
    int use_dhcp = 0;
    uint32_t fallback_ip = 0, mask = 0, gw = 0, dns = 0;
#ifndef MINISTACK_LITE
    uint32_t prev_ip = 0;
#endif

    /* Before anything is hooked: this fails when another ministack is loaded,
     * and this module is then freed. smap and the tty device must not be left
     * pointing into it. */
    if (RegisterLibraryEntries(&_exp_mstack) != 0) {
        M_DEBUG("module already loaded\n");
        return MODULE_NO_RESIDENT_END;
    }

    /* Register RX callback with the smap driver, pre-reading 44 bytes (ETH+IP+UDP + app hdr) */
    smap_register_rx_callback(handle_rx_eth, 44);

    /* Parse command line IP address */
    for (i=1; i<argc; i++) {
        M_DEBUG("argv[%d] = %s\n", i, argv[i]);
        if (!strncmp(argv[i], "ip=", 3)) {
            uint32_t ip;
            if (!strcmp(&argv[i][3], "dhcp")) {
                use_dhcp = 1;
                continue;
            }
            ip = parse_ip(&argv[i][3]);
            if (ip != 0) {
                ms_ip_set_ip(ip);
                use_dhcp = 0;
            } else {
                M_PRINTF("invalid %s, using DHCP\n", argv[i]);
                use_dhcp = 1;
            }
#ifndef MINISTACK_LITE
        } else if (!strncmp(argv[i], "dhcp_prev=", 10)) {
            prev_ip = parse_ip(&argv[i][10]);
#endif
        } else if (!strncmp(argv[i], "dhcp_fallback=", 14)) {
            fallback_ip = parse_ip(&argv[i][14]);
        } else if (!strncmp(argv[i], "mask=", 5)) {
            mask = parse_ip(&argv[i][5]);
        } else if (!strncmp(argv[i], "gw=", 3)) {
            gw = parse_ip(&argv[i][3]);
#ifndef MINISTACK_LITE
        } else if (!strncmp(argv[i], "dns=", 4)) {
            dns = parse_ip(&argv[i][4]);
            if (dns == 0)
                M_PRINTF("invalid %s, ignored\n", argv[i]);
#endif
        }
    }

    /* Before udptty_init: it builds its packet header with our address */
#ifdef MINISTACK_LITE
    if (use_dhcp) {
        /* The loader never asks this of the lite build, so log it */
        M_PRINTF("lite: no DHCP, using the %s address\n", fallback_ip != 0 ? "dhcp_fallback" : "default");
        if (fallback_ip != 0)
            ms_ip_set_ip(fallback_ip);
    }
#else
    if (use_dhcp) {
        dhcp_reply_t lease;
        if (dhcp_acquire(prev_ip, &lease) == 0) {
            /* The lease's route replaces any mask=/gw=. A lease without a
             * mask gives no route: guessing one could send a neighbour's
             * packets to the router. */
            mask = lease.mask;
            gw   = lease.mask != 0 ? lease.router : 0;
            if (lease.mask == 0 && lease.router != 0)
                M_PRINTF("dhcp: lease has no subnet mask, not routing\n");
            if (dns == 0)
                dns = lease.dns;
            g_netcfg.server  = lease.server_id;
            g_netcfg.lease_s = lease.lease_s;
            g_netcfg.flags   = MS_NETCFG_DHCP;
        } else if (fallback_ip != 0) {
            M_PRINTF("dhcp failed, using dhcp_fallback\n");
            ms_ip_set_ip(fallback_ip);
        } else {
            M_PRINTF("dhcp failed, using the default address\n");
        }
    }
#endif
    if (gw != 0 && mask == 0)
        mask = IP_ADDR(255, 255, 255, 0);
    if ((gw != 0 || mask != 0) && !ip_route_ok(ms_ip_get_ip(), mask, gw)) {
        /* e.g. a router outside our subnet, which ARP could never find */
        if (gw != 0)
            M_PRINTF("mask/gw do not fit our address, not routing\n");
        mask = 0;
        gw   = 0;
    }
    ms_ip_set_route(mask, gw);
    g_netcfg.ip     = ms_ip_get_ip();
    g_netcfg.mask   = mask;
    g_netcfg.router = gw;
    g_netcfg.dns    = dns;
#ifndef MINISTACK_LITE
    dns_set_server(dns);
#endif

    udptty_init();

    return MODULE_RESIDENT_END;
}
