/* ra: read-ahead ring, stream detection, invalidation, reference disk. */
#include <string.h>
#include "check.h"
#include "ra.h"

#define SECT RA_SECTOR_SIZE
#define NFILES 3
#define FSECT 2048 /* sectors per simulated file */

static uint32_t rng;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

/* The reference disk: each sector's bytes are a function of its version. */
static uint32_t ver[NFILES + 1][FSECT];
static uint32_t next_ver = 1;

static void gen_sector(uint8_t *p, uint32_t fid, uint32_t lsn, uint32_t v)
{
    uint32_t x = (fid * 0x9E3779B1u) ^ (lsn * 0x85EBCA6Bu) ^ (v * 0xC2B2AE35u) ^ 0x27d4eb2fu;
    uint32_t i;
    for (i = 0; i < SECT; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        p[i] = (uint8_t)x;
        p[i + 1] = (uint8_t)(x >> 8);
        p[i + 2] = (uint8_t)(x >> 16);
        p[i + 3] = (uint8_t)(x >> 24);
    }
}

static void disk_read(uint32_t fid, uint32_t lsn, uint32_t n, uint8_t *dst)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        gen_sector(dst + i * SECT, fid, lsn + i, ver[fid][lsn + i]);
}

static void disk_reset(void)
{
    memset(ver, 0, sizeof(ver));
    next_ver = 1;
}

static uint8_t ring[256 * 1024];
static uint8_t dst[64 * SECT];
static uint8_t want[SECT];
static ra_t ra;

static int read_ok(uint32_t fid, uint32_t lsn, uint32_t n, const uint8_t *buf)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        gen_sector(want, fid, lsn + i, ver[fid][lsn + i]);
        if (memcmp(buf + i * SECT, want, SECT) != 0)
            return 0;
    }
    return 1;
}

/* One read with synchronous, always-successful prefetch fills. */
static int sync_read(uint32_t fid, uint32_t lsn, uint32_t n)
{
    ra_req_t req[4];
    int k, i, hit;
    uint32_t got = ra_lookup(&ra, fid, lsn, n, dst);
    hit = got != 0;
    if (hit) {
        CHECK_EQ(got, n);
        CHECK(read_ok(fid, lsn, n, dst));
    }
    k = ra_on_read(&ra, fid, lsn, n, req, 4);
    CHECK(k >= 0 && k <= 4);
    for (i = 0; i < k; i++) {
        uint8_t *b = ra_fill_begin(&ra, &req[i]);
        CHECK(b != NULL);
        CHECK_EQ(req[i].fid, fid);
        if (!b)
            continue;
        CHECK(req[i].nsect >= 1 && req[i].nsect <= ra.slot_sect);
        if (req[i].lsn + req[i].nsect > FSECT) {
            ra_fill_done(&ra, &req[i], 0);
            continue;
        }
        disk_read(req[i].fid, req[i].lsn, req[i].nsect, b);
        ra_fill_done(&ra, &req[i], 1);
    }
    return hit;
}

static void setup(void)
{
    disk_reset();
    memset(&ra, 0xA5, sizeof(ra));
    CHECK_EQ(ra_init(&ra, ring, sizeof(ring), 32 * 1024), 0);
    CHECK_EQ(ra.nslots, 8);
    CHECK_EQ(ra.slot_sect, 16);
}

