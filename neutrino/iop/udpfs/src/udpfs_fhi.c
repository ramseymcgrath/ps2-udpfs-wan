/*
 * UDPFS FHI - File Handle Interface over UDPFS/UDPRDMA
 *
 * Minimal FHI implementation for game boot scenarios.
 * Uses pre-opened server-side file handles stored in fhi_fileid struct
 * (populated by EE loader during LE phase via smap_udpfs_ioman.irx).
 *
 * Reads go through the fhi read path (v2/rapath.c): a read-ahead ring
 * allocated at module start plus a prefetch thread (priority 7, between the
 * network thread at 6 and cdvdman at 8). This file is only the IOP glue
 * (semaphores, thread, udprdma calls). The host harness in tests/integration
 * runs the same rapath.c over its own glue.
 *
 * Module args (bsd-udpfs*.toml, udpfs_fhi args):
 *   ra=<KiB>   read-ahead ring (default FHI_RA_DEFAULT_KIB). 0 or less than
 *              two 64 KiB slots = off. Halved until it allocates.
 *   rawin=<slots>  read-ahead start window (0 or absent = from RTT).
 *   ddepth=<n>     direct reads in flight (0 or absent = from RTT).
 *   mtu=<B>    max payload hint for the connect probe, 512 to 1408 (0 = probe).
 *   rlim=<s>   demand reads give up after this many seconds (default 600,
 *              0 = never). Writes never give up.
 */

#include <errno.h>
#include <intrman.h>
#include <stdint.h>
#include <sysmem.h>
#include <thbase.h>
#include <thsemap.h>
#include <thevent.h>
#include <stdio.h>
#include <loadcore.h>

#include "main.h"
#include "udpfs_core.h"
#include "udprdma.h"
#include "fhi_fileid_config.h"
#include "v2/conn.h"
#include "v2/rapath.h"

#define FHI_RA_DEFAULT_KIB 768 /* for reads over a WAN, see ra= in bsd-udpfs.toml */
#define FHI_RA_SLOT        (64u * 1024u)
#define FHI_RA_MIN         (2u * FHI_RA_SLOT)
#define FHI_PF_PRIO        7
#define FHI_PF_STACK       0x800
/* Transport slots: prefetch keeps at most CONN_SLOTS minus the direct read
 * pipeline (2), the mutating request (1) and zombie slack (2) = 11. */
#define FHI_PF_MAX         RP_PF_MAX(CONN_SLOTS)
#define FHI_FILL_BIT       1u
#define FHI_STACK_PAINT    0xA5u

/* Module settings - populated by EE loader via MODULE_SETTINGS_MAGIC scan */
struct fhi_fileid fhi = {MODULE_SETTINGS_MAGIC};

static int g_sema = -1; /* rapath lock */
static int g_kick = -1; /* prefetch thread wake-up */
static int g_fill_ef = -1; /* fill completed (FHI_FILL_BIT) */
static rp_t g_rp;
static uint32_t g_gen;
static uint32_t g_mem_kb; /* IOP free KiB at module start (NSTAT mem) */
static uint32_t g_ra_kib = FHI_RA_DEFAULT_KIB, g_rlim_s = 600, g_mtu = 0;
static uint32_t g_rawin, g_ddepth;

/* ---- rapath ops over udprdma ---- */

static int o_post(void *ctx, void *buf, uint32_t cap, void *rhdr, uint32_t rhcap, uint32_t *id,
                  uint32_t wait_ms)
{
    udprdma_socket_t *s = ctx;
    int r;
    if (wait_ms == 0)
        r = udprdma_post_recv(s, id, buf, cap, rhdr, rhcap);
    else /* udprdma: 0 = forever */
        r = udprdma_post_recv_wait(s, id, buf, cap, rhdr, rhcap, wait_ms == RP_WAIT_FOREVER ? 0 : wait_ms);
    if (r == UDPRDMA_OK)
        return 0;
    return r == UDPRDMA_ERR_NOBUF ? RP_ENOBUF : -1;
}

