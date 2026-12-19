/* rapath: the fhi read path over a fake, single-threaded transport. */
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "rapath.h"

#define FSECT512 (4096u * 4u) /* 8 MiB file in 512-byte sectors */
#define HANDLE 7
#define MAXREQ 64

static uint8_t disk[FSECT512 * 512u];
static uint32_t fake_now, fake_srtt_us;
static int blackhole;          /* wait never completes; time runs */
static uint32_t armed_lo[RA_MAX_SLOTS], armed_len[RA_MAX_SLOTS];
static int narmed;
static uint32_t bad_copies, copies_into_ring;
static uint32_t bwrite_calls, bwrite_count;
static uint8_t *ring_base;
static uint32_t ring_len;

static struct
{
    int used, sent;
    uint32_t id;
    uint8_t *buf, *rhdr;
    uint32_t cap, rhcap;
    uint8_t hdr[16];
} R[MAXREQ];
static uint32_t next_id = 1, posted_max, nposted;
static uint32_t slot_limit = MAXREQ; /* transport request slots */
static uint32_t demand_wait_calls, fill_wait_calls, demand_sector, demand_count;
static int in_worker;                /* the prefetch thread is running */
static uint32_t demand_waits_on_prefetch; /* only the worker collects these */
static int invalidate_read_through;
static uint32_t file_sect_known;      /* ops.file_sect answer (0 = unknown) */
static int sum_mode;       /* 1: the server answers RP_BREAD_WANT_SUM with a checksum */
static int corrupt_every;  /* > 0: every n-th fill lands in the ring with a wrong byte */
static uint32_t fills_seen, sum_requests;
static rp_t rp;
static void worker_once(void);

static void disk_fill(uint32_t seed)
{
    uint32_t i, x = seed;
    for (i = 0; i < sizeof(disk); i++) {
        x = x * 1103515245u + 12345u;
        disk[i] = (uint8_t)(x >> 16);
    }
}

static int find(uint32_t id)
{
    int i;
    for (i = 0; i < MAXREQ; i++)
        if (R[i].used && R[i].id == id)
            return i;
    return -1;
}

static int f_post(void *ctx, void *buf, uint32_t cap, void *rhdr, uint32_t rhcap, uint32_t *id, uint32_t wait_ms)
{
    int i;
    (void)ctx;
    while (nposted >= slot_limit) {
        uint32_t before = nposted;
        if (wait_ms == 0)
            return RP_ENOBUF;
        if (blackhole || !rp.nfill) { /* nothing will free a slot */
            fake_now += wait_ms == RP_WAIT_FOREVER ? 1000 : wait_ms;
            return RP_ENOBUF;
        }
        worker_once(); /* "time passes": the worker completes a fill */
        CHECK(nposted < before);
    }
    for (i = 0; i < MAXREQ; i++)
        if (!R[i].used)
            break;
    if (i == MAXREQ)
        return -6;
    R[i].used = 1;
    R[i].sent = 0;
    R[i].id = next_id++;
    R[i].buf = buf;
    R[i].cap = cap;
    R[i].rhdr = rhdr;
    R[i].rhcap = rhcap;
    *id = R[i].id;
    if (++nposted > posted_max)
        posted_max = nposted;
    return 0;
}

static int f_send(void *ctx, uint32_t id, const void *hdr, uint32_t hlen)
{
    int i = find(id);
    (void)ctx;
    CHECK(i >= 0 && hlen == 16);
    if (i < 0)
        return -4;
    memcpy(R[i].hdr, hdr, 16);
    R[i].sent = 1;
    return 0;
}

static void release(int i)
{
    R[i].used = 0;
    nposted--;
}

/* "DMA" into a posted buffer: ring memory must be armed. */
static void copy_in(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    if (dst >= ring_base && dst < ring_base + ring_len) {
        uint32_t off = (uint32_t)(dst - ring_base);
        int j, ok = 0;
        copies_into_ring++;
        for (j = 0; j < narmed; j++)
            if (off >= armed_lo[j] && off + n <= armed_lo[j] + armed_len[j])
                ok = 1;
        if (!ok)
            bad_copies++;
    }
    memcpy(dst, src, n);
}

