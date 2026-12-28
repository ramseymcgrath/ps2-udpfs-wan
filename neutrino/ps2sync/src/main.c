/*
 * ps2sync: copies NEUTRINO-V2/ from the udpfs v2 server to the internal HDD's
 * exFAT neutrino/ folder and verifies every file (see docs/PS2SYNC.md in the
 * root of this repo).
 *
 * All IOP modules are embedded, so nothing is loaded from the drive.
 * The screen shows what is going on, and the lines that say what went wrong.
 * Every line goes to printf (udptty, UDP :18194). Lines from before ministack
 * is up are replayed once it is.
 *
 * argv: -n       dry run (compare and fetch, write nothing)
 *       -y       sync without asking
 *       ip=a.b.c.d  static PS2 address for ministack (default: DHCP, or
 *                   192.168.3.5 without a lease, so a sync still works)
 *       server=entry[,entry...]  udpfs servers to try in order. Each is an
 *                   IPv4 address or host name with an optional :port.
 *       key=<32 hex>           udpfs key for a server that requires one
 *       -boot    unattended, for the boot loader: no questions, then run
 *                the first next= that exists, whatever the sync did (no
 *                network, server down, bad files: the old set boots).
 *                Only syncs with a key. Hold SELECT while it starts to skip
 *                the sync.
 *       next=<path>   program to run after a -boot sync (up to 3, tried
 *                in order), e.g. next=mass0:/neutrino/nhddl-v2.elf
 *       --       every argument after this goes to the next= program
 * With a key (here or in nhddl.yaml) the manifest must be signed with it
 * (MANIFEST.sig, scripts/mkmanifest.sh) or nothing is synced.
 * Without server=/key= here, the servers (udpfs_servers, or else
 * udpfs_server) and udpfs_key are read from the HDD's neutrino/nhddl.yaml,
 * so a PS2 set up for a remote server syncs from it too. A static ip= cannot
 * reach a server outside its subnet, since no router is passed. DHCP gets the
 * router with the lease.
 * Without -n/-y the pad picks: X = sync, O = dry run, TRIANGLE = exit.
 */
#define NEWLIB_PORT_AWARE /* fileXio used directly, never mixed with newlib fds */
#include <delaythread.h>
#include <elf-loader.h>
#include <fileXio_rpc.h>
#include <io_common.h>
#include <iopcontrol.h>
#include <iopheap.h>
#include <kernel.h>
#include <libcdvd.h>
#include <libpad.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <sifrpc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../common/include/ministack_netcfg.h"
#include "clock.h"
#include "hmac.h"
#include "manifest.h"
#include "screen.h"
#include "sync.h"
#include "vfs_ps2.h"
#include "yamlcfg.h"

#ifndef PS2SYNC_REV
#define PS2SYNC_REV "dev"
#endif

#define SRC_ROOT "udpfs:/NEUTRINO-V2"

/* ---- embedded IRX (bin2c) ---- */
#define IRX(n) extern unsigned char n##_irx[]; extern unsigned int size_##n##_irx;
IRX(iomanX) IRX(fileXio) IRX(sio2man) IRX(padman) IRX(dev9_ns) IRX(bdm) IRX(bdmfs_fatfs)
IRX(ata_bd) IRX(smap) IRX(ministack) IRX(udpfs_ioman)

/* ---- logging: screen + printf ---- */
static char g_early[6144]; /* lines printed before udptty existed */
static int g_tty_up;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    screen_log(line);
    if (g_tty_up) {
        printf("ps2sync: %s", line);
        fflush(stdout);
    } else if (strlen(g_early) + strlen(line) + 1 < sizeof(g_early)) {
        strcat(g_early, line);
    }
}

static void tty_ready(void)
{
    char *s = g_early, *nl;
    g_tty_up = 1;
    printf("ps2sync: ---- udptty up, replaying earlier lines ----\n");
    while (*s && (nl = strchr(s, '\n')) != NULL) {
        *nl = '\0';
        printf("ps2sync: %s\n", s);
        s = nl + 1;
    }
    fflush(stdout);
}