static int o_send(void *ctx, uint32_t id, const void *hdr, uint32_t hlen)
{
    return udprdma_send_msg((udprdma_socket_t *)ctx, id, hdr, hlen, NULL, 0, 0) == UDPRDMA_OK ? 0 : -1;
}

static int o_wait(void *ctx, uint32_t id, uint32_t timeout_ms, uint32_t *rhl)
{
    int r = udprdma_wait_recv((udprdma_socket_t *)ctx, id, timeout_ms, rhl);
    if (r == UDPRDMA_ERR_TIMEOUT)
        return RP_ETIMEDOUT;
    if (r == UDPRDMA_ERR_INVAL)
        return RP_EGONE; /* id unknown: nothing writes its buffer */
    return r;
}

static int o_cancel(void *ctx, uint32_t id)
{
    return udprdma_cancel_recv((udprdma_socket_t *)ctx, id);
}

static int o_bwrite(void *ctx, int32_t handle, uint32_t sector, const void *buf, uint32_t count)
{
    (void)ctx;
    return udpfs_core_bwrite(handle, (uint64_t)sector, buf, count, 512);
}

static void o_fill_signal(void *ctx)
{
    (void)ctx;
    SetEventFlag(g_fill_ef, FHI_FILL_BIT);
}

/* Clear, then check the generation, then sleep on the bit. With one
 * waiter a completion after the check leaves the bit set, so it is not
 * lost. With several it can be: A clears and checks, a fill completes, B
 * clears the bit before A sleeps, and A sleeps on a clear bit. rapath limits
 * every fill_wait to RP_FILL_SLICE_MS (50 ms), so A re-checks within one
 * slice instead of a 10 s read slice. */
static int o_fill_wait(void *ctx, const volatile uint32_t *gen, uint32_t seen, uint32_t timeout_ms)
{
    (void)ctx;
    ClearEventFlag(g_fill_ef, ~FHI_FILL_BIT);
    if (*gen != seen)
        return 0;
    udprdma_wait_bit(g_fill_ef, FHI_FILL_BIT, timeout_ms);
    return *gen != seen ? 0 : RP_ETIMEDOUT;
}

static void delete_sync(void)
{
    if (g_sema >= 0)
        DeleteSema(g_sema);
    if (g_kick >= 0)
        DeleteSema(g_kick);
    if (g_fill_ef >= 0)
        DeleteEventFlag(g_fill_ef);
    g_sema = g_kick = g_fill_ef = -1;
}

static uint32_t o_file_sect(void *ctx, uint32_t fid)
{
    int i;
    (void)ctx;
    for (i = 0; i < FHI_MAX_FILES; i++)
        if (fhi.file[i].id == (int)fid)
            return (uint32_t)((fhi.file[i].size + 2047u) / 2048u);
    return 0;
}

static void o_lock(void *ctx)
{
    (void)ctx;
    WaitSema(g_sema);
}

static void o_unlock(void *ctx)
{
    (void)ctx;
    SignalSema(g_sema);
}

static void o_kick(void *ctx)
{
    (void)ctx;
    SignalSema(g_kick); /* max 1: an extra kick is dropped */
}

static void o_idle(void *ctx)
{
    (void)ctx;
    WaitSema(g_kick);
}

static uint32_t o_srtt(void *ctx)
{
    uint32_t ms, retx;
    (void)ctx;
    udpfs_core_get_rtt(&ms, &retx);
    return ms * 1000u;
}

static uint32_t o_now(void *ctx)
{
    iop_sys_clock_t clk;
    u32 sec, usec;
    (void)ctx;
    GetSystemTime(&clk);
    SysClock2USec(&clk, &sec, &usec);
    return sec * 1000u + usec / 1000u;
}

/* Prefetch thread stack high-water: paint the unused part at start and log
 * whenever the deepest use grows (checked every 4096 steps). */
static uint8_t *g_pf_stack;
static uint32_t g_pf_stack_size, g_pf_hw;

static void __attribute__((noinline)) stack_paint(void)
{
    iop_thread_info_t info;
    uint8_t *p, *lim = (uint8_t *)__builtin_frame_address(0) - 256;
    if (ReferThreadStatus(GetThreadId(), &info) < 0 || info.stack == NULL)
        return;
    g_pf_stack = info.stack;
    g_pf_stack_size = (uint32_t)info.stackSize;
    for (p = g_pf_stack; p < lim; p++)
        *p = FHI_STACK_PAINT;
}