static int f_wait(void *ctx, uint32_t id, uint32_t timeout_ms, uint32_t *rhl)
{
    int i = find(id);
    uint32_t sec, cnt, n = 0;
    int32_t h;
    (void)ctx;
    if (!in_worker)
        demand_wait_calls++;
    if (i < 0)
        return RP_EGONE;
    if (!in_worker && R[i].buf >= ring_base && R[i].buf < ring_base + ring_len) {
        uint32_t slot = (uint32_t)(R[i].buf - ring_base) / rp.ra.slot_bytes;
        demand_waits_on_prefetch += rp.fill[slot].used;
    }
    if (blackhole) {
        fake_now += timeout_ms ? timeout_ms : 1000;
        return RP_ETIMEDOUT;
    }
    CHECK(R[i].sent);
    h = (int32_t)(R[i].hdr[4] | (R[i].hdr[5] << 8) | (R[i].hdr[6] << 16) | ((uint32_t)R[i].hdr[7] << 24));
    cnt = R[i].hdr[2] | (R[i].hdr[3] << 8);
    memcpy(&sec, R[i].hdr + 8, 4);
    if (!in_worker) {
        demand_sector = sec;
        demand_count = cnt;
    }
    CHECK_EQ(R[i].hdr[0], 0x28);
    CHECK_EQ(h, HANDLE);
    if (sec < FSECT512)
        n = (FSECT512 - sec < cnt ? FSECT512 - sec : cnt) * 512u;
    CHECK(n <= R[i].cap);
    if (n)
        copy_in(R[i].buf, disk + sec * 512u, n);
    memset(R[i].rhdr, 0, 8);
    R[i].rhdr[0] = 0x26;
    memcpy(R[i].rhdr + 4, &n, 4);
    if (R[i].hdr[1] & RP_BREAD_WANT_SUM) {
        sum_requests++;
        /* Only fills ask for a checksum. */
        CHECK(R[i].buf >= ring_base && R[i].buf < ring_base + ring_len);
        if (sum_mode && n) {
            uint32_t v = rp_sum24(disk + sec * 512u, n);
            R[i].rhdr[1] = (uint8_t)v;
            R[i].rhdr[2] = (uint8_t)(v >> 8);
            R[i].rhdr[3] = (uint8_t)(v >> 16);
        }
        if (n && corrupt_every && ++fills_seen % (uint32_t)corrupt_every == 0)
            R[i].buf[n / 2] ^= 0x40; /* what the console did: wrong bytes in the slot */
    }
    if (!in_worker && invalidate_read_through && (R[i].hdr[1] & RP_BREAD_WANT_SUM)) {
        invalidate_read_through = 0;
        disk[sec * 512u] ^= 0x40;
        rp_invalidate_file(&rp, HANDLE);
    }
    *rhl = 8;
    fake_now += 1;
    release(i);
    return (int)n;
}

static int f_cancel(void *ctx, uint32_t id)
{
    int i = find(id);
    (void)ctx;
    if (i >= 0)
        release(i);
    return 0;
}

static int f_bwrite(void *ctx, int32_t h, uint32_t sector, const void *buf, uint32_t count)
{
    (void)ctx;
    CHECK_EQ(h, HANDLE);
    bwrite_calls++;
    bwrite_count = count;
    memcpy(disk + sector * 512u, buf, count * 512u);
    return (int)count;
}

static void f_nop(void *ctx)
{
    (void)ctx;
}

static uint32_t f_srtt(void *ctx)
{
    (void)ctx;
    return fake_srtt_us;
}

static uint32_t f_now(void *ctx)
{
    (void)ctx;
    return fake_now;
}

static void f_mark(void *ctx, const void *buf, uint32_t len, int armed)
{
    uint32_t off = (uint32_t)((const uint8_t *)buf - ring_base);
    int j;
    (void)ctx;
    if (armed) {
        CHECK(narmed < RA_MAX_SLOTS);
        armed_lo[narmed] = off;
        armed_len[narmed++] = len;
        return;
    }
    for (j = 0; j < narmed; j++)
        if (armed_lo[j] == off) {
            armed_lo[j] = armed_lo[--narmed];
            armed_len[j] = armed_len[narmed];
            return;
        }
    CHECK(0); /* disarm without arm */
}

static uint32_t signals, kicks, fill_wait_max_ms, miss_wakes;
static void f_kick(void *ctx)
{
    (void)ctx;
    kicks++;
}

static void f_signal(void *ctx)
{
    (void)ctx;
    signals++;
}

/* Demand waits for a fill completion: the worker runs meanwhile. */
static int f_fill_wait(void *ctx, const volatile uint32_t *gen, uint32_t seen, uint32_t timeout_ms)
{
    (void)ctx;
    fill_wait_calls++;
    CHECK(timeout_ms > 0);
    if (timeout_ms > fill_wait_max_ms)
        fill_wait_max_ms = timeout_ms;
    if (*gen != seen)
        return 0;
    if (miss_wakes) {
        /* Model the multi-waiter lost wake: the completion happens but
         * this waiter sleeps through its whole slice. */
        miss_wakes--;
        worker_once();
        fake_now += timeout_ms;
        return *gen != seen ? 0 : RP_ETIMEDOUT;
    }
    if (blackhole || !rp.nfill) {
        fake_now += timeout_ms;
        return RP_ETIMEDOUT;
    }
    worker_once();
    if (*gen != seen)
        return 0;
    fake_now += timeout_ms; /* no completion in this slice: time passes */
    return RP_ETIMEDOUT;
}

static uint32_t f_file_sect(void *ctx, uint32_t fid)
{
    (void)ctx;
    CHECK_EQ(fid, HANDLE);
    return file_sect_known;
}

static const rp_ops_t OPS = {.post = f_post,
                             .send = f_send,
                             .wait = f_wait,
                             .cancel = f_cancel,
                             .bwrite = f_bwrite,
                             .fill_signal = f_signal,
                             .fill_wait = f_fill_wait,
                             .file_sect = f_file_sect,
                             .lock = f_nop,
                             .unlock = f_nop,
                             .kick = f_kick,
                             .idle = f_nop,
                             .srtt_us = f_srtt,
                             .now_ms = f_now,
                             .fill_mark = f_mark};

static uint8_t ring[512 * 1024];
static uint8_t buf[512 * 1024];

static void worker_once(void)
{
    in_worker++;
    rp_worker_step(&rp, 1000);
    in_worker--;
}