static void test_ra_init(void)
{
    ra_req_t req[4], bogus;
    CHECK_EQ(ra_init(&ra, NULL, sizeof(ring), 32768), -1);
    CHECK_EQ(ra.nslots, 0);
    CHECK_EQ(ra_lookup(&ra, 1, 0, 8, dst), 0);
    CHECK_EQ(ra_on_read(&ra, 1, 0, 8, req, 4), 0);
    CHECK_EQ(ra_on_read(&ra, 1, 8, 8, req, 4), 0);
    ra_invalidate(&ra, 1, 0, 8);
    CHECK_EQ(ra_init(&ra, ring, 0, 32768), -1);
    CHECK_EQ(ra_init(&ra, ring, 16384, 32768), -1);   /* smaller than a slot */
    CHECK_EQ(ra_init(&ra, ring, sizeof(ring), 1000), -1); /* not sectors */
    CHECK_EQ(ra_init(&ra, ring, sizeof(ring), 0), -1);
    CHECK_EQ(ra_init(&ra, ring, sizeof(ring), 2u * 1024 * 1024), -1);
    CHECK_EQ(ra_init(&ra, ring, sizeof(ring), 2048), 0);
    CHECK_EQ(ra.nslots, RA_MAX_SLOTS); /* 128 would fit; capped */
    CHECK_EQ(ra_init(&ra, ring, sizeof(ring) - 1, 65536), 0);
    CHECK_EQ(ra.nslots, 3);

    /* requests that are not pending fills are refused / ignored */
    setup();
    bogus.fid = 1;
    bogus.lsn = 0;
    bogus.nsect = 16;
    bogus.slot = 0;
    CHECK(ra_fill_begin(&ra, &bogus) == NULL);
    ra_fill_done(&ra, &bogus, 1);
    CHECK_EQ(ra_lookup(&ra, 1, 0, 8, dst), 0);
    bogus.slot = -1;
    CHECK(ra_fill_begin(&ra, &bogus) == NULL);
    ra_fill_done(&ra, &bogus, 1);
    bogus.slot = 1000;
    CHECK(ra_fill_begin(&ra, &bogus) == NULL);
    ra_fill_done(&ra, &bogus, 1);
    CHECK_EQ(ra_on_read(&ra, 1, 0, 8, req, 0), 0);
    CHECK_EQ(ra_on_read(&ra, 1, 8, 8, req, 0), 0);
}

/* A sequential stream of 8-sector reads: prefetches, then full hits. */
static void test_ra_sequential(void)
{
    int i, hits = 0;
    setup();
    for (i = 0; i < 128; i++)
        hits += sync_read(1, (uint32_t)i * 8, 8);
    CHECK(ra.st.prefetches > 0);
    CHECK(hits >= 126); /* first two reads detect the stream */
    CHECK_EQ(ra.st.hits, (uint32_t)hits);
}

/* Odd read sizes that straddle slots still hit. */
static void test_ra_sequential_unaligned(void)
{
    uint32_t lsn = 5, n;
    int i, hits = 0;
    setup();
    for (i = 0; i < 100; i++) {
        n = 1 + (uint32_t)(i % 13);
        hits += sync_read(2, lsn, n);
        lsn += n;
    }
    CHECK(hits >= 95);
}

/* Two interleaved streams (e.g. video + audio) both hit. */
static void test_ra_two_streams(void)
{
    int i, ha = 0, hb = 0, hc = 0;
    setup();
    for (i = 0; i < 100; i++) {
        ha += sync_read(1, (uint32_t)i * 8, 8);
        hb += sync_read(2, 1000 + (uint32_t)i * 4, 4);
    }
    CHECK(ha >= 97);
    CHECK(hb >= 97);

    /* Two streams in the same file. */
    setup();
    ha = hb = 0;
    for (i = 0; i < 100; i++) {
        ha += sync_read(3, (uint32_t)i * 8, 8);
        hb += sync_read(3, 1100 + (uint32_t)i * 8, 8);
    }
    CHECK(ha >= 97);
    CHECK(hb >= 97);

    /* Random reads mixed in do not break both streams. */
    setup();
    ha = hb = 0;
    rng = 99;
    for (i = 0; i < 100; i++) {
        ha += sync_read(1, (uint32_t)i * 8, 8);
        hc += sync_read(3, rnd() % 1900, 1 + rnd() % 8);
        hb += sync_read(2, 500 + (uint32_t)i * 8, 8);
        (void)hc;
    }
    CHECK(ha >= 90);
    CHECK(hb >= 90);
}

/* Prime a stream so slots for [16, 64) of fid 1 are filled. */
static void prime(void)
{
    setup();
    sync_read(1, 0, 8);
    sync_read(1, 8, 8);
    sync_read(1, 16, 8);
    CHECK_EQ(ra_lookup(&ra, 1, 16, 16, dst), 16);
}

