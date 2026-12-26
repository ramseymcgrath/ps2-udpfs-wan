#include <bdm.h>
#include <loadcore.h>
#include <string.h>
#include <thbase.h>

#include "card.h"
#include "check.h"
#include "mass.h"
#include "ministack_ip.h"
#include "power.h"
#include "smap.h"
#include "udpfs_core.h"

int module_start(int argc, char *argv[]);

struct irx_export_table _exp_bdm;

/* Every call the driver makes, in order, one letter each */
static char calls[32];
static const char *settings;
static int fail; /* the call that fails */
static void (*net_thread)(void *);
static uint32_t ip, mask, gw;
static char core_args[256];

static int call(char c)
{
    size_t n = strlen(calls);
    CHECK(n < sizeof(calls) - 1);
    calls[n] = c;
    return fail == c;
}

int RegisterLibraryEntries(struct irx_export_table *exports)
{
    CHECK(exports == &_exp_bdm);
    return call('b') ? -1 : 0;
}

int ReleaseLibraryEntries(struct irx_export_table *exports)
{
    CHECK(exports == &_exp_bdm);
    call('l');
    return 0;
}

int card_read_config(char text[CARD_CONFIG_SIZE])
{
    call('c');
    strcpy(text, settings);
    return (int)strlen(text);
}

int card_split_args(char *text, char *argv[CARD_MAX_ARGS])
{
    int argc = 1;
    for (text = strtok(text, " "); text != NULL; text = strtok(NULL, " "))
        argv[argc++] = text;
    return argc;
}

int mass_init(void)
{
    return call('m') ? -1 : 0;
}

void mass_ready(void)
{
    call('r');
}

int power_init(void)
{
    return call('w') ? -1 : 0;
}

int CreateThread(iop_thread_t *thread)
{
    net_thread = thread->thread;
    return call('t') ? -1 : 7;
}

int StartThread(int thid, void *arg)
{
    (void)arg;
    CHECK_EQ(thid, 7);
    return call('T') ? -1 : 0;
}

int dev9_start(int argc, char *argv[])
{
    CHECK_EQ(argc, 1);
    CHECK(strcmp(argv[0], "dev9") == 0);
    return call('d') ? MODULE_NO_RESIDENT_END : MODULE_RESIDENT_END;
}

int handle_rx_eth(uint16_t len, const uint8_t *hdr, uint16_t hdr_len)
{
    (void)len;
    (void)hdr;
    (void)hdr_len;
    return 0;
}

int smap_register_rx_callback(int (*cb)(uint16_t, const uint8_t *, uint16_t), uint16_t n_bytes)
{
    CHECK(cb == handle_rx_eth);
    CHECK_EQ(n_bytes, 44);
    call('x');
    return 0;
}

int smap_init(int argc, char *argv[])
{
    (void)argv;
    CHECK_EQ(argc, 0);
    return call('s') ? -1 : 0;
}

void ms_ip_set_ip(uint32_t addr)
{
    call('i');
    ip = addr;
}

void ms_ip_set_route(uint32_t m, uint32_t g)
{
    call('g');
    mask = m;
    gw = g;
}

void udpfs_core_parse_args(int argc, char *argv[])
{
    int i;
    call('p');
    for (i = 1; i < argc; i++) {
        strcat(core_args, argv[i]);
        strcat(core_args, "|");
    }
}

int udpfs_core_init(void)
{
    return call('u') ? -1 : 0;
}

/* Loads the driver, then runs its network thread if it started one */
static int load(const char *text, int failing)
{
    char name[] = "usbd.irx";
    char *argv[] = {name, NULL};
    int r;

    memset(calls, 0, sizeof(calls));
    core_args[0] = 0;
    ip = mask = gw = 0;
    net_thread = NULL;
    settings = text;
    fail = failing;
    r = module_start(1, argv);
    if (strchr(calls, 'T') != NULL && failing != 'T') {
        CHECK(strchr(calls, 'r') == NULL); /* requests still wait */
        net_thread(NULL);
    }
    return r;
}