static void setup(uint32_t ring_bytes, uint32_t pf_max)
{
    memset(R, 0, sizeof(R));
    nposted = posted_max = 0;
    narmed = 0;
    bad_copies = copies_into_ring = 0;
    bwrite_calls = bwrite_count = 0;
    blackhole = 0;
    fake_now = 1000;
    fake_srtt_us = 0;
    slot_limit = MAXREQ;
    signals = kicks = fill_wait_max_ms = miss_wakes = 0;
    demand_waits_on_prefetch = demand_wait_calls = fill_wait_calls = 0;
    demand_sector = demand_count = 0;
    invalidate_read_through = 0;
    file_sect_known = 0;
    in_worker = 0;
    sum_mode = corrupt_every = 0;
    fills_seen = sum_requests = 0;
    disk_fill(1234);
    ring_base = ring;
    ring_len = ring_bytes;
    rp_init(&rp, &OPS, ring_bytes ? ring : NULL, ring_bytes, 64 * 1024, pf_max, 600);
}

static int read_check(uint32_t sec, uint32_t cnt)
{
    int r;
    memset(buf, 0xEE, cnt * 512u);
    r = rp_read(&rp, HANDLE, sec, buf, cnt);
    CHECK_EQ(r, cnt);
    return r == (int)cnt && memcmp(buf, disk + sec * 512u, cnt * 512u) == 0;
}

static void drain(void)
{
    int guard = 1000;
    while (rp_inflight(&rp) && guard--)
        worker_once();
    CHECK_EQ(rp_inflight(&rp), 0);
    CHECK_EQ(nposted, 0);
}

static void test_rtt_tuning(void)
{
    static uint8_t large_ring[768 * 1024];
    uint32_t s, count = sizeof(buf) / 512u;

    CHECK_EQ(rp_inflight_for_rtt(0, RP_DIRECT_CHUNK), 0);
    CHECK_EQ(rp_inflight_for_rtt(50000, 0), 0);
    CHECK_EQ(rp_inflight_for_rtt(1000, RP_DIRECT_CHUNK), 1);
    CHECK_EQ(rp_inflight_for_rtt(50000, RP_DIRECT_CHUNK), 8);
    CHECK_EQ(rp_inflight_for_rtt(50000, 50000), 10);
    CHECK_EQ(rp_inflight_for_rtt(UINT32_MAX, 1), 40000000);
    CHECK_EQ(rp_inflight_for_rtt(UINT32_MAX, UINT32_MAX), 1);

    setup(sizeof(ring), 11);
    fake_srtt_us = 1000;
    CHECK(read_check(1, count));
    CHECK_EQ(rp.ra.win_start, RA_WIN_START);
    CHECK_EQ(rp.ddepth, RP_DIRECT_DEPTH);
    CHECK_EQ(posted_max, RP_DIRECT_DEPTH);
    fake_srtt_us = 50000;
    CHECK(read_check(1, count));
    CHECK_EQ(rp.ra.win_start, 7);
    CHECK_EQ(rp.ddepth, RP_DIRECT_DEPTH + rp.pf_max / 2);
    CHECK_EQ(posted_max, rp.ddepth);
    rp_set_overrides(&rp, 1, 1);
    CHECK_EQ(rp.ra.win_start, 1);
    CHECK_EQ(rp.ddepth, 1);
    fake_srtt_us = 1000;
    CHECK(read_check(1, count));
    CHECK_EQ(rp.ra.win_start, 1);
    CHECK_EQ(rp.ddepth, 1);
    rp_set_overrides(&rp, 100, 100);
    CHECK_EQ(rp.ra.win_start, 7);
    CHECK_EQ(rp.ddepth, 5);
    rp_set_overrides(&rp, 0, 0);
    CHECK_EQ(rp.ra.win_start, RA_WIN_START);
    CHECK_EQ(rp.ddepth, RP_DIRECT_DEPTH);
    rp_set_overrides(&rp, 7, 0);
    CHECK(read_check(0, 32));
    CHECK(read_check(32, 32));
    CHECK_EQ(rp_inflight(&rp), rp.pf_max);
    drain();

    setup(sizeof(ring), 11);
    rp.ops.srtt_us = NULL;
    CHECK(read_check(1, count));
    CHECK_EQ(rp.ra.win_start, RA_WIN_START);
    CHECK_EQ(posted_max, RP_DIRECT_DEPTH);
    drain();

    setup(0, 11);
    ring_base = large_ring;
    ring_len = sizeof(large_ring);
    rp_init(&rp, &OPS, ring_base, ring_len, RP_DIRECT_CHUNK, 11, 600);
    fake_srtt_us = 50000;
    CHECK(read_check(1, count));
    CHECK_EQ(rp.ra.win_start, 8);
    CHECK_EQ(rp.ddepth, 6);
    CHECK_EQ(posted_max, 6);
    CHECK(read_check(0, 32));
    CHECK(read_check(32, 32));
    /* No direct read runs, so prefetch keeps all of its slots. */
    CHECK_EQ(rp.dres, 0);
    CHECK_EQ(rp_inflight(&rp), 8);
    /* A direct read only takes the slots prefetch isn't using. */
    CHECK(read_check(1, count));
    CHECK_EQ(posted_max, rp.pf_max + RP_DIRECT_DEPTH);
    CHECK_EQ(rp.dres, 0);
    for (s = 64; s + 32 <= FSECT512; s += 32) {
        CHECK(read_check(s, 32));
        worker_once();
        CHECK(rp_inflight(&rp) <= rp.pf_max);
    }
    drain();
    CHECK_EQ(bad_copies, 0);
}