/* Only full hits: a range partly cached copies nothing. */
static void test_ra_partial_miss(void)
{
    prime();
    memset(dst, 0x77, 16 * SECT);
    CHECK_EQ(ra_lookup(&ra, 1, 12, 8, dst), 0); /* 12..16 never cached */
    CHECK_EQ(dst[0], 0x77);
    CHECK_EQ(dst[8 * SECT - 1], 0x77);
    CHECK_EQ(ra_lookup(&ra, 2, 16, 8, dst), 0); /* other file */
    CHECK_EQ(ra_lookup(&ra, 1, 16, 0, dst), 0);
    CHECK_EQ(ra_lookup(&ra, 1, 20, 40, dst), 40); /* spans 3 slots */
    CHECK(read_ok(1, 20, 40, dst));
}

/* Review Focus 4: invalidate then lookup -> miss. */
static void test_ra_invalidate(void)
{
    ra_req_t req[4];
    int k;
    uint8_t *b;

    prime();
    ra_invalidate(&ra, 1, 40, 1);
    CHECK_EQ(ra_lookup(&ra, 1, 40, 1, dst), 0);
    CHECK_EQ(ra_lookup(&ra, 1, 32, 16, dst), 0); /* the slot holding 40 */
    CHECK_EQ(ra_lookup(&ra, 1, 16, 16, dst), 16); /* others survive */
    ra_invalidate(&ra, 2, 0, 0xFFFFFFFFu);         /* other file: no effect */
    CHECK_EQ(ra_lookup(&ra, 1, 16, 16, dst), 16);
    ra_invalidate(&ra, 1, 0, 0);                   /* empty range */
    CHECK_EQ(ra_lookup(&ra, 1, 16, 16, dst), 16);
    ra_invalidate(&ra, 1, 31, 1);                  /* last sector of [16,32) */
    CHECK_EQ(ra_lookup(&ra, 1, 16, 1, dst), 0);
    ra_invalidate(&ra, 1, 0xFFFFFFF0u, 0x100);     /* saturates, no wrap to 0 */
    CHECK_EQ(ra_lookup(&ra, 1, 48, 16, dst), 16);
    ra_invalidate(&ra, 1, 0, 0xFFFFFFFFu);         /* whole file */
    CHECK_EQ(ra_lookup(&ra, 1, 48, 16, dst), 0);
    CHECK_EQ(ra_lookup(&ra, 1, 64, 16, dst), 0);
    /* ... and its stream is forgotten: continuing at 16 starts a new one */
    CHECK_EQ(ra_on_read(&ra, 1, 16, 8, req, 4), 0);
    k = ra_on_read(&ra, 1, 24, 8, req, 4);
    CHECK(k >= 1);
    while (k > 0)
        ra_fill_done(&ra, &req[--k], 0);

    /* Invalidate while a fill is in flight: the fill is dropped. */
    setup();
    sync_read(1, 0, 8);
    k = ra_on_read(&ra, 1, 8, 8, req, 4);
    CHECK(k >= 1);
    b = ra_fill_begin(&ra, &req[0]);
    CHECK(b != NULL);
    disk_read(1, req[0].lsn, req[0].nsect, b); /* old data */
    ra_invalidate(&ra, 1, req[0].lsn, 1);
    ver[1][req[0].lsn] = next_ver++;           /* the write lands */
    ra_fill_done(&ra, &req[0], 1);
    CHECK_EQ(ra_lookup(&ra, 1, req[0].lsn, 1, dst), 0);
    CHECK_EQ(ra.st.stale_drop, 1);
    while (--k >= 1)
        ra_fill_done(&ra, &req[k], 0);
}

