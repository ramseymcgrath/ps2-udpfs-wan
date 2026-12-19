/*
 * ps2sync: copy NEUTRINO-V2/ from the udpfs v2 server onto the internal
 * HDD's exFAT neutrino/ folder, verifying every file (design:
 * docs/specs/2026-11-20-ps2sync-design.md in the root repo).
 *
 * All IOP modules are embedded; nothing is loaded from the drive.
 * Every line goes to the screen and to printf (udptty, UDP :18194 once
 * ministack is up; earlier lines are replayed then).
 *
 * argv: -n       dry run (compare and fetch, write nothing)
 *       -y       sync without asking
 *       ip=a.b.c.d  static PS2 address for ministack (default: DHCP, and
 *                   192.168.3.5 if no lease is had, so a sync still works)
 *       server=entry[,entry...]  udpfs servers to try in order. Each is an
 *                   IPv4 address or host name with an optional :port.
 *       key=<32 hex>           udpfs key for a server that requires one
 *       -boot    unattended, for the boot loader: no questions, then run
 *                the first next= that exists, whatever the sync did (no
 *                network, server down, bad files: the old set boots).
 *                Hold SELECT while it starts to skip the sync.
 *       next=<path>   program to run after a -boot sync (up to 3, tried
 *                in order), e.g. next=mass0:/neutrino/nhddl-v2.elf
 *       --       every argument after this goes to the next= program
 * With a key (here or in nhddl.yaml) the manifest must be signed with it
 * (MANIFEST.sig, scripts/mkmanifest.sh) or nothing is synced.
 * Without server=/key= here, the servers (udpfs_servers, or else
 * udpfs_server) and udpfs_key are read from the HDD's neutrino/nhddl.yaml,
 * so a PS2 set up for a remote server syncs from it too. A static ip= cannot reach a server outside its subnet (no router
 * is passed); DHCP gets the router with the lease.
 * Without -n/-y the pad picks: X = sync, O = dry run, TRIANGLE = exit.
 */
#define NEWLIB_PORT_AWARE /* fileXio used directly, never mixed with newlib fds */
#include <debug.h>
#include <delaythread.h>
#include <elf-loader.h>
#include <fcntl.h>
#include <fileXio_rpc.h>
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
#define SCR_ROWS   26 /* rows used before scrolling */
#define SCR_COLS   80 /* libdebug wraps here */
#define BAR_ROW    27 /* progress bar, below the log */
#define BAR_CELLS  40
#define KEEP_LINES 12 /* lines kept on screen when scrolling */
static char g_lines[KEEP_LINES][96];
static int g_nlines;
static char g_early[6144]; /* lines printed before udptty existed */
static int g_tty_up;

/* libdebug colors are 0x00BBGGRR */
#define C_BLACK  0x000000
#define C_TEXT   0xd0d0d0
#define C_DIM    0x808080
#define C_RED    0x5050ff
#define C_GREEN  0x50e050
#define C_YELLOW 0x40d0ff
#define C_CYAN   0xffd040
#define C_HEADER 0xa04010 /* header bar */
#define C_TRACK  0x383838 /* empty part of the progress bar */
#define C_BTN_X  0xe8b27c
#define C_BTN_O  0x6666ff
#define C_BTN_TR 0xa0e040

static const char *g_mode = ""; /* right side of the header: SYNC, DRY RUN */
static int g_prog_phase = -1, g_prog_done, g_prog_total;

/* One full-width row of fg on bg, text centered or (center = 0) left. */
static void scr_band(u32 fg, u32 bg, const char *left, const char *right, int center)
{
    char row[SCR_COLS + 1];
    size_t n = strlen(left), rn = strlen(right);
    memset(row, ' ', SCR_COLS);
    row[SCR_COLS] = '\0';
    if (n > SCR_COLS)
        n = SCR_COLS;
    memcpy(row + (center ? (SCR_COLS - n) / 2 : 0), left, n);
    if (rn && rn + n < SCR_COLS)
        memcpy(row + SCR_COLS - rn - 1, right, rn);
    scr_setfontcolor(fg);
    scr_setbgcolor(bg);
    scr_printf("%s", row); /* 80 columns: libdebug moves to the next row itself */
    scr_setbgcolor(C_BLACK);
    scr_setfontcolor(C_TEXT);
}