/* Prefetch fills its slots at a LAN round trip, then the round trip
 * rises. The next direct read must not go past pf_max + the base depth. */
static void test_rtt_rise_keeps_slot_cap(void)
{
    static uint8_t large_ring[768 * 1024];
    uint32_t s, top = 0;

    setup(0, 11);
    ring_base = large_ring;
    ring_len = sizeof(large_ring);
    rp_init(&rp, &OPS, ring_base, ring_len, RP_DIRECT_CHUNK, 11, 600);
    fake_srtt_us = 1000;
    for (s = 0; s + 32 <= 4096 && s + 32 <= FSECT512; s += 32) {
        CHECK(read_check(s, 32));
        if (rp_inflight(&rp) > top)
            top = rp_inflight(&rp);
    }
    CHECK_EQ(top, rp.pf_max);
    fake_srtt_us = 50000;
    posted_max = nposted;
    CHECK(read_check(1, 512));
    CHECK_EQ(rp.ddepth, 6);
    CHECK(posted_max <= rp.pf_max + RP_DIRECT_DEPTH);
    CHECK_EQ(rp.dres, 0);
    drain();

    /* At 50 ms with no direct read, prefetch can still use pf_max. */
    top = 0;
    for (s = 4096; s + 32 <= 8192 && s + 32 <= FSECT512; s += 32) {
        CHECK(read_check(s, 32));
        if (rp_inflight(&rp) > top)
            top = rp_inflight(&rp);
    }
    CHECK_EQ(top, rp.pf_max);
    drain();
    CHECK_EQ(bad_copies, 0);
}

/* cdvdman pattern with the worker keeping up: nearly all hits. */
static void test_sequential(void)
{
    uint32_t s;
    int bad = 0;
    setup(sizeof(ring), 11);
    CHECK_EQ(rp.ra.nslots, 8);
    for (s = 0; s + 32 <= FSECT512; s += 32) {
        bad += !read_check(s, 32);
        worker_once();
    }
    drain();
    CHECK_EQ(bad, 0);
    printf("  seq: reads %u hits %u pending %u direct %u pf %u/%u short %u fail %u\n", rp.st.ring_reads, rp.st.hits,
           rp.st.pending_hits, rp.st.direct, rp.st.pf_ok, rp.st.pf_issued, rp.st.pf_short, rp.st.pf_fail);
    CHECK(rp.st.hits + rp.st.pending_hits > rp.st.ring_reads * 95 / 100);
    CHECK_EQ(rp.st.pf_fail, 0);
    CHECK(rp.st.pf_short <= 12); /* only the window past end of file */
    CHECK_EQ(bad_copies, 0);
    CHECK(copies_into_ring > 0);
    CHECK(posted_max <= 11 + RP_DIRECT_DEPTH);
}

static void test_cdvd_replay(void)
{
    static const uint32_t walks[] = {13, 2713, 117, 3950, 506, 1900};
    uint32_t i, j, lsn, rng = 216;

    setup(sizeof(ring), RP_PF_MAX(16));
    slot_limit = 16;
    for (i = 0; i < 40; i++) {
        rng = rng * 1664525u + 1013904223u;
        lsn = 8 * ((rng >> 16) % (FSECT512 / 32));
        CHECK(read_check(lsn * 4, 32));
        worker_once();
    }
    for (i = 0; i < sizeof(walks) / sizeof(walks[0]); i++) {
        for (j = 0; j < 3; j++) {
            CHECK(read_check((walks[i] + j * 8) * 4, 32));
            worker_once();
        }
    }
    for (i = 0; i < 400; i++) {
        CHECK(read_check((640 + i * 8) * 4, 32));
        worker_once();
    }
    drain();
    printf("  cdvd replay: %u blocking round trips (%u demand, %u fill waits)\n",
           demand_wait_calls + fill_wait_calls, demand_wait_calls, fill_wait_calls);
    printf("  cdvd counters: hits %u waited hits %u misses %u read-throughs %u partial %u stalls %u\n",
           rp.st.hits, rp.st.pending_hits, rp.st.misses, rp.st.rthru, rp.st.partial, rp.st.stalls);
    /* Before read-through, partial hits and adaptive windows: 59 (53 demand, 6 fill waits). */
    CHECK(demand_wait_calls + fill_wait_calls < 59);
    CHECK_EQ(rp.st.ring_reads, 458);
    CHECK_EQ(rp.st.hits + rp.st.pending_hits + rp.st.misses, rp.st.ring_reads);
    CHECK_EQ(rp.st.misses, demand_wait_calls);
    CHECK_EQ(rp.st.direct + rp.st.rthru, rp.st.misses);
    CHECK(rp.st.rthru > 0);
    CHECK(rp.st.partial <= rp.st.misses);
    CHECK_EQ(rp.st.pending_waits, fill_wait_calls);
    CHECK_EQ(rp.st.stalls, rp.st.pending_hits);
    CHECK_EQ(demand_waits_on_prefetch, 0);
    CHECK_EQ(bad_copies, 0);
}