static void delay_ms(int ms)
{
    DelayThread(ms * 1000);
}

/* ---- pad ---- */
static char g_pad_area[256] __attribute__((aligned(64)));
static int g_pad_ok;

static void pad_start(void)
{
    int i, r;
    padInit(0);
    r = padPortOpen(0, 0, g_pad_area);
    if (r == 0) {
        logf_("pad: padPortOpen failed\n");
        return;
    }
    for (i = 0; i < 300; i++) { /* ~3 s */
        int st = padGetState(0, 0);
        if (st == PAD_STATE_STABLE || st == PAD_STATE_FINDCTP1) {
            g_pad_ok = 1;
            return;
        }
        delay_ms(10);
    }
    logf_("pad: controller in port 1 not ready\n");
}

static unsigned pad_buttons(void)
{
    struct padButtonStatus b;
    int st = padGetState(0, 0);
    if (st != PAD_STATE_STABLE && st != PAD_STATE_FINDCTP1)
        return 0;
    if (padRead(0, 0, &b) == 0)
        return 0;
    return 0xffff ^ b.btns;
}

/* Wait for release, then for one of mask. Returns the button pressed.
 * Keeps polling for the pad to come up if it was not ready. */
static unsigned pad_wait(unsigned mask)
{
    unsigned b;
    while (pad_buttons() & mask)
        delay_ms(16);
    for (;;) {
        b = pad_buttons() & mask;
        if (b)
            return b;
        delay_ms(16);
    }
}

/* ---- IOP ---- */
static void iop_reset(void)
{
    SifInitRpc(0);
    while (!SifIopReset("", 0)) {
    }
    while (!SifIopSync())
        delay_ms(1); /* the screen moves while this waits */
    SifInitRpc(0);
    SifInitIopHeap();
    SifLoadFileInit();
    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();
}

static int load_irx(const char *name, unsigned char *buf, unsigned int size, const char *args, int arglen)
{
    int ret = 0, id;
    id = SifExecModuleBuffer(buf, size, arglen, args, &ret);
    if (id < 0) {
        logf_("  %-16s %6u B  LOAD FAILED id=%d\n", name, size, id);
        return -1;
    }
    if (ret == 1) /* MODULE_NO_RESIDENT_END */
        logf_("  %-16s %6u B  id=%d NOT RESIDENT (ret=1)\n", name, size, id);
    else
        logf_("  %-16s %6u B  id=%d ret=%d\n", name, size, id, ret);
    return (ret == 1) ? -2 : 0;
}

#define LOAD(n, a, al) load_irx(#n ".irx", n##_irx, size_##n##_irx, a, al)

/* ---- main ---- */
static int g_exit_code;
static int g_updated; /* files were replaced */

/* -boot: what runs next */
#define MAX_NEXT     3
#define MAX_NEXT_ARG 8
static int g_boot;
static const char *g_next[MAX_NEXT];
static int g_nnext;
static char *g_next_argv[1 + MAX_NEXT_ARG];
static int g_next_argc;

static int file_exists(const char *path)
{
    int fd = fileXioOpen(path, FIO_O_RDONLY);
    if (fd < 0)
        return 0;
    fileXioClose(fd);
    return 1;
}

/* Runs the first next= that exists. Returns only if none could be run. */
static void boot_next(void)
{
    int i;
    for (i = 0; i < g_nnext; i++) {
        if (!file_exists(g_next[i])) {
            logf_("next: %s not found\n", g_next[i]);
            continue;
        }
        logf_("Starting %s\n", g_next[i]);
        delay_ms(200);
        screen_stop();
        /* elf-loader passes the path as the program's argv[0] itself */
        LoadELFFromFile(g_next[i], g_next_argc, &g_next_argv[1]);
        screen_resume();
        logf_("next: %s did not start\n", g_next[i]);
    }
    logf_("ERROR: nothing to start (next= missing or not found)\n");
}