static void stack_check(void)
{
    uint8_t *p = g_pf_stack;
    uint32_t used;
    if (p == NULL)
        return;
    while (p < g_pf_stack + g_pf_stack_size && *p == FHI_STACK_PAINT)
        p++;
    used = (uint32_t)(g_pf_stack + g_pf_stack_size - p);
    if (used > g_pf_hw) {
        g_pf_hw = used;
        printf("udpfs_fhi: prefetch stack high-water %u of %u B\n", (unsigned)used, (unsigned)g_pf_stack_size);
    }
}

static void prefetch_thread(void *arg)
{
    uint32_t n = 0;
    (void)arg;
    stack_paint();
    for (;;) {
        rp_worker_step(&g_rp, 1000);
        if ((++n & 4095u) == 1u)
            stack_check();
    }
}

/* Session changed (handles invalid, reads fail): drop the cache. */
static void check_gen(void)
{
    uint32_t gen = udprdma_session_gen(udpfs_core_socket());
    int i;
    if (gen == g_gen)
        return;
    g_gen = gen;
    for (i = 0; i < FHI_MAX_FILES; i++)
        if (fhi.file[i].id >= 0)
            rp_invalidate_file(&g_rp, fhi.file[i].id);
}

/*
 * FHI interface: get file size in 512-byte sectors
 */
uint32_t fhi_size(int file_handle)
{
    if (file_handle < 0 || file_handle >= FHI_MAX_FILES)
        return 0;

    return fhi.file[file_handle].size / 512;
}

/*
 * FHI interface: read sectors from file
 */
int fhi_read(int file_handle, void *buffer, unsigned int sector_start, unsigned int sector_count)
{
    int32_t server_handle;
    int ret;

    M_DEBUG("%s(file_handle=%d, sector_start=%u, sector_count=%u)\n",
        __FUNCTION__, file_handle, sector_start, sector_count);

    if (file_handle < 0 || file_handle >= FHI_MAX_FILES || g_sema < 0)
        return 0;
    server_handle = fhi.file[file_handle].id;
    check_gen();
    if (server_handle < 0 || !udpfs_core_handle_ok(server_handle))
        return 0;

    ret = rp_read(&g_rp, server_handle, sector_start, buffer, sector_count);
    if (ret < 0) {
        M_DEBUG("udpfs_fhi: read failed (%d)\n", ret);
        return 0;
    }
    return ret;
}

/*
 * FHI interface: write sectors to file (R13 via udprdma_call). The written
 * range is invalidated in the ring at issue and at reply.
 */
int fhi_write(int file_handle, const void *buffer, unsigned int sector_start, unsigned int sector_count)
{
    int32_t server_handle;

    if (file_handle < 0 || file_handle >= FHI_MAX_FILES || g_sema < 0)
        return 0;
    server_handle = fhi.file[file_handle].id;
    check_gen();
    if (server_handle < 0 || !udpfs_core_handle_ok(server_handle))
        return 0;

    if (rp_write(&g_rp, server_handle, sector_start, buffer, sector_count) < 0) {
        M_DEBUG("udpfs_fhi: write failed\n");
        return 0;
    }
    return sector_count;
}

static uint32_t parse_u32(const char *s)
{
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10u + (uint32_t)(*s++ - '0');
    return v;
}

static int arg_is(const char *a, const char *key, const char **val)
{
    while (*key && *a == *key) {
        a++;
        key++;
    }
    if (*key)
        return 0;
    *val = a;
    return 1;
}

/* NSTAT keys of the read path (network thread, each 5 s tick). Counters are
 * read without the rapath lock: aligned 32-bit loads, monotonic, so a
 * momentarily stale value is harmless and the net thread never blocks on a
 * demand reader. */