/* Demand reads that find their range in flight wait for the worker's
 * completion signal; they never wait on (or collect) a prefetch id. */
static void test_pending_waits_for_worker(void)
{
    uint32_t s;
    int bad = 0;
    setup(sizeof(ring), 7);
    for (s = 0; s < 4096; s += 32)
        bad += !read_check(s, 32);
    CHECK_EQ(bad, 0);
    CHECK(rp.st.pending_hits > 0);
    CHECK_EQ(demand_waits_on_prefetch, 0);
    CHECK(signals > 0);
    CHECK_EQ(rp.st.hits + rp.st.pending_hits + rp.st.misses, rp.st.ring_reads);
    CHECK_EQ(rp.st.stalls, rp.st.pending_hits);
    CHECK_EQ(rp.st.pending_waits, fill_wait_calls);
    CHECK_EQ(rp.st.stall_max_ms, 1);
    CHECK_EQ(rp.st.rthru, 1);
    CHECK_EQ(rp.st.direct, 0);
    drain();
    CHECK_EQ(bad_copies, 0);
}

/* Fix round 1, issue 1 (livelock): the old interleaving was "a demand read
 * collects fill B's reply, the worker then picks B as oldest and its wait
 * returns RP_EGONE at once"; the worker returned without blocking or
 * progress and spun at priority 7. Reproduced deterministically: the
 * transport forgets the oldest fill's id (as if someone else took it). Every
 * worker step must now complete a fill; the old code left nfill unchanged. */
static void test_worker_gone_makes_progress(void)
{
    uint32_t s, n0, steps = 0;
    int i;
    setup(sizeof(ring), 7);
    for (s = 0; s < 64; s += 32)
        CHECK(read_check(s, 32));
    n0 = rp_inflight(&rp);
    CHECK(n0 >= 2);
    for (i = 0; i < MAXREQ; i++) /* the transport forgets every fill id */
        if (R[i].used && R[i].buf >= ring_base && R[i].buf < ring_base + ring_len) {
            R[i].used = 0;
            nposted--;
        }
    while (rp_inflight(&rp) && steps < 3 * n0) {
        uint32_t before = rp_inflight(&rp), g = rp.fill_gen;
        worker_once();
        steps++;
        CHECK(rp_inflight(&rp) < before || rp.fill_gen != g); /* progress every step */
    }
    CHECK_EQ(rp_inflight(&rp), 0);
    CHECK_EQ(rp.st.worker_gone, n0);
    CHECK_EQ(steps, n0);
    CHECK_EQ(narmed, 0);
    /* The stream recovers and can prefetch again. */
    for (s = 64; s < 512; s += 32)
        CHECK(read_check(s, 32));
    drain();
    CHECK_EQ(demand_waits_on_prefetch, 0);
}

/* Fix round 1, issue 2: with every transport slot busy, a direct read
 * waits for a slot (the worker frees one) instead of failing. */
static void test_slot_pressure(void)
{
    uint32_t s;
    setup(sizeof(ring), 7);
    slot_limit = 4; /* fewer slots than prefetch wants */
    for (s = 0; s < 1024; s += 32)
        CHECK(read_check(s, 32));
    CHECK(rp.st.pf_nobuf > 0);  /* prefetch gave requests up, never waited */
    CHECK(read_check(4000, 300)); /* direct, 2 chunks, slots all taken */
    CHECK(rp.st.direct_slot_waits > 0);
    CHECK(posted_max <= 4);
    CHECK_EQ(rp.st.errors, 0);
    drain();
    /* slots held and nothing frees them: the read limit still applies */
    setup(sizeof(ring), 7);
    for (s = 0; s < 128; s += 32)
        CHECK(read_check(s, 32));
    slot_limit = nposted;
    blackhole = 1;
    CHECK_EQ(rp_read(&rp, HANDLE, 8000, buf, 300), RP_ERLIM);
    blackhole = 0;
    slot_limit = MAXREQ;
    drain();
}

/* Minor: prefetch never starts past a known file size. */
static void test_file_clip(void)
{
    uint32_t s;
    setup(sizeof(ring), 7);
    file_sect_known = FSECT512 / 4;
    for (s = FSECT512 - 1024; s < FSECT512; s += 32)
        CHECK(read_check(s, 32));
    drain();
    CHECK_EQ(rp.st.pf_fail, 0);
    CHECK(rp.st.pf_short <= 2); /* only requests straddling the end are sent */
    CHECK(rp.st.pf_clipped > 0);
    CHECK(rp.st.pf_issued <= 1024u / 128u + 2);
    printf("  clip: issued %u short %u clipped %u\n", rp.st.pf_issued, rp.st.pf_short, rp.st.pf_clipped);
}

static void test_write_vmc_block(void)
{
    static uint8_t block[16 * 512];

    setup(sizeof(ring), 7);
    memset(block, 0xFF, sizeof(block));
    CHECK_EQ(rp_write(&rp, HANDLE, 32, block, 16), 16);
    CHECK_EQ(bwrite_calls, 1);
    CHECK_EQ(bwrite_count, 16);
    CHECK_EQ(memcmp(disk + 32 * 512u, block, sizeof(block)), 0);
}