static char g_dev[8] = "mass0:"; /* the drive synced to */

/* Sets the PS2 clock from the udpfs server's, when they differ by more than
 * a few seconds. The server reports its UTC time on the reserved path
 * /.udpfs-now. With an older server, which doesn't, the clock is left alone. */
static void sync_clock(void)
{
    iox_stat_t st;
    sceCdCLOCK rtc;
    unsigned char want[8];
    long long now, was;

    if (fileXioGetStat("udpfs:/.udpfs-now", &st) < 0 || (now = clock_mtime_to_unix(st.mtime)) < 0) {
        logf_("Clock: server doesn't report its time, left alone\n");
        return;
    }
    if (!sceCdInit(SCECdINoD) || !sceCdReadClock(&rtc)) {
        logf_("Clock: can't read the PS2 clock\n");
        return;
    }
    was = clock_rtc_to_unix((const unsigned char *)&rtc);
    if (was >= 0 && was - now <= 2 && now - was <= 2)
        return;
    if (clock_unix_to_rtc(now, want) < 0) {
        logf_("Clock: server time out of range, left alone\n");
        return;
    }
    memcpy(&rtc, want, sizeof(rtc));
    if (!sceCdWriteClock(&rtc) || rtc.stat) {
        logf_("Clock: setting the PS2 clock failed\n");
        return;
    }
    if (was < 0)
        logf_("Clock: set from the server (it was invalid)\n");
    else
        logf_("Clock: set from the server (it was %lld s %s)\n", was > now ? was - now : now - was,
              was > now ? "fast" : "slow");
}

/* Shows how it went, then runs the next program or exits. */
static void finish(const char *status, const char *detail)
{
    fileXioSync(g_dev, 0);
    screen_status(status, detail);
    if (g_boot) {
        /* time to read the result, longer when something changed or went wrong */
        delay_ms(g_exit_code ? 4000 : g_updated ? 1500 : 500);
        boot_next();
        status = "Nothing to start";
        detail = "";
    }
    logf_("Press X to exit.%s\n", g_pad_ok ? "" : " (no pad: waiting for one in port 1)");
    screen_status(status, detail);
    screen_buttons(SCREEN_EXIT);
    pad_wait(PAD_CROSS);
    logf_("Exit(%d)\n", g_exit_code);
    delay_ms(200);
    screen_stop();
    Exit(g_exit_code);
}

/* The play history NHDDL shows as towers. Older servers don't have it. */
static void show_plays(vfs_t *fs)
{
    uint8_t *text = NULL;
    uint32_t len = 0;
    if (fs->read_all(fs->ctx, "udpfs:/nhddl/plays.txt", &text, &len, 256 * 1024) == 0)
        screen_plays(text, len);
    free(text);
}

static int find_drive(char *dst_root, char *bak_root, size_t n)
{
    int i, tries;
    char p[32];
    /* bdm mounts asynchronously after ata_bd finds the disk */
    for (tries = 0; tries < 40; tries++) { /* ~10 s */
        if (vfs_ps2_isdir("mass0:/"))
            break;
        delay_ms(250);
    }
    for (i = 0; i < 4; i++) {
        snprintf(p, sizeof(p), "mass%d:/", i);
        if (!vfs_ps2_isdir(p))
            continue;
        snprintf(p, sizeof(p), "mass%d:/neutrino", i);
        if (vfs_ps2_isdir(p)) {
            snprintf(dst_root, n, "mass%d:/neutrino", i);
            snprintf(g_dev, sizeof(g_dev), "mass%d:", i);
            snprintf(bak_root, n, "mass%d:/neutrino-bak", i);
            logf_("HDD: %s found%s\n", dst_root, i ? " (NOT mass0!)" : "");
            return 0;
        }
        logf_("HDD: mass%d: has no neutrino/ folder\n", i);
    }
    if (!vfs_ps2_isdir("mass0:/"))
        logf_("ERROR: no mass0: after 10 s (HDD/exFAT not mounted)\n");
    else
        logf_("ERROR: no neutrino/ folder on mass0..3, refusing to write\n");
    return -1;
}