static void stats_hook(void *ctx, nstat_t *out)
{
    uint32_t i, used = 0;
    (void)ctx;
    out->rd = g_rp.st.reads;
    out->rd_kb = g_rp.st.rd_kb;
    out->hit = g_rp.st.hits;
    out->miss = g_rp.st.misses;
    out->whit = g_rp.st.pending_hits;
    out->rthru = g_rp.st.rthru;
    out->phit = g_rp.st.partial;
    out->stall = g_rp.st.stalls;
    out->pf = g_rp.st.pf_issued;
    out->sum = g_rp.st.pf_sum;
    out->sumbad = g_rp.st.pf_badsum;
    out->raoff = g_rp.pf_off;
    out->rawin = g_rp.ra.win_start;
    out->ddepth = g_rp.ddepth;
    {
        static uint32_t prev_bad;
        static uint8_t prev_off;
        if (g_rp.st.pf_badsum != prev_bad || g_rp.pf_off != prev_off) {
            prev_bad = g_rp.st.pf_badsum;
            prev_off = g_rp.pf_off;
            printf("udpfs_fhi: RA checksum: %u bad of %u checked fills%s\n", (unsigned)g_rp.st.pf_badsum,
                   (unsigned)g_rp.st.pf_sum, g_rp.pf_off ? " - read-ahead OFF for this session" : "");
        }
    }
    out->stallmax_ms = g_rp.st.max_wait_ms;
    out->stallfill = g_rp.st.stall_max_ms;
    /* A racing reader may lose one sample as the per-line maxima reset. */
    g_rp.st.max_wait_ms = 0;
    g_rp.st.stall_max_ms = 0;
    for (i = 0; i < g_rp.ra.nslots; i++)
        if (g_rp.ra.slot[i].state != RA_SLOT_FREE)
            used++;
    out->ring_kb = used * (g_rp.ra.slot_bytes / 1024u);
    out->ringsz_kb = g_rp.ra.nslots * (g_rp.ra.slot_bytes / 1024u);
    out->mem_kb = g_mem_kb;
}

/*
 * Ring at module start, before the game loads its IOP modules: the
 * requested size, halved on failure down to two slots.
 */
static void *ring_alloc(uint32_t *bytes)
{
    uint32_t want = g_ra_kib * 1024u;
    unsigned total, largest;
    int state;
    void *p = NULL;

    want -= want % FHI_RA_SLOT;
    CpuSuspendIntr(&state);
    total = QueryTotalFreeMemSize();
    largest = QueryMaxFreeMemSize();
    CpuResumeIntr(state);
    g_mem_kb = total / 1024u;
    printf("udpfs_fhi: IOP free %u B (largest %u B), ra=%u KiB requested\n",
        total, largest, (unsigned)g_ra_kib);
    while (want >= FHI_RA_MIN) {
        CpuSuspendIntr(&state);
        p = AllocSysMemory(ALLOC_FIRST, want, NULL);
        CpuResumeIntr(state);
        if (p != NULL)
            break;
        want = (want >> 1) - ((want >> 1) % FHI_RA_SLOT);
    }
    *bytes = p ? want : 0;
    CpuSuspendIntr(&state);
    total = QueryTotalFreeMemSize();
    largest = QueryMaxFreeMemSize();
    CpuResumeIntr(state);
    printf("udpfs_fhi: read-ahead ring %u KiB (%u slots), IOP free now %u B (largest %u B)\n",
        (unsigned)(*bytes / 1024u), (unsigned)(*bytes / FHI_RA_SLOT), total, largest);
    return p;
}

/*
 * Initialize UDPFS FHI driver (fhi_init export)
 */