static void draw_header(const char *note)
{
    char left[64];
    snprintf(left, sizeof(left), " ps2sync %s   NEUTRINO-V2 -> HDD neutrino/", PS2SYNC_REV);
    scr_band(0xffffff, C_HEADER, left, note && note[0] ? note : g_mode, 0);
    scr_printf("\n");
}

/* Big block-letter PS2SYNC with a cyan-to-blue gradient and a drop shadow,
 * the version and what it does beside it, then a header-colored rule. */
static void draw_logo(void)
{
    static const char font[6][5][5] = {
        {"####", "#..#", "####", "#...", "#..."}, /* P */
        {"####", "#...", "####", "...#", "####"}, /* S */
        {"####", "...#", "####", "#...", "####"}, /* 2 */
        {"#..#", "#..#", ".##.", ".##.", ".##."}, /* Y */
        {"#..#", "##.#", "#.##", "#..#", "#..#"}, /* N */
        {"####", "#...", "#...", "#...", "####"}, /* C */
    };
    static const char word[] = "PS2SYNC", glyphs[] = "PS2YNC";
    static const u32 row_color[5] = {0xffe8a0, 0xffd070, 0xf0b040, 0xe09020, 0xc07010};
    enum { W = 7 * 5 };
    char bm[5][W];
    char rev[40];
    int r, x, c, i;

    for (r = 0; r < 5; r++)
        for (i = 0; word[i]; i++) {
            const char *g = font[strchr(glyphs, word[i]) - glyphs][r];
            for (c = 0; c < 5; c++)
                bm[r][i * 5 + c] = c < 4 && g[c] == '#';
        }
    snprintf(rev, sizeof(rev), "ps2sync %s", PS2SYNC_REV);
    for (r = 0; r < 5; r++) {
        scr_printf("  ");
        for (x = 0; x < W; x++) {
            u32 col = C_BLACK;
            if (bm[r][x])
                col = row_color[r];
            else if (r > 0 && x > 0 && bm[r - 1][x - 1])
                col = 0x401808; /* shadow */
            scr_setbgcolor(col);
            scr_printf(" ");
        }
        scr_setbgcolor(C_BLACK);
        scr_printf("   ");
        switch (r) {
        case 1:
            scr_setfontcolor(0xffffff);
            scr_printf("%.38s", rev);
            break;
        case 2:
            scr_setfontcolor(C_DIM);
            scr_printf("verified updates from udpfs");
            break;
        case 3:
            scr_setfontcolor(C_DIM);
            scr_printf("NEUTRINO-V2 -> HDD neutrino/");
            break;
        }
        scr_setfontcolor(C_TEXT);
        scr_printf("\n");
    }
    scr_band(0xffffff, C_HEADER, "", g_mode, 0);
    scr_printf("\n");
}

static void draw_progress(void)
{
    char buf[BAR_CELLS + 1];
    int x = scr_getX(), y = scr_getY(), fill;
    if (g_prog_phase < 0 || g_prog_total <= 0)
        return;
    fill = g_prog_done * BAR_CELLS / g_prog_total;
    scr_setXY(0, BAR_ROW);
    scr_setfontcolor(C_TEXT);
    scr_printf(" %-9s %3d/%-3d ", g_prog_phase == 2 ? "Covers" : g_prog_phase ? "Swapping" : "Checking", g_prog_done, g_prog_total);
    memset(buf, ' ', BAR_CELLS);
    buf[fill] = '\0';
    scr_setbgcolor(g_prog_phase == 2 ? C_YELLOW : g_prog_phase ? C_CYAN : C_GREEN);
    scr_printf("%s", buf);
    buf[fill] = ' ';
    buf[BAR_CELLS - fill] = '\0';
    scr_setbgcolor(C_TRACK);
    scr_printf("%s", buf);
    scr_setbgcolor(C_BLACK);
    scr_setXY(x, y);
}

static void on_progress(int phase, int done, int total)
{
    g_prog_phase = phase;
    g_prog_done = done;
    g_prog_total = total;
    draw_progress();
}