/* A slot being filled is never returned; a failed fill frees the slot. */
static void test_ra_filling_and_fail(void)
{
    ra_req_t req[4], again[4];
    int k, k2, i;
    uint8_t *b;

    setup();
    sync_read(1, 0, 8);
    k = ra_on_read(&ra, 1, 8, 8, req, 4);
    CHECK(k >= 2);
    b = ra_fill_begin(&ra, &req[0]);
    CHECK(b != NULL);
    disk_read(1, req[0].lsn, req[0].nsect, b);
    CHECK_EQ(ra_lookup(&ra, 1, req[0].lsn, 1, dst), 0); /* filling */
    ra_fill_done(&ra, &req[0], 1);
    CHECK_EQ(ra_lookup(&ra, 1, req[0].lsn, 1, dst), 1);

    /* fail the second: slot freed, its range missed */
    CHECK(ra_fill_begin(&ra, &req[1]) != NULL);
    ra_fill_done(&ra, &req[1], 0);
    CHECK_EQ(ra.st.fill_fail, 1);
    CHECK_EQ(ra.slot[req[1].slot].state, RA_SLOT_FREE);
    CHECK_EQ(ra_lookup(&ra, 1, req[1].lsn, 1, dst), 0);
    /* a second done for the same request is ignored */
    ra_fill_done(&ra, &req[1], 1);
    CHECK_EQ(ra_lookup(&ra, 1, req[1].lsn, 1, dst), 0);
    for (i = 2; i < k; i++)
        ra_fill_done(&ra, &req[i], 0);

    /* failed fill (e.g. end of file) stops prefetch at that lsn ... */
    k2 = ra_on_read(&ra, 1, 16, 8, again, 4);
    for (i = 0; i < k2; i++) {
        CHECK(again[i].lsn < req[1].lsn);
        ra_fill_done(&ra, &again[i], 0);
    }
    /* ... until the stream reads past it */
    sync_read(1, 24, 8);
    for (i = 32; (uint32_t)i <= req[1].lsn; i += 8)
        sync_read(1, (uint32_t)i, 8);
    k2 = ra_on_read(&ra, 1, (uint32_t)i, 8, again, 4);
    CHECK(k2 >= 1);
    for (i = 0; i < k2; i++)
        ra_fill_done(&ra, &again[i], 0);
}

/*
 * Review Focus 3: 10k randomized ops against a reference disk. Prefetch
 * fills complete late and in any order, the simulated server runs each fill
 * at a random time between issue and completion, some fills fail, writes
 * are asynchronous (invalidate at issue, server applies later, invalidate
 * at reply; at most one outstanding, R13). A hit must equal the disk; while
 * a write is applied but unreplied, the pre-write data is also accepted.
 */
#define MAXP 64
struct pend {
    ra_req_t req;
    uint8_t *buf;
    int executed, ok;
};

static struct pend P[MAXP];
static int np;

static struct {
    int active, applied;
    uint32_t fid, lsn, n;
    uint32_t old[64];
} W;

static void exec_fill(struct pend *p)
{
    p->executed = 1;
    if (p->req.lsn + p->req.nsect > FSECT) {
        p->ok = 0; /* short read at end of file */
        return;
    }
    disk_read(p->req.fid, p->req.lsn, p->req.nsect, p->buf);
    p->ok = (rnd() % 25) != 0;
}

static int accept_sector(uint32_t fid, uint32_t lsn, const uint8_t *buf)
{
    gen_sector(want, fid, lsn, ver[fid][lsn]);
    if (memcmp(buf, want, SECT) == 0)
        return 1;
    if (W.active && W.applied && W.fid == fid && lsn >= W.lsn && lsn < W.lsn + W.n) {
        gen_sector(want, fid, lsn, W.old[lsn - W.lsn]);
        return memcmp(buf, want, SECT) == 0;
    }
    return 0;
}

static uint32_t ref_hits, ref_bad, ref_reads, ref_sectors_hit;