/* A write inside the prefetched window is never served stale. */
static void test_write_invalidates(void)
{
    static uint8_t w[64 * 512];
    uint32_t s;
    setup(sizeof(ring), 7);
    for (s = 0; s < 256; s += 32)
        CHECK(read_check(s, 32));
    worker_once();
    memset(w, 0x5A, sizeof(w));
    CHECK_EQ(rp_write(&rp, HANDLE, 300, w, 10), 10); /* unaligned range */
    CHECK(read_check(256, 64));                      /* covers 300..309 */
    CHECK_EQ(buf[(300 - 256) * 512], 0x5A);
    for (s = 320; s < 1024; s += 32)
        CHECK(read_check(s, 32));
    rp_invalidate_file(&rp, HANDLE);
    CHECK(read_check(1024, 32));
    drain();
}

/* Unaligned reads, ring off, end of file. */
static void test_direct_paths(void)
{
    int r;
    setup(sizeof(ring), 7);
    CHECK(read_check(3, 5));
    CHECK(read_check(7, 300)); /* > one 64 KiB chunk, pipelined */
    setup(0, 7);               /* ra=0 */
    CHECK_EQ(rp.ra.nslots, 0);
    CHECK(read_check(0, 32));
    CHECK(read_check(32, 32));
    CHECK(read_check(64, 512));
    CHECK_EQ(rp.st.direct, 3);
    CHECK_EQ(rp.st.misses, 3);
    CHECK_EQ(nposted, 0);
    setup(sizeof(ring), 7);
    CHECK(read_check(FSECT512 - 64, 32));
    r = rp_read(&rp, HANDLE, FSECT512 - 32, buf, 64); /* short at EOF */
    CHECK_EQ(r, 32);
    drain();
}

/* Read limit: a blackholed server fails the read after rlim, cancels its
 * own requests, and the in-flight prefetches are not completed early. */
static void test_rlim(void)
{
    uint32_t s, t0;
    int r;
    setup(sizeof(ring), 7);
    for (s = 0; s < 128; s += 32)
        CHECK(read_check(s, 32));
    blackhole = 1;
    t0 = fake_now;
    r = rp_read(&rp, HANDLE, 2048, buf, 32); /* miss: read-through */
    CHECK_EQ(r, RP_ERLIM);
    CHECK(fake_now - t0 >= 600000 && fake_now - t0 < 620000);
    CHECK(rp_inflight(&rp) > 0);
    CHECK_EQ(nposted, rp_inflight(&rp)); /* the demand fill was cancelled */
    s = rp_read(&rp, HANDLE, 192, buf, 32) == RP_ERLIM; /* [48,80) in flight: waits, gives up */
    CHECK(s);
    CHECK(rp_inflight(&rp) > 0); /* prefetches stay with the worker */
    CHECK(rp.st.rlim_fail >= 2);
    CHECK_EQ(rp.st.misses, 2); /* the pending-only timeout adds no miss */
    CHECK_EQ(rp.st.stalls, 1);
    CHECK_EQ(rp.st.stall_max_ms, 600000);
    CHECK(rp.st.pending_waits > rp.st.stalls);
    CHECK_EQ(narmed, rp_inflight(&rp));
    blackhole = 0;
    CHECK(read_check(192, 32)); /* the link is back */
    drain();
    CHECK_EQ(bad_copies, 0);
}

/* Fix round 2: fill waits are short slices (a missed wake costs at most
 * one slice), and the worker is kicked when demand stops holding prefetch
 * back (slot wait over, write done). */
static void test_fill_slice_and_kicks(void)
{
    static uint8_t w[8 * 512];
    uint32_t s, k0, t0;
    setup(sizeof(ring), 7);
    miss_wakes = 1000000; /* every waiter misses its wake */
    t0 = fake_now;
    for (s = 0; s < 1024; s += 32)
        CHECK(read_check(s, 32));
    CHECK(fill_wait_max_ms > 0);
    CHECK(fill_wait_max_ms <= RP_FILL_SLICE_MS);
    /* each pending wait stalled one slice at most, not a 10 s read slice */
    CHECK(fake_now - t0 <= (rp.st.pending_waits + 1) * RP_FILL_SLICE_MS + 4096);
    miss_wakes = 0;
    drain();
    k0 = kicks;
    memset(w, 0x33, sizeof(w));
    CHECK_EQ(rp_write(&rp, HANDLE, 64, w, 8), 8);
    CHECK_EQ(kicks, k0 + 1); /* write done: prefetch may resume */
    CHECK_EQ(rp.slot_waiters, 0);
    slot_limit = 2;
    for (s = 2048; s < 2048 + 256; s += 32)
        CHECK(read_check(s, 32));
    k0 = kicks;
    CHECK(read_check(6000, 300)); /* waits for slots */
    CHECK(rp.st.direct_slot_waits > 0);
    CHECK(kicks > k0);
    CHECK_EQ(rp.slot_waiters, 0);
    slot_limit = MAXREQ;
    drain();
}

static void test_read_through(void)
{
    setup(sizeof(ring), 7);
    CHECK(read_check(0, 32));
    CHECK_EQ(demand_count, 128);
    CHECK_EQ(rp.st.rthru, 1);
    CHECK_EQ(rp.st.misses, 1);
    CHECK_EQ(rp.st.direct, 0);
    CHECK_EQ(rp.st.pf_issued, 0);
    CHECK_EQ(rp_inflight(&rp), 0);
    CHECK_EQ(narmed, 0);
    CHECK_EQ(signals, 1);
    CHECK(read_check(32, 32));
    CHECK_EQ(rp.st.hits, 1);
    CHECK_EQ(demand_wait_calls, 1);
    CHECK_EQ(bad_copies, 0);
    drain();
}