/*
 * Reads the servers (udpfs_servers, or else udpfs_server) and udpfs_key from
 * <dst_root>/nhddl.yaml, unless argv already set them. A missing file or
 * setting is normal, and the server is then found by broadcast. The key is
 * never logged.
 * Returns 0 when read (or there is no nhddl.yaml), -1 when the file or its key
 * cannot be used. The caller must not sync then, since a key may be meant.
 */
static int read_server_cfg(vfs_t *fs, const char *dst_root, char *server, uint32_t server_n, char *key,
                           uint32_t key_n)
{
    char path[64];
    uint8_t *buf = NULL;
    uint32_t len = 0;
    int r, bad = 0;

    snprintf(path, sizeof(path), "%s/nhddl.yaml", dst_root);
    r = fs->read_all(fs->ctx, path, &buf, &len, 64 * 1024);
    if (r == SYNC_ENOENT)
        return 0;
    if (r != 0) {
        logf_("ERROR: cannot read %s (%d)\n", path, r);
        return -1;
    }
    if (!server[0] && yamlcfg_server((const char *)buf, len, server, server_n) < 0) {
        server[0] = 0;
        logf_("nhddl.yaml: udpfs_servers or udpfs_server too long, ignored\n");
    }
    if (!key[0] && yamlcfg_get((const char *)buf, len, "udpfs_key", key, key_n) < 0) {
        logf_("ERROR: nhddl.yaml: udpfs_key is not a 32-digit hex key\n");
        bad = 1;
    }
    free(buf);
    return bad ? -1 : 0;
}

/* Returns a negative value when the module reports that no server answered. */
static int log_server_report(int configured)
{
    udpfs_servers_report_t report = {0};

    if (fileXioDevctl("udpfs:", UDPFS_DEVCTL_GET_SERVERS, NULL, 0, &report, sizeof(report)) < 0 ||
        report.count > UDPFS_SERVERS_MAX || report.chosen < -1 || report.chosen >= (int32_t)report.count)
        return 0;

    for (uint32_t i = 0; i < report.count; i++) {
        const udpfs_server_entry_t *entry = &report.entries[i];
        switch (entry->result) {
        case UDPFS_SERVER_ANSWERED:
            logf_("UDPFS: using %s\n", entry->text);
            break;
        case UDPFS_SERVER_BAD_ENTRY:
            logf_("UDPFS: %s: bad entry\n", entry->text);
            break;
        case UDPFS_SERVER_LOOKUP_FAILED:
            logf_("UDPFS: %s: lookup failed (%d)\n", entry->text, (int)entry->detail);
            break;
        case UDPFS_SERVER_NO_ANSWER:
            logf_("UDPFS: %s: no answer\n", entry->text);
            break;
        }
    }
    if (report.ignored)
        logf_("UDPFS: ignoring %u extra server entries\n", (unsigned)report.ignored);
    if (report.chosen >= 0)
        return 0;
    if (report.broadcast_result == UDPFS_SERVER_ANSWERED) {
        if (configured)
            logf_("UDPFS: using broadcast discovery\n");
        return 0;
    }
    logf_("UDPFS: no server answered\n");
    return -1;
}