static void ref_read(uint32_t fid, uint32_t lsn, uint32_t n)
{
    ra_req_t req[4];
    uint32_t i, got;
    int k, j;
    ref_reads++;
    got = ra_lookup(&ra, fid, lsn, n, dst);
    if (got) {
        CHECK_EQ(got, n);
        ref_hits++;
        ref_sectors_hit += n;
        for (i = 0; i < n; i++)
            if (!accept_sector(fid, lsn + i, dst + i * SECT))
                ref_bad++;
    }
    k = ra_on_read(&ra, fid, lsn, n, req, 4);
    for (j = 0; j < k; j++) {
        struct pend *p;
        CHECK(np < MAXP);
        if (np >= MAXP) {
            ra_fill_done(&ra, &req[j], 0);
            continue;
        }
        p = &P[np++];
        p->req = req[j];
        p->buf = ra_fill_begin(&ra, &req[j]);
        CHECK(p->buf != NULL);
        p->executed = 0;
        p->ok = 0;
        if (rnd() % 2)
            exec_fill(p);
    }
}

static void progress(void)
{
    int i;
    for (i = 0; i < np; i++) {
        if (!P[i].executed && rnd() % 4 == 0)
            exec_fill(&P[i]);
    }
    /* complete in random order */
    for (i = 0; i < np;) {
        if (P[i].executed && rnd() % 6 == 0) {
            ra_fill_done(&ra, &P[i].req, P[i].ok);
            P[i] = P[--np];
        } else {
            i++;
        }
    }
    if (W.active && !W.applied && rnd() % 2 == 0) {
        uint32_t s;
        for (s = 0; s < W.n; s++) {
            W.old[s] = ver[W.fid][W.lsn + s];
            ver[W.fid][W.lsn + s] = next_ver++;
        }
        W.applied = 1;
    } else if (W.active && W.applied && rnd() % 2 == 0) {
        ra_invalidate(&ra, W.fid, W.lsn, W.n); /* reply */
        W.active = 0;
    }
}

static void test_ra_reference_10k(void)
{
    struct { uint32_t fid, lsn; } cur[3];
    int op, i;
    uint32_t fid, lsn, n, s;

    setup();
    rng = 0xC0FFEE;
    np = 0;
    memset(&W, 0, sizeof(W));
    ref_hits = ref_bad = ref_reads = ref_sectors_hit = 0;
    for (i = 0; i < 3; i++) {
        cur[i].fid = 1 + (uint32_t)i;
        cur[i].lsn = rnd() % FSECT;
    }
    for (op = 0; op < 10000; op++) {
        uint32_t r = rnd() % 100;
        if (r < 10 && !W.active) {
            W.fid = 1 + rnd() % NFILES;
            W.n = 1 + rnd() % 64;
            W.lsn = rnd() % (FSECT - W.n + 1);
            if (rnd() % 2) {
                /* just ahead of a stream, where prefetches are in flight */
                int c = (int)(rnd() % 3);
                W.fid = cur[c].fid;
                W.lsn = cur[c].lsn + rnd() % 64;
                if (W.lsn + W.n > FSECT)
                    W.lsn = FSECT - W.n;
            }
            W.applied = 0;
            W.active = 1;
            ra_invalidate(&ra, W.fid, W.lsn, W.n); /* issue */
        } else if (r < 11) {
            /* close/reopen of a handle */
            ra_invalidate(&ra, 1 + rnd() % NFILES, 0, 0xFFFFFFFFu);
        } else if (r < 65) {
            int c = (int)(rnd() % 3);
            n = (rnd() % 4 == 0) ? 1 + rnd() % 32 : 8;
            if (cur[c].lsn + n > FSECT) {
                cur[c].fid = 1 + rnd() % NFILES;
                cur[c].lsn = rnd() % (FSECT / 2);
            }
            ref_read(cur[c].fid, cur[c].lsn, n);
            cur[c].lsn += n;
        } else {
            fid = 1 + rnd() % NFILES;
            n = 1 + rnd() % 32;
            lsn = rnd() % (FSECT - n + 1);
            ref_read(fid, lsn, n);
        }
        progress();
    }
    /* drain, then sweep every file */
    while (np || W.active)
        progress();
    for (fid = 1; fid <= NFILES; fid++)
        for (s = 0; s < FSECT; s += 16)
            ref_read(fid, s, 16);
    while (np)
        progress();
    for (i = 0; i < (int)ra.nslots; i++)
        CHECK(ra.slot[i].state != RA_SLOT_FILLING);

    printf("  reference: %u reads, %u hits (%u sectors), %u bad, %u prefetches, "
           "%u fill fails, %u stale drops, %u evictions\n",
           ref_reads, ref_hits, ref_sectors_hit, ref_bad, ra.st.prefetches,
           ra.st.fill_fail, ra.st.stale_drop, ra.st.evictions);
    CHECK_EQ(ref_bad, 0);
    CHECK(ref_hits > 1000);
    CHECK(ra.st.stale_drop > 0); /* the race was exercised */
}


