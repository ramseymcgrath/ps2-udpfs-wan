/*
 * udpfs_pops.irx: takes the place of POPStarter's USB driver (usbd.irx) and
 * serves its "mass" device from a UDPFS server. dev9, smap, ministack and
 * udpfs are built into this one module, as POPStarter loads no others.
 *
 * What POPStarter needs from the module that takes the driver's place (the
 * "bdm" library, a start that doesn't wait for the network) is from UDPFS
 * Assault, Copyright (c) 2026 Okeanos, licensed under the Academic Free
 * License version 2.0.
 */
#include <irx.h>
#include <loadcore.h>
#include <stdint.h>
#include <thbase.h>

#include "card.h"
#include "ip_route.h"
#include "main.h"
#include "mass.h"
#include "ministack_ip.h"
#include "power.h"
#include "smap.h"
#include "udpfs_core.h"
#include "v2/netargs.h"

#define START_THREAD_PRIO  0x40
#define START_THREAD_STACK 0x2000

IRX_ID(MODNAME, 1, 0);

extern struct irx_export_table _exp_bdm;

/* Entry points of the other modules */
int dev9_start(int argc, char *argv[]);
int smap_init(int argc, char *argv[]);

static char g_config[CARD_CONFIG_SIZE];

/* No resolver needed: NHDDL writes the server's address, not its name */
int ms_dns_resolve(const char *name, uint32_t *ip)
{
    (void)name;
    (void)ip;
    return -1;
}

static int start_net(void)
{
    static char dev9_name[] = "dev9";
    char *dev9_argv[] = {dev9_name};
    char *argv[CARD_MAX_ARGS] = {0};
    const char *val;
    uint32_t ip = 0, mask = 0, gw = 0;
    uint16_t port;
    int i, argc = card_split_args(g_config, argv);

    for (i = 1; i < argc; i++) {
        if (na_arg_is(argv[i], "ip=", &val))
            na_parse_server(val, &ip, &port);
        else if (na_arg_is(argv[i], "mask=", &val))
            na_parse_server(val, &mask, &port);
        else if (na_arg_is(argv[i], "gw=", &val))
            na_parse_server(val, &gw, &port);
    }
    if (ip == 0) {
        M_PRINTF("no address in " CARD_CONFIG "\n");
        return -1;
    }
    if (!ip_route_ok(ip, mask, gw))
        mask = gw = 0;

    if (dev9_start(1, dev9_argv) != MODULE_RESIDENT_END)
        return -1;
    smap_register_rx_callback(handle_rx_eth, 44); /* ETH+IP+UDP + app hdr, as ministack */
    if (smap_init(0, NULL) < 0)
        return -1;
    ms_ip_set_ip(ip);
    ms_ip_set_route(mask, gw);
    udpfs_core_parse_args(argc, argv); /* server= key= */
    return udpfs_core_init();
}

static void start_thread(void *arg)
{
    int r = start_net();
    (void)arg;

    if (r < 0)
        M_PRINTF("no connection (%d)\n", r);
    mass_ready(); /* without a connection, requests fail */
}

int _start(int argc, char *argv[])
{
    iop_thread_t thread;
    int tid;
    (void)argc;
    (void)argv;

    if (RegisterLibraryEntries(&_exp_bdm) != 0)
        return MODULE_NO_RESIDENT_END;
    card_read_config(g_config); /* here, as the cards may be gone once this returns */
    if (mass_init() < 0) {
        ReleaseLibraryEntries(&_exp_bdm);
        return MODULE_NO_RESIDENT_END;
    }
    if (power_init() < 0)
        M_PRINTF("no RESET button\n");

    /* The loader must not wait for the network */
    thread.attr = TH_C;
    thread.option = 0;
    thread.thread = start_thread;
    thread.stacksize = START_THREAD_STACK;
    thread.priority = START_THREAD_PRIO;
    tid = CreateThread(&thread);
    if (tid < 0 || StartThread(tid, NULL) < 0)
        mass_ready();
    return MODULE_RESIDENT_END;
}