int main(int argc, char *argv[])
{
    static manifest_t m;
    static char dst_root[48], bak_root[48];
    /* NUL-separated module arguments */
    static const char dhcp_args[] = "ip=dhcp\0dhcp_fallback=192.168.3.5";
    char ipargs[40], summary[48];
    char server[160] = "";
    char key[34] = ""; /* one more than a key, so one that is too long is refused, not cut to fit */
    char fsargs[7 + sizeof(server) + 4 + sizeof(key)];
    uint8_t keybin[SYNC_KEY_LEN];
    int key_ok = 0, skip = 0, no_server;
    int fsargs_len = 0, have_drive;
    int ipargs_len = sizeof(dhcp_args), use_dhcp = 1;
    int dry = 0, ask = 1, i, r;
    /* why an argument was dropped, logged once there is a screen. Never holds a value */
    const char *dropped[32] = {0};
    vfs_t fs;
    sync_cfg_t cfg;
    sync_result_t res;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) {
            /* ExecPS2 hands the program at most 16 args in a small buffer */
            size_t total = 0;
            for (i++; i < argc && g_next_argc < MAX_NEXT_ARG && total + strlen(argv[i]) < 160; i++) {
                total += strlen(argv[i]) + 1;
                g_next_argv[1 + g_next_argc++] = argv[i];
            }
            for (; i < argc && i < 32; i++)
                dropped[i] = "no room left to pass it to next=";
            break;
        } else if (strcmp(argv[i], "-boot") == 0) {
            g_boot = 1;
            ask = 0;
        } else if (strcmp(argv[i], "-n") == 0) {
            dry = 1;
            ask = 0;
        } else if (strcmp(argv[i], "-y") == 0) {
            ask = 0;
        } else {
            const char *why = NULL;
            if (strncmp(argv[i], "next=", 5) == 0) {
                if (!argv[i][5])
                    why = "next= has no path";
                else if (strlen(argv[i]) >= 96)
                    why = "next= path is longer than 90 characters";
                else if (g_nnext >= MAX_NEXT)
                    why = "only 3 next= are used";
                else
                    g_next[g_nnext++] = argv[i] + 5;
            } else if (strncmp(argv[i], "ip=", 3) == 0) {
                if (strlen(argv[i]) >= sizeof(ipargs)) {
                    why = "ip= is too long";
                } else {
                    strcpy(ipargs, argv[i]);
                    ipargs_len = strlen(ipargs) + 1;
                    use_dhcp = 0;
                }
            } else if (strncmp(argv[i], "server=", 7) == 0) {
                if (strlen(argv[i] + 7) >= sizeof(server))
                    why = "server= is longer than 159 characters";
                else
                    strcpy(server, argv[i] + 7);
            } else if (strncmp(argv[i], "key=", 4) == 0) {
                if (!argv[i][4])
                    why = "key= is empty";
                snprintf(key, sizeof(key), "%s", argv[i] + 4);
            } else {
                why = "not known"; /* not printed, it may be a mistyped key */
            }
            if (why != NULL && i < 32)
                dropped[i] = why;
        }
    }
    if (use_dhcp)
        memcpy(ipargs, dhcp_args, sizeof(dhcp_args));

    screen_start(PS2SYNC_REV);
    screen_status("Getting ready", "");
    logf_("ps2sync %s - verified copy NEUTRINO-V2 -> HDD neutrino/\n", PS2SYNC_REV);
    for (i = 1; i < argc && i < 32; i++)
        if (dropped[i] != NULL)
            logf_("WARNING: argument %d ignored: %s\n", i, dropped[i]);
    logf_("Resetting IOP, loading embedded modules:\n");
    iop_reset();

    if (LOAD(iomanX, NULL, 0) < 0 || LOAD(fileXio, NULL, 0) < 0) {
        logf_("FATAL: iomanX/fileXio\n");
        for (;;)
            SleepThread();
    }
    fileXioInit();
    if (LOAD(sio2man, NULL, 0) == 0 && LOAD(padman, NULL, 0) == 0)
        pad_start();
    if (g_boot) {
        logf_("Boot mode: then %s%s\n", g_nnext ? g_next[0] : "(no next=!)", g_nnext > 1 ? " ..." : "");
        skip = (pad_buttons() & PAD_SELECT) != 0;
    }
    r = LOAD(dev9_ns, NULL, 0);
    if (r < 0)
        logf_("ERROR: dev9 did not load (network adapter missing?)\n");
    LOAD(bdm, NULL, 0);
    LOAD(bdmfs_fatfs, NULL, 0);
    LOAD(ata_bd, NULL, 0);
    /* The drive comes first, as its nhddl.yaml may name the server to sync from */
    have_drive = find_drive(dst_root, bak_root, sizeof(dst_root));
    vfs_ps2_init(&fs);
    memset(&cfg, 0, sizeof(cfg));
    cfg.fs = &fs;
    cfg.log = logf_;
    cfg.src_root = SRC_ROOT;
    cfg.dst_root = dst_root;
    cfg.bak_root = bak_root;
    /* Before the SELECT skip, which would otherwise boot a half swapped set */
    if (have_drive == 0 && !dry && sync_recover(&cfg) > 0)
        logf_("Recovered the files of a cut-off sync\n");
    if (skip) {
        /* after the drive: next= is usually on it */
        logf_("SELECT held: sync skipped\n");
        finish("Update skipped", "SELECT was held");
    }
    if (have_drive < 0) {
        g_exit_code = 2;
        finish("Update failed", ""); /* nothing to sync to, so skip the network */
    }
    if (read_server_cfg(&fs, dst_root, server, sizeof(server), key, sizeof(key)) < 0) {
        logf_("Nothing will be synced (a key may be meant; fix nhddl.yaml)\n");
        g_exit_code = 4;
        finish("Update failed", "");
    }
    if (key[0]) {
        key_ok = sync_parse_key(key, keybin) == 0;
        if (!key_ok) {
            logf_("ERROR: udpfs key is not 32 hex digits, nothing will be synced\n");
            g_exit_code = 4;
            finish("Update failed", "");
        }
    } else if (g_boot) {
        /* It runs what it fetched with nobody watching, so only use a signed set */
        logf_("Boot mode needs a udpfs key (signed manifest): sync skipped\n");
        g_exit_code = 4;
        finish("Update skipped", "");
    }
    if (server[0])
        fsargs_len += snprintf(&fsargs[fsargs_len], sizeof(fsargs) - fsargs_len, "server=%s", server) + 1;
    if (key[0])
        fsargs_len += snprintf(&fsargs[fsargs_len], sizeof(fsargs) - fsargs_len, "key=%s", key) + 1;
    if (server[0])
        logf_("udpfs server %s%s\n", server, key[0] ? " (with key)" : "");
    screen_status("Connecting", "");
    LOAD(smap, NULL, 0);
    if (use_dhcp)
        logf_("Getting a PS2 address with DHCP (up to 15 s)...\n");
    if (LOAD(ministack, ipargs, ipargs_len) == 0)
        tty_ready();
    logf_("Connecting to udpfs v2 server...\n");
    LOAD(udpfs_ioman, fsargs_len ? fsargs : NULL, fsargs_len);

    /* Read and write files in 64 KiB pieces, or in 16 KiB pieces if IOP memory
     * is short. A failed call leaves fileXio without a buffer. */
    if ((r = fileXioSetRWBufferSize(64 * 1024)) < 0) {
        logf_("Not enough memory for faster copying: %d\n", r);
        if ((r = fileXioSetRWBufferSize(16 * 1024)) < 0) {
            logf_("Failed to set up the file buffer: %d\n", r);
            g_exit_code = 2;
            finish("Update failed", "");
        }
    }

    r = log_server_report(server[0] != 0);
    {
        ms_netcfg_t nc;
        if (fileXioDevctl("udpfs:", UDPFS_DEVCTL_GET_NETCFG, NULL, 0, &nc, sizeof(nc)) == 0)
            logf_("PS2 %u.%u.%u.%u (%s)\n", (unsigned)(nc.ip >> 24), (unsigned)(nc.ip >> 16) & 0xff,
                  (unsigned)(nc.ip >> 8) & 0xff, (unsigned)nc.ip & 0xff,
                  (nc.flags & MS_NETCFG_DHCP) ? "DHCP" : (use_dhcp ? "no lease, fallback" : "static"));
        else
            logf_("PS2 %s\n", ipargs);
    }
    cfg.key = key_ok ? keybin : NULL;

    no_server = r < 0;
    if (!no_server) {
        show_plays(&fs);
        screen_status("Looking for updates", "");
    }
    if (no_server || sync_load_manifest(&cfg, &m) < 0) {
        logf_("Nothing changed. Is the server up, and is NEUTRINO-V2/MANIFEST.* there?\n");
        logf_("(-19 = no udpfs device: server not found at module start)\n");
        g_exit_code = 3;
        finish(no_server ? "Server can't be reached" : "Update failed", "");
    }

    if (ask && !g_pad_ok) {
        int t;
        for (t = 0; t < 500 && !g_pad_ok; t++) { /* ~5 s more */
            int st = padGetState(0, 0);
            g_pad_ok = (st == PAD_STATE_STABLE || st == PAD_STATE_FINDCTP1);
            delay_ms(10);
        }
        if (!g_pad_ok) {
            logf_("No controller: doing a DRY RUN only (nothing written)\n");
            ask = 0;
            dry = 1;
        }
    }
    if (ask) {
        unsigned b;
        logf_("X = SYNC now   O = dry run (no writes)   TRIANGLE = exit\n");
        screen_status("Update the files on this PS2?", "");
        screen_buttons(SCREEN_ASK);
        b = pad_wait(PAD_CROSS | PAD_CIRCLE | PAD_TRIANGLE);
        if (b & PAD_TRIANGLE) {
            logf_("Exit without changes\n");
            screen_stop();
            Exit(0);
        }
        dry = (b & PAD_CIRCLE) ? 1 : 0;
        screen_status("Looking for updates", "");
    }
    cfg.dry_run = dry;
    if (!dry)
        sync_clock();

    cfg.progress = screen_progress;
    logf_("ps2sync %s %s: %s -> %s\n", PS2SYNC_REV, dry ? "DRY RUN" : "SYNC", SRC_ROOT, dst_root);
    r = sync_run(&cfg, &m, &res);
    logf_("%d ok / %d skip / %d fail", res.ok, res.skip, res.fail);
    if (dry)
        logf_(" / %d would copy (dry run, nothing written)", res.would);
    logf_("\n");
    if (res.run_id)
        logf_("Backups of replaced files: %s/%04d\n", bak_root, res.run_id);
    if (r == 0) {
        /* Cover art: its index came in with the verified set. A failure here is only a warning. */
        static char idx_path[64], pack_path[64];
        sync_result_t cres;
        snprintf(idx_path, sizeof(idx_path), "%s/coverpack.idx", dst_root);
        snprintf(pack_path, sizeof(pack_path), "%s/covers.pak", dst_root);
        if (sync_covers(&cfg, idx_path, "udpfs:/ART/covers.pak", pack_path, &cres) < 0)
            logf_("WARNING: the covers are not complete, the rest is copied next time\n");
    }
    logf_("%s\n", r == 0 ? "RESULT: ALL GOOD" : "RESULT: FAILURES - see FAIL lines");
    g_exit_code = r == 0 ? 0 : 1;
    g_updated = res.ok > 0;
    summary[0] = '\0';
    if (r == 0 && (dry ? res.would : res.ok))
        snprintf(summary, sizeof(summary), dry ? "%d of %d files have an update" : "%d of %d files replaced",
                 dry ? res.would : res.ok, m.count);
    finish(r != 0 ? "Update failed" : !summary[0] ? "Up to date" : dry ? "Update available" : "Updated", summary);
    return 0;
}