/* Task 11: probe reports in-flight ranges as pending; abort frees quietly. */
static void test_ra_probe_pending(void)
{
    ra_req_t req[8];
    int k, slot = -1, i;
    uint8_t *b;
    setup();
    sync_read(1, 0, 8);
    k = ra_on_read(&ra, 1, 8, 8, req, 8);
    CHECK(k >= 2);
    CHECK_EQ(ra_probe(&ra, 1, 0, 8, &slot), RA_MISS); /* never cached */
    b = ra_fill_begin(&ra, &req[0]);
    CHECK(b != NULL);
    CHECK_EQ(ra_probe(&ra, 1, req[0].lsn, 4, &slot), RA_PENDING);
    CHECK_EQ(slot, req[0].slot);
    /* range spanning two in-flight slots: pending on the lower one */
    CHECK_EQ(ra_probe(&ra, 1, req[0].lsn + 8, 16, &slot), RA_PENDING);
    CHECK_EQ(slot, req[0].slot);
    disk_read(1, req[0].lsn, req[0].nsect, b);
    ra_fill_done(&ra, &req[0], 1);
    CHECK_EQ(ra_probe(&ra, 1, req[0].lsn, 16, &slot), RA_HIT);
    CHECK_EQ(ra_probe(&ra, 1, req[0].lsn + 8, 16, &slot), RA_PENDING);
    CHECK_EQ(slot, req[1].slot);
    /* stale in-flight slot is not worth waiting for */
    ra_invalidate(&ra, 1, req[1].lsn, 1);
    CHECK_EQ(ra_probe(&ra, 1, req[1].lsn, 4, &slot), RA_MISS);
    /* probe neither copies nor counts */
    CHECK_EQ(ra.st.hits, 0);
    /* abort: slot freed, no prefetch stop, counted */
    ra_fill_abort(&ra, &req[1]);
    CHECK_EQ(ra.st.aborts, 1);
    CHECK_EQ(ra.st.fill_fail, 0);
    CHECK_EQ(ra.slot[req[1].slot].state, RA_SLOT_FREE);
    ra_fill_abort(&ra, &req[1]); /* twice: ignored */
    CHECK_EQ(ra.st.aborts, 1);
    for (i = 1; i < k; i++)
        ra_fill_done(&ra, &req[i], 0);
}

static void test_ra_claim(void)
{
    ra_req_t q, next, other;

    setup();
    CHECK_EQ(ra_claim(&ra, 1, 20, 1, 16, &next), 1);
    CHECK_EQ(ra_claim(&ra, 1, 19, 2, 16, &q), 0); /* hits the next busy slot */
    CHECK_EQ(ra_claim(&ra, 1, 22, 1, 16, &q), 0); /* starts in a busy slot */
    CHECK_EQ(ra_claim(&ra, 1, 12, 4, 16, &q), 1);
    CHECK_EQ(q.nsect, 8);
    CHECK_EQ(ra_probe(&ra, 1, 12, 8, NULL), RA_PENDING);
    disk_read(1, 12, 8, ra_fill_begin(&ra, &q));
    ra_fill_done(&ra, &q, 1);
    CHECK_EQ(ra_lookup(&ra, 1, 12, 8, dst), 8);
    CHECK(read_ok(1, 12, 8, dst));
    ra_fill_abort(&ra, &next);
    CHECK_EQ(ra.st.prefetches, 0);

    CHECK_EQ(ra_init(&ra, ring, 2 * 32768, 32768), 0);
    sync_read(1, 0, 8);
    sync_read(1, 8, 8); /* [16, 32) is protected */
    CHECK_EQ(ra_claim(&ra, 2, 0, 8, 32, &other), 1);
    CHECK_EQ(other.nsect, 16);
    CHECK_EQ(ra_claim(&ra, 3, 0, 8, 16, &q), 0); /* protected or filling */
    ra_fill_done(&ra, &other, 1);
    CHECK_EQ(ra_claim(&ra, 3, 0, 8, 16, &q), 1);
    CHECK_EQ(q.slot, other.slot);
    CHECK_EQ(ra_probe(&ra, 1, 16, 16, NULL), RA_HIT);
    ra_fill_abort(&ra, &q);
}