static u32 line_color(const char *s)
{
    int indented = s[0] == ' ';
    while (*s == ' ' || *s == '\n')
        s++;
    if (!strncmp(s, "FAIL", 4) || !strncmp(s, "ERROR", 5) || !strncmp(s, "FATAL", 5) || !strncmp(s, "UNDO", 4) ||
        strstr(s, "FAILED"))
        return C_RED;
    if (!strncmp(s, "WARNING", 7) || !strncmp(s, "Nothing", 7) || !strncmp(s, "Old set kept", 12) ||
        !strncmp(s, "No controller", 13) || !strncmp(s, "SELECT held", 11) || strstr(s, "NOT RESIDENT"))
        return C_YELLOW;
    if (!strncmp(s, "OK ", 3) || !strncmp(s, "NEW ", 4) || !strncmp(s, "Manifest OK", 11) ||
        !strncmp(s, "Manifest signature OK", 21) || !strncmp(s, "RECOVER ", 8) || !strncmp(s, "Recovered", 9))
        return C_GREEN;
    if (!strncmp(s, "COPY", 4))
        return C_CYAN;
    if (!strncmp(s, "SKIP", 4) || indented)
        return C_DIM;
    return C_TEXT;
}

/* Button names (X, O, TRIANGLE) in their pad colors, the rest in fg. */
static void scr_buttons(const char *s, u32 fg)
{
    char word[16];
    while (*s) {
        size_t n = strcspn(s, " .\n");
        if (n == 0) {
            scr_setfontcolor(fg);
            scr_printf("%c", *s++);
            continue;
        }
        if (n < sizeof(word)) {
            memcpy(word, s, n);
            word[n] = '\0';
        } else {
            word[0] = '\0';
        }
        if (!strcmp(word, "X"))
            scr_setfontcolor(C_BTN_X);
        else if (!strcmp(word, "O"))
            scr_setfontcolor(C_BTN_O);
        else if (!strcmp(word, "TRIANGLE"))
            scr_setfontcolor(C_BTN_TR);
        else
            scr_setfontcolor(fg);
        scr_printf("%.*s", (int)n, s);
        s += n;
    }
    scr_setfontcolor(C_TEXT);
}

/* Draws one logged line: a colored band for RESULT lines, pad colors on
 * the prompts, otherwise colored by what the line says. */
static void scr_put(const char *s)
{
    const char *t = s;
    while (*t == '\n') {
        scr_printf("\n");
        t++;
    }
    if (!strncmp(t, "RESULT: ", 8)) {
        char text[SCR_COLS];
        size_t n = strcspn(t + 8, "\n");
        if (n > sizeof(text) - 1)
            n = sizeof(text) - 1;
        memcpy(text, t + 8, n);
        text[n] = '\0';
        if (scr_getX())
            scr_printf("\n");
        if (!strncmp(text, "ALL GOOD", 8))
            scr_band(C_BLACK, C_GREEN, text, "", 1);
        else
            scr_band(0xffffff, 0x2020c0, text, "", 1);
        return;
    }
    if (!strncmp(t, "X = ", 4) || !strncmp(t, "Press X", 7)) {
        scr_buttons(t, C_TEXT);
        return;
    }
    scr_setfontcolor(line_color(t));
    scr_printf("%s", t);
    scr_setfontcolor(C_TEXT);
}

static void scr_line(const char *s)
{
    if (scr_getY() >= SCR_ROWS) {
        int i, first = g_nlines > KEEP_LINES ? g_nlines - KEEP_LINES : 0;
        scr_setbgcolor(C_BLACK);
        scr_clear();
        scr_setXY(0, 0);
        draw_header("scrolled, full log on udptty");
        for (i = first; i < g_nlines; i++)
            scr_put(g_lines[i % KEEP_LINES]);
        draw_progress();
    }
    scr_put(s);
    {
        char *d = g_lines[g_nlines % KEEP_LINES];
        size_t n = strlen(s);
        if (n > sizeof(g_lines[0]) - 1)
            n = sizeof(g_lines[0]) - 1;
        memcpy(d, s, n);
        d[n] = '\0';
        if (strlen(s) >= sizeof(g_lines[0]) - 1) {
            d[sizeof(g_lines[0]) - 2] = '\n';
            d[sizeof(g_lines[0]) - 1] = '\0';
        }
    }
    g_nlines++;
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    scr_line(line);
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
    while (!SifIopSync()) {
    }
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
    int fd = fileXioOpen(path, O_RDONLY);
    if (fd < 0)
        return 0;
    fileXioClose(fd);
    return 1;
}