static void test_partial_hit(void)
{
    setup(sizeof(ring), 7);
    CHECK(read_check(0, 32));
    CHECK(read_check(112, 32)); /* valid prefix [112, 128) */
    CHECK_EQ(demand_sector, 128);
    CHECK_EQ(demand_count, 128); /* read-through starts at the hole */
    CHECK_EQ(demand_wait_calls, 2);
    CHECK_EQ(rp.st.partial, 1);
    CHECK_EQ(rp.st.rthru, 2);
    CHECK_EQ(rp.st.misses, 2);
    CHECK_EQ(rp.st.hits, 0);

    setup(sizeof(ring), 7);
    CHECK(read_check(128, 32));
    CHECK(read_check(112, 32)); /* valid suffix [128, 144) */
    CHECK_EQ(demand_sector, 112);
    CHECK_EQ(demand_count, 16); /* the next slot clips the read-through */
    CHECK_EQ(demand_wait_calls, 2);
    CHECK_EQ(rp.st.partial, 1);
    CHECK_EQ(rp.st.rthru, 2);
    CHECK_EQ(rp.st.misses, 2);
    CHECK_EQ(rp.st.hits, 0);
    CHECK_EQ(bad_copies, 0);

    setup(sizeof(ring), 7);
    CHECK(read_check(0, 32));
    CHECK(read_check(160, 32));
    CHECK(read_check(112, 64)); /* a hole between a valid prefix and suffix */
    CHECK_EQ(demand_sector, 128);
    CHECK_EQ(demand_count, 32);
    CHECK_EQ(rp.st.partial, 1);
}

static void test_read_through_bad_checksum(void)
{
    setup(sizeof(ring), 7);
    sum_mode = corrupt_every = 1;
    CHECK(read_check(128, 32));
    CHECK_EQ(demand_wait_calls, 2);
    CHECK_EQ(demand_sector, 128);
    CHECK_EQ(demand_count, 32); /* direct retry only reads the requested range */
    CHECK_EQ(rp.st.pf_sum, 1);
    CHECK_EQ(rp.st.pf_badsum, 1);
    CHECK_EQ(rp.st.rthru, 0);
    CHECK_EQ(rp.st.direct, 1);
    CHECK_EQ(rp.st.misses, 1);
    CHECK_EQ(narmed, 0);
    CHECK_EQ(ra_probe(&rp.ra, HANDLE, 32, 8, NULL), RA_MISS);
}

static void test_read_through_invalidate(void)
{
    setup(sizeof(ring), 7);
    invalidate_read_through = 1;
    CHECK(read_check(128, 32));
    CHECK_EQ(demand_wait_calls, 2);
    CHECK_EQ(rp.st.rthru, 0);
    CHECK_EQ(rp.st.direct, 1);
    CHECK_EQ(rp.st.misses, 1);
    CHECK_EQ(rp.ra.st.stale_drop, 1);
    CHECK_EQ(narmed, 0);
}

static void test_read_through_eof(void)
{
    setup(sizeof(ring), 7);
    sum_mode = 1;
    CHECK(read_check(FSECT512 - 64, 32));
    CHECK_EQ(demand_count, 128);
    CHECK_EQ(rp.st.rthru, 1);
    CHECK_EQ(rp.st.pf_sum, 1);
    CHECK_EQ(rp.ra.st.fill_fail, 0);
    CHECK_EQ(ra_probe(&rp.ra, HANDLE, (FSECT512 - 64) / 4, 8, NULL), RA_MISS);
    CHECK_EQ(rp_read(&rp, HANDLE, FSECT512 - 16, buf, 32), 16);
    CHECK(memcmp(buf, disk + (FSECT512 - 16) * 512u, 16 * 512u) == 0);
    CHECK_EQ(rp.st.rthru, 2);
    CHECK_EQ(rp.st.misses, 2);
    CHECK_EQ(rp.st.direct, 0);
    CHECK_EQ(narmed, 0);

    setup(sizeof(ring), 7);
    file_sect_known = FSECT512 / 4;
    CHECK(read_check(FSECT512 - 64, 32));
    CHECK_EQ(demand_count, 64);
    CHECK(read_check(FSECT512 - 32, 32));
    CHECK_EQ(demand_wait_calls, 1);
    CHECK_EQ(rp.st.hits, 1);
    drain();
}

/* Known answers shared with the server (udpfsd udpfs.Sum24 test). */
static void test_sum24_vectors(void)
{
    static uint8_t d[4096];
    uint32_t i;
    for (i = 0; i < sizeof(d); i++)
        d[i] = (uint8_t)(i * 7 + 3);
    CHECK_EQ(rp_sum24(d, 4096), 0x215ae5);
    CHECK_EQ(rp_sum24(d, 4093), 0x21661f);
    CHECK_EQ(rp_sum24(d, 0), 0xFFFFFF);
    d[100] ^= 1;
    CHECK(rp_sum24(d, 4096) != 0x215ae5);
}