static void test_ra_classify_partial(void)
{
    ra_req_t q;
    uint32_t hole_lsn, hole_n;

    setup();
    CHECK_EQ(ra_claim(&ra, 1, 8, 4, 4, &q), 1);
    ra_fill_done(&ra, &q, 1);
    CHECK_EQ(ra_classify(&ra, 1, 4, 12, NULL, &hole_lsn, &hole_n), RA_MISS); /* two holes */
    CHECK_EQ(ra_claim(&ra, 1, 16, 4, 4, &q), 1);
    CHECK_EQ(ra_classify(&ra, 1, 8, 12, NULL, &hole_lsn, &hole_n), RA_MISS); /* hole + filling */
    CHECK_EQ(ra_classify(&ra, 1, 12, 8, NULL, &hole_lsn, &hole_n), RA_MISS); /* no valid sectors */
    ra_fill_done(&ra, &q, 1);
    CHECK_EQ(ra_classify(&ra, 1, 8, 12, NULL, &hole_lsn, &hole_n), RA_PARTIAL);
    CHECK_EQ(hole_lsn, 12);
    CHECK_EQ(hole_n, 4);
}

/* Refill tops up a starting window that a small max_out left short. */
static void test_ra_window_refill(void)
{
    ra_req_t req[8];
    int i;

    setup(); /* 8 slots of 16 sectors */
    CHECK_EQ(ra.ahead_sect, 7 * 16);
    sync_read(1, 0, 8);
    CHECK_EQ(ra_on_read(&ra, 1, 8, 8, req, 1), 1);
    CHECK_EQ(ra_refill(&ra, req + 1, 7), 1);
    for (i = 0; i < 2; i++) {
        CHECK(ra_fill_begin(&ra, &req[i]) != NULL);
        ra_fill_done(&ra, &req[i], 1);
    }
    CHECK_EQ(ra_refill(&ra, req, 8), 0);
    CHECK_EQ(ra_probe(&ra, 1, 16, 32, NULL), RA_HIT);
    CHECK_EQ(ra_probe(&ra, 1, 48, 1, NULL), RA_MISS);
}

static void test_ra_set_win_start(void)
{
    ra_stream_t *st = &ra.stream[0];

    setup();
    CHECK_EQ(ra.win_start, RA_WIN_START);
    sync_read(1, 0, 8);
    sync_read(1, 8, 8);
    sync_read(1, 16, 8);
    CHECK_EQ(st->win_read, 8);
    ra_set_win_start(&ra, 4);
    CHECK_EQ(st->win, 4);
    CHECK_EQ(st->win_read, 0);
    sync_read(1, 24, 8);
    ra_set_win_start(&ra, 0);
    CHECK_EQ(ra.win_start, RA_WIN_START);
    CHECK_EQ(st->win, 4);
    CHECK_EQ(st->win_read, 8);
    ra_set_win_start(&ra, 100);
    CHECK_EQ(ra.win_start, ra.nslots - 1);
    CHECK_EQ(st->win, 7);

    CHECK_EQ(ra_init(&ra, ring, 32768, 32768), 0);
    ra_set_win_start(&ra, 4);
    CHECK_EQ(ra.win_start, 1);
    CHECK_EQ(ra_init(&ra, NULL, 0, 32768), -1);
    ra_set_win_start(&ra, 4);
    CHECK_EQ(ra.win_start, 0);
}