/* Runs the first next= that exists; returns only if none could be run. */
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
        /* elf-loader passes the path as the program's argv[0] itself */
        LoadELFFromFile(g_next[i], g_next_argc, &g_next_argv[1]);
        logf_("next: %s did not start\n", g_next[i]);
    }
    logf_("ERROR: nothing to start (next= missing or not found)\n");
}

static char g_dev[8] = "mass0:"; /* the drive synced to */

/* Sets the PS2 clock from the udpfs server's, when they differ by more than
 * a few seconds. The server reports its UTC time on the reserved path
 * /.udpfs-now. An older server doesn't, and the clock is left alone */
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

static void finish(void)
{
    fileXioSync(g_dev, 0);
    if (g_boot) {
        /* time to read the result, longer when something went wrong */
        delay_ms(g_exit_code == 0 ? 1500 : 4000);
        boot_next();
    }
    logf_("\nPress X to exit.\n");
    if (!g_pad_ok)
        logf_("(no pad: waiting for one in port 1)\n");
    pad_wait(PAD_CROSS);
    logf_("Exit(%d)\n", g_exit_code);
    delay_ms(200);
    Exit(g_exit_code);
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
 * udpfs_servers (or else udpfs_server) and udpfs_key from
 * <dst_root>/nhddl.yaml, for whichever of the two argv did not set. A missing file or setting is normal: the server is
 * then found by broadcast. The key is never logged.
 */
/* 0 = read (or no nhddl.yaml); -1 = the file or its key cannot be used:
 * the caller must not sync then, since a key may have been meant. */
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
    char ipargs[40];
    char server[160] = "", key[33] = "";
    char fsargs[7 + sizeof(server) + 4 + sizeof(key)];
    uint8_t keybin[SYNC_KEY_LEN];
    int key_ok = 0, skip = 0;
    int fsargs_len = 0, have_drive;
    int ipargs_len = sizeof(dhcp_args), use_dhcp = 1;
    int dry = 0, ask = 1, i, r;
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
            break;
        } else if (strcmp(argv[i], "-boot") == 0) {
            g_boot = 1;
            ask = 0;
        } else if (strncmp(argv[i], "next=", 5) == 0 && argv[i][5] && strlen(argv[i]) < 96 && g_nnext < MAX_NEXT) {
            g_next[g_nnext++] = argv[i] + 5;
        } else if (strcmp(argv[i], "-n") == 0) {
            dry = 1;
            ask = 0;
        } else if (strcmp(argv[i], "-y") == 0) {
            ask = 0;
        } else if (strncmp(argv[i], "ip=", 3) == 0 && strlen(argv[i]) < sizeof(ipargs)) {
            strcpy(ipargs, argv[i]);
            ipargs_len = strlen(ipargs) + 1;
            use_dhcp = 0;
        } else if (strncmp(argv[i], "server=", 7) == 0 && strlen(argv[i] + 7) < sizeof(server)) {
            strcpy(server, argv[i] + 7);
        } else if (strncmp(argv[i], "key=", 4) == 0 && strlen(argv[i] + 4) < sizeof(key)) {
            strcpy(key, argv[i] + 4);
        }
    }
    if (use_dhcp)
        memcpy(ipargs, dhcp_args, sizeof(dhcp_args));

    init_scr();
    scr_setCursor(0);
    draw_logo();
    logf_("ps2sync %s - verified copy NEUTRINO-V2 -> HDD neutrino/\n", PS2SYNC_REV);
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
    /* The drive first: its nhddl.yaml may name the server to sync from */
    have_drive = find_drive(dst_root, bak_root, sizeof(dst_root));
    vfs_ps2_init(&fs);
    if (skip) {
        /* after the drive: next= is usually on it */
        logf_("SELECT held: sync skipped\n");
        finish();
    }
    if (have_drive < 0) {
        g_exit_code = 2;
        finish(); /* no drive: nothing to sync to, skip the network */
    }
    memset(&cfg, 0, sizeof(cfg));
    cfg.fs = &fs;
    cfg.log = logf_;
    cfg.src_root = SRC_ROOT;
    cfg.dst_root = dst_root;
    cfg.bak_root = bak_root;
    if (!dry && sync_recover(&cfg) > 0)
        logf_("Recovered the files of a cut-off sync\n");
    if (read_server_cfg(&fs, dst_root, server, sizeof(server), key, sizeof(key)) < 0) {
        logf_("Nothing will be synced (a key may be meant; fix nhddl.yaml)\n");
        g_exit_code = 4;
        finish();
    }
    if (key[0]) {
        key_ok = sync_parse_key(key, keybin) == 0;
        if (!key_ok) {
            logf_("ERROR: udpfs key is not 32 hex digits, nothing will be synced\n");
            g_exit_code = 4;
            finish();
        }
    } else if (g_boot) {
        /* unattended, then runs what it fetched: only from a signed set */
        logf_("Boot mode needs a udpfs key (signed manifest): sync skipped\n");
        g_exit_code = 4;
        finish();
    }
    if (server[0])
        fsargs_len += snprintf(&fsargs[fsargs_len], sizeof(fsargs) - fsargs_len, "server=%s", server) + 1;
    if (key[0])
        fsargs_len += snprintf(&fsargs[fsargs_len], sizeof(fsargs) - fsargs_len, "key=%s", key) + 1;
    if (server[0])
        logf_("udpfs server %s%s\n", server, key[0] ? " (with key)" : "");
    LOAD(smap, NULL, 0);
    if (use_dhcp)
        logf_("Getting a PS2 address with DHCP (up to 15 s)...\n");
    if (LOAD(ministack, ipargs, ipargs_len) == 0)
        tty_ready();
    logf_("Connecting to udpfs v2 server...\n");
    LOAD(udpfs_ioman, fsargs_len ? fsargs : NULL, fsargs_len);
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

    if (r < 0 || sync_load_manifest(&cfg, &m) < 0) {
        logf_("Nothing changed. Is ps2-udpfs-v2 up and NEUTRINO-V2/MANIFEST.* there?\n");
        logf_("(-19 = no udpfs device: server not found at module start)\n");
        g_exit_code = 3;
        finish();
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
        logf_("\nX = SYNC now   O = dry run (no writes)   TRIANGLE = exit\n");
        b = pad_wait(PAD_CROSS | PAD_CIRCLE | PAD_TRIANGLE);
        if (b & PAD_TRIANGLE) {
            logf_("Exit without changes\n");
            Exit(0);
        }
        dry = (b & PAD_CIRCLE) ? 1 : 0;
    }
    cfg.dry_run = dry;
    if (!dry)
        sync_clock();

    scr_clear();
    scr_setXY(0, 0);
    g_mode = dry ? "DRY RUN" : "SYNC";
    draw_logo();
    cfg.progress = on_progress;
    logf_("ps2sync %s %s: %s -> %s\n", PS2SYNC_REV, dry ? "DRY RUN" : "SYNC", SRC_ROOT, dst_root);
    r = sync_run(&cfg, &m, &res);
    logf_("\n%d ok / %d skip / %d fail", res.ok, res.skip, res.fail);
    if (dry)
        logf_(" / %d would copy (dry run, nothing written)", res.would);
    logf_("\n");
    if (res.run_id)
        logf_("Backups of replaced files: %s/%04d\n", bak_root, res.run_id);
    if (r == 0) {
        /* Cover art: the index came in with the verified set, and the PNGs go to
         * <drive>/ART where NHDDL looks first. A failure here is only a warning. */
        static char idx_path[64], art_dir[16];
        sync_result_t cres;
        snprintf(idx_path, sizeof(idx_path), "%s/covers.idx", dst_root);
        snprintf(art_dir, sizeof(art_dir), "%s/ART", g_dev);
        if (sync_covers(&cfg, idx_path, "udpfs:/ART", art_dir, &cres) < 0)
            logf_("WARNING: %d cover(s) failed, they are retried next run\n", cres.fail);
    }
    logf_("%s\n", r == 0 ? "RESULT: ALL GOOD" : "RESULT: FAILURES - see FAIL lines");
    g_exit_code = r == 0 ? 0 : 1;
    finish();
    return 0;
}