int fhi_init(int argc, char *argv[])
{
    static const rp_ops_t ops_tmpl = {.post = o_post,
                                      .send = o_send,
                                      .wait = o_wait,
                                      .cancel = o_cancel,
                                      .bwrite = o_bwrite,
                                      .fill_signal = o_fill_signal,
                                      .fill_wait = o_fill_wait,
                                      .file_sect = o_file_sect,
                                      .lock = o_lock,
                                      .unlock = o_unlock,
                                      .kick = o_kick,
                                      .idle = o_idle,
                                      .srtt_us = o_srtt,
                                      .now_ms = o_now};
    rp_ops_t ops = ops_tmpl;
    iop_sema_t sema_info;
    iop_event_t ef_info;
    iop_thread_t th;
    uint32_t ring_bytes = 0;
    void *ring = NULL;
    int i, ret, tid;

    M_DEBUG("UDPFS FHI over UDPRDMA\n");

    for (i = 1; i < argc; i++) {
        const char *v;
        if (arg_is(argv[i], "ra=", &v))
            g_ra_kib = parse_u32(v);
        else if (arg_is(argv[i], "rawin=", &v))
            g_rawin = parse_u32(v);
        else if (arg_is(argv[i], "ddepth=", &v))
            g_ddepth = parse_u32(v);
        else if (arg_is(argv[i], "mtu=", &v))
            g_mtu = parse_u32(v);
        else if (arg_is(argv[i], "rlim=", &v))
            g_rlim_s = parse_u32(v);
    }
    if (g_mtu > 0xFFFF)
        g_mtu = 0;
    udpfs_core_set_payload_hint((uint16_t)g_mtu);

    sema_info.attr = 0;
    sema_info.option = 0;
    sema_info.initial = 1;
    sema_info.max = 1;
    g_sema = CreateSema(&sema_info);
    sema_info.initial = 0;
    g_kick = CreateSema(&sema_info);
    ef_info.attr = EA_MULTI; /* several demand readers may wait */
    ef_info.option = 0;
    ef_info.bits = 0;
    g_fill_ef = CreateEventFlag(&ef_info);
    if (g_sema < 0 || g_kick < 0 || g_fill_ef < 0) {
        /* Failed but inert (g_sema < 0: fhi_read/fhi_write return 0).
         * Stays resident: the export table is registered (main.c). */
        printf("udpfs_fhi: failed to create semaphores\n");
        delete_sync(); /* whichever were created */
        return MODULE_RESIDENT_END;
    }

    ret = udpfs_core_init(); /* waits for the server without limit */
    if (ret < 0) {
        /* Only on a local failure (socket, thread). The network thread,
         * its alarm and the udp_bind _ist hook may be live and point into
         * this module, so it must stay resident (udprdma_destroy). With
         * g_sema < 0 the exports are inert. */
        printf("udpfs_fhi: init failed (%d); inert\n", ret);
        delete_sync();
        return MODULE_RESIDENT_END;
    }
    g_gen = udprdma_session_gen(udpfs_core_socket());

    if (g_ra_kib)
        ring = ring_alloc(&ring_bytes);
    if (g_mem_kb == 0) { /* ra=0: ring_alloc did not run */
        int state;
        CpuSuspendIntr(&state);
        g_mem_kb = (uint32_t)QueryTotalFreeMemSize() / 1024u;
        CpuResumeIntr(state);
    }
    ops.ctx = udpfs_core_socket();
    rp_init(&g_rp, &ops, ring, ring_bytes, FHI_RA_SLOT, FHI_PF_MAX, g_rlim_s);
    rp_set_overrides(&g_rp, g_rawin, g_ddepth);

    if (g_rp.ra.nslots) {
        th.attr = TH_C;
        th.thread = prefetch_thread;
        th.priority = FHI_PF_PRIO;
        th.stacksize = FHI_PF_STACK;
        th.option = 0;
        tid = CreateThread(&th);
        if (tid < 0 || StartThread(tid, NULL) < 0) {
            /* Nothing would collect the prefetches, and a read of a range in
             * flight would wait until rlim. Read without them. */
            g_rp.pf_off = 1;
            printf("udpfs_fhi: prefetch thread failed (%d), read-ahead off\n", tid);
        }
    }
    udprdma_set_stats_hook(stats_hook, NULL);
    printf("udpfs_fhi: ready, ra %u KiB pf_max %u rlim %u s mtu %u rawin %u ddepth %u\n",
        (unsigned)(ring_bytes / 1024u), (unsigned)g_rp.pf_max, (unsigned)g_rlim_s, (unsigned)g_mtu,
        (unsigned)g_rp.ra.win_start, (unsigned)g_rp.ddepth);
    return MODULE_RESIDENT_END;
}