static void window_widen_reset(uint32_t start)
{
    ra_req_t req[8];
    uint32_t i;
    ra_stream_t *st = &ra.stream[0];

    setup();
    ra_set_win_start(&ra, start);
    for (i = 0; i < 2 + start * 2; i++) {
        sync_read(1, i * 8, 8);
        if (i < 1 + start * 2)
            CHECK_EQ(st->win, start);
    }
    CHECK_EQ(st->win, start == 2 ? 4 : 7);
    CHECK_EQ(ra_probe(&ra, 1, i * 8, 64, NULL), RA_HIT);
    for (; i < 14; i++)
        sync_read(1, i * 8, 8);
    CHECK_EQ(st->win, 7);

    /* An active peer caps both effective windows at three slots. */
    for (i = 0; i < 6; i++)
        sync_read(2, i * 8, 8);
    CHECK_EQ(ra.stream[1].win, start == 2 ? 3 : start);
    CHECK_EQ(ra_probe(&ra, 2, 48, 48, NULL), RA_HIT);
    CHECK_EQ(ra_probe(&ra, 2, 96, 1, NULL), RA_MISS);

    ra.clock += RA_STREAM_IDLE(ra.nslots) + 1;
    CHECK_EQ(ra_refill(&ra, req, 8), 0);
    sync_read(1, 112, 8);
    CHECK_EQ(st->win, start);
    CHECK_EQ(st->win_read, 0);

    /* A replacement also starts over. */
    setup();
    ra_set_win_start(&ra, start);
    for (i = 0; i < 14; i++)
        sync_read(1, i * 8, 8);
    CHECK_EQ(st->win, 7);
    for (i = 0; i < RA_MAX_STREAMS; i++)
        sync_read(2, 100 + i * 16, 1);
    CHECK_EQ(st->fid, 2);
    CHECK_EQ(st->run, 1);
    CHECK_EQ(st->win, start);
}

static void test_ra_window_widen_reset(void)
{
    window_widen_reset(RA_WIN_START);
    window_widen_reset(4);
}

/* Fix round 1: refill tops up only the most recently read stream. */
static void test_ra_refill_newest(void)
{
    ra_req_t req[16];
    int k, i;
    setup();
    CHECK_EQ(ra_lookup(&ra, 1, 0, 8, dst), 0);
    CHECK_EQ(ra_on_read(&ra, 1, 0, 8, req, 0), 0);
    CHECK_EQ(ra_on_read(&ra, 1, 8, 8, req, 0), 0); /* stream 1 live, window empty */
    CHECK_EQ(ra_on_read(&ra, 2, 0, 8, req, 0), 0);
    CHECK_EQ(ra_on_read(&ra, 2, 8, 8, req, 0), 0); /* stream 2 newer */
    k = ra_refill(&ra, req, 16);
    CHECK(k > 0);
    for (i = 0; i < k; i++) {
        CHECK_EQ(req[i].fid, 2);
        CHECK(ra_fill_begin(&ra, &req[i]) != NULL);
        ra_fill_done(&ra, &req[i], 1);
    }
    CHECK_EQ(ra_on_read(&ra, 1, 16, 8, req, 0), 0); /* stream 1 read again: now newest */
    k = ra_refill(&ra, req, 16);
    for (i = 0; i < k; i++)
        CHECK_EQ(req[i].fid, 1);
}

int main(void)
{
    RUN(test_ra_init);
    RUN(test_ra_sequential);
    RUN(test_ra_sequential_unaligned);
    RUN(test_ra_two_streams);
    RUN(test_ra_partial_miss);
    RUN(test_ra_invalidate);
    RUN(test_ra_filling_and_fail);
    RUN(test_ra_reference_10k);
    RUN(test_ra_probe_pending);
    RUN(test_ra_claim);
    RUN(test_ra_classify_partial);
    RUN(test_ra_window_refill);
    RUN(test_ra_set_win_start);
    RUN(test_ra_window_widen_reset);
    RUN(test_ra_refill_newest);
    return DONE("test_ra");
}