/* A server that sends checksums and a clean ring: every fill is checked
 * and accepted, behaviour as without checksums. */
static void test_checksum_clean(void)
{
    uint32_t s;
    int bad = 0;
    setup(sizeof(ring), 7);
    sum_mode = 1;
    for (s = 0; s < 8192; s += 32) {
        bad += !read_check(s, 32);
        worker_once();
    }
    drain();
    CHECK_EQ(bad, 0);
    CHECK(sum_requests > 0);
    CHECK(rp.st.pf_sum > 0);
    CHECK_EQ(rp.st.pf_sum, rp.st.pf_ok + rp.st.rthru);
    CHECK_EQ(rp.st.pf_badsum, 0);
    CHECK_EQ(rp.pf_off, 0);
    CHECK(rp.st.hits + rp.st.pending_hits > rp.st.ring_reads * 90 / 100);
}

/* An older server (no checksum in the reply): fills are accepted unchecked. */
static void test_checksum_absent(void)
{
    uint32_t s;
    int bad = 0;
    setup(sizeof(ring), 7);
    for (s = 0; s < 4096; s += 32) {
        bad += !read_check(s, 32);
        worker_once();
    }
    drain();
    CHECK_EQ(bad, 0);
    CHECK(sum_requests > 0);
    CHECK_EQ(rp.st.pf_sum, 0);
    CHECK_EQ(rp.st.pf_badsum, 0);
    CHECK(rp.st.pf_ok > 0);
}

/* Rare corruption (1 fill in 40): the bad fill is dropped, the reader
 * still gets correct data, and read-ahead stays on. */
static void test_checksum_rare_corruption_recovers(void)
{
    uint32_t s;
    int bad = 0;
    setup(sizeof(ring), 7);
    sum_mode = 1;
    corrupt_every = 40;
    for (s = 0; s + 32 <= FSECT512; s += 32) {
        bad += !read_check(s, 32);
        worker_once();
    }
    drain();
    printf("  rare: fills %u checked %u bad %u off %u direct %u\n", rp.st.pf_issued, rp.st.pf_sum, rp.st.pf_badsum,
           rp.pf_off, rp.st.direct);
    CHECK_EQ(bad, 0); /* no wrong byte ever reached the reader */
    CHECK(rp.st.pf_badsum >= 2);
    CHECK_EQ(rp.pf_off, 0);
    CHECK(rp.st.hits + rp.st.pending_hits > rp.st.ring_reads * 80 / 100);
    CHECK_EQ(bad_copies, 0);
}

/* Frequent corruption (every 3rd fill): data stays correct and read-ahead
 * turns itself off; later reads go direct. */
static void test_checksum_frequent_corruption_backs_off(void)
{
    uint32_t s, issued, checked;
    int bad = 0;
    setup(sizeof(ring), 7);
    sum_mode = 1;
    corrupt_every = 3;
    for (s = 0; s < 8192; s += 32) {
        bad += !read_check(s, 32);
        worker_once();
    }
    drain();
    CHECK_EQ(bad, 0);
    CHECK(rp.st.pf_badsum >= RP_BADSUM_MIN);
    CHECK_EQ(rp.pf_off, 1);
    issued = rp.st.pf_issued;
    checked = rp.st.pf_sum;
    for (; s < 12288; s += 32)
        bad += !read_check(s, 32);
    drain();
    CHECK_EQ(bad, 0);
    CHECK_EQ(rp.st.pf_issued, issued);
    CHECK_EQ(rp.st.pf_sum, checked); /* the back-off also stops read-through */
}

/* Without the check the same corruption reaches the reader: this is the
 * failure the checksum exists for (guards the test's own corruption knob). */
static void test_corruption_undetected_without_checksum(void)
{
    uint32_t s;
    int bad = 0;
    setup(sizeof(ring), 7);
    corrupt_every = 3; /* sum_mode 0: server sends no checksum */
    for (s = 0; s < 8192; s += 32) {
        int r;
        memset(buf, 0xEE, 32 * 512u);
        r = rp_read(&rp, HANDLE, s, buf, 32);
        bad += r != 32 || memcmp(buf, disk + s * 512u, 32 * 512u) != 0;
        worker_once();
    }
    drain();
    CHECK(bad > 0);
}

int main(void)
{
    RUN(test_sum24_vectors);
    RUN(test_checksum_clean);
    RUN(test_checksum_absent);
    RUN(test_checksum_rare_corruption_recovers);
    RUN(test_checksum_frequent_corruption_backs_off);
    RUN(test_corruption_undetected_without_checksum);
    RUN(test_rtt_tuning);
    RUN(test_rtt_rise_keeps_slot_cap);
    RUN(test_sequential);
    RUN(test_cdvd_replay);
    RUN(test_read_through);
    RUN(test_partial_hit);
    RUN(test_read_through_bad_checksum);
    RUN(test_read_through_invalidate);
    RUN(test_read_through_eof);
    RUN(test_pending_waits_for_worker);
    RUN(test_worker_gone_makes_progress);
    RUN(test_slot_pressure);
    RUN(test_file_clip);
    RUN(test_fill_slice_and_kicks);
    RUN(test_write_vmc_block);
    RUN(test_write_invalidates);
    RUN(test_direct_paths);
    RUN(test_rlim);
    return DONE("test_rapath");
}