#define SETTINGS "ip=192.168.3.141 mask=255.255.254.0 gw=192.168.3.1 server=192.168.90.88:62977 key=00"

static void test_load(void)
{
    CHECK_EQ(load(SETTINGS, 0), MODULE_RESIDENT_END);
    CHECK(strcmp(calls, "bcmwtTdxsigpur") == 0);
    CHECK_EQ(ip, IP_ADDR(192, 168, 3, 141));
    CHECK_EQ(mask, IP_ADDR(255, 255, 254, 0));
    CHECK_EQ(gw, IP_ADDR(192, 168, 3, 1));
    CHECK(strstr(core_args, "server=192.168.90.88:62977|key=00|") != NULL);
}

static void test_route(void)
{
    /* No router, or one that isn't on our subnet: everything is on-link */
    load("ip=10.0.0.2 server=10.0.0.1", 0);
    CHECK_EQ(ip, IP_ADDR(10, 0, 0, 2));
    CHECK_EQ(mask, 0);
    CHECK_EQ(gw, 0);
    load("ip=10.0.0.2 mask=255.255.255.0 gw=10.0.1.1 server=10.0.0.1", 0);
    CHECK_EQ(mask, 0);
    CHECK_EQ(gw, 0);
}

/* Whatever fails, requests must get an error and not wait forever */
static void test_failures(void)
{
    static const char steps[] = "dsu";
    const char *p;

    CHECK_EQ(load("", 0), MODULE_RESIDENT_END);
    CHECK(strcmp(calls, "bcmwtTr") == 0);
    CHECK_EQ(load("ip=nonsense server=10.0.0.1", 0), MODULE_RESIDENT_END);
    CHECK(strcmp(calls, "bcmwtTr") == 0);
    for (p = steps; *p != 0; p++) {
        CHECK_EQ(load(SETTINGS, *p), MODULE_RESIDENT_END);
        CHECK_EQ(calls[strlen(calls) - 1], 'r');
        CHECK(*p == 'u' || strchr(calls, 'u') == NULL);
    }
    /* Games run without the RESET button too */
    CHECK_EQ(load(SETTINGS, 'w'), MODULE_RESIDENT_END);
    CHECK(strcmp(calls, "bcmwtTdxsigpur") == 0);
    CHECK_EQ(load(SETTINGS, 't'), MODULE_RESIDENT_END);
    CHECK(strcmp(calls, "bcmwtr") == 0);
    CHECK_EQ(load(SETTINGS, 'T'), MODULE_RESIDENT_END);
    CHECK(strcmp(calls, "bcmwtTr") == 0);
}

/* The module is unloaded again, so nothing of it may be left running */
static void test_not_loaded(void)
{
    CHECK_EQ(load(SETTINGS, 'b'), MODULE_NO_RESIDENT_END);
    CHECK(strcmp(calls, "b") == 0);
    CHECK_EQ(load(SETTINGS, 'm'), MODULE_NO_RESIDENT_END);
    CHECK(strcmp(calls, "bcml") == 0);
}

static void test_bdm(void)
{
    struct block_device *devices[3];

    memset(devices, 0xff, sizeof(devices));
    bdm_get_bd(devices, 2);
    CHECK(devices[0] == NULL);
    CHECK(devices[1] == NULL);
    CHECK(devices[2] != NULL);
    bdm_connect_bd(devices[2]);
    bdm_disconnect_bd(devices[2]);
    bdm_connect_fs(NULL);
    bdm_disconnect_fs(NULL);
    bdm_RegisterCallback(NULL);
}

int main(void)
{
    RUN(test_load);
    RUN(test_route);
    RUN(test_failures);
    RUN(test_not_loaded);
    RUN(test_bdm);
    return DONE("main");
}
