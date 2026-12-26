/*
 * fhi read path: demand reads through the read-ahead ring with
 * pipelined prefetches. Pure C, no IOP headers: the IOP glue
 * (udpfs_fhi.c) and the host harness (tests/integration) inject the
 * transport, the lock and the prefetch-thread wake-ups through rp_ops_t,
 * so both run exactly this code.
 *
 * Units: rp_read/rp_write take 512-byte sectors (the fhi interface).
 * Reads that are whole 2048-byte sectors (sector and count multiples of 4,
 * which is every cdvdman read) use cached sectors and fetch any single
 * hole. Small misses can fill a slot through the demand thread. Other
 * reads go directly to the caller buffer.
 *
 * Threads:
 *   - demand: rp_read / rp_write (cdvdman prio 8, mcemu, ...).
 *   - worker: rp_worker_step in a loop (the prefetch thread, prio 7).
 * All ra calls happen with ops.lock held (ra is not thread-safe). The lock
 * is never held across a network wait. The worker owns prefetch fills
 * and the initiating demand thread owns its read-through fill. Each
 * owner collects its own reply and completes its fill only after the
 * transport releases the buffer. Read-through fills stay out of fill[].
 * A demand read whose range is in flight (RA_PENDING) waits for the
 * fill-completed signal (fill_gen / ops.fill_wait). Every worker step
 * either blocks or makes progress by issuing or completing a fill.
 */
#ifndef UDPFS_V2_RAPATH_H
#define UDPFS_V2_RAPATH_H

#include <stdint.h>
#include "ra.h"

/* ops.wait results besides a reply length >= 0. */
#define RP_ETIMEDOUT (-1001) /* timeout_ms elapsed, request still posted */
#define RP_EGONE     (-1002) /* id unknown to the transport (nothing writes its buffers) */
/* rp_read results. */
#define RP_ERLIM     (-1003) /* read gave up after rlim */
#define RP_EIO       (-1004) /* bad reply / transport error */
#define RP_ENOBUF    (-1005) /* ops.post: no request slot within wait_ms */
#define RP_WAIT_FOREVER 0xFFFFFFFFu /* ops.post wait_ms: until a slot frees */
#define RP_FILL_SLICE_MS 50u        /* longest single ops.fill_wait */

typedef struct
{
    void *ctx;
    /* Transport (non-mutating requests).
     * post: reply data into buf (cap bytes), reply app header into rhdr.
     *   Returns 0 and *id, RP_ENOBUF when every request slot stayed busy
     *   for wait_ms (0 = do not wait), or < 0.
     * send: request header only (no data). Returns 0 or < 0.
     * wait: blocks for the reply of id up to timeout_ms (0 = forever).
     *   Returns the reply length >= 0 (*rhl = header bytes), RP_ETIMEDOUT,
     *   RP_EGONE, or another error < 0 (request finished with an error,
     *   e.g. session lost). Any result but RP_ETIMEDOUT releases the buffers.
     * cancel: abandon id. On return nothing writes into its buffers any more. */
    int (*post)(void *ctx, void *buf, uint32_t cap, void *rhdr, uint32_t rhcap, uint32_t *id,
                uint32_t wait_ms);
    int (*send)(void *ctx, uint32_t id, const void *hdr, uint32_t hlen);
    int (*wait)(void *ctx, uint32_t id, uint32_t timeout_ms, uint32_t *rhl);
    int (*cancel)(void *ctx, uint32_t id);
    /* Mutating block write (R13, never gives up): 512-byte sectors.
     * Returns sectors written or < 0. */
    int (*bwrite)(void *ctx, int32_t handle, uint32_t sector, const void *buf, uint32_t count);
    /* Fill-completed signal. fill_signal: called with the lock held right
     * after *gen was incremented. fill_wait: returns 0 once *gen != seen,
     * RP_ETIMEDOUT after timeout_ms (> 0, at most RP_FILL_SLICE_MS). It must
     * check *gen after arming its wake-up. A wake missed with several
     * waiters costs at most one slice (the caller re-checks). */
    void (*fill_signal)(void *ctx);
    int (*fill_wait)(void *ctx, const volatile uint32_t *gen, uint32_t seen, uint32_t timeout_ms);
    /* Optional: file size of server handle fid in 2048-byte sectors
     * (rounded up), 0 = unknown. With a known size, prefetch skips starts
     * at or past EOF and read-through clips its fill to EOF. */
    uint32_t (*file_sect)(void *ctx, uint32_t fid);
    /* Optional smoothed RTT in microseconds, 0 = unknown. Called without the lock. */
    uint32_t (*srtt_us)(void *ctx);
    /* Sleeping lock around engine state (IOP: semaphore). */
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    /* Worker wake-up: idle blocks until kick (may return early). */
    void (*kick)(void *ctx);
    void (*idle)(void *ctx);
    uint32_t (*now_ms)(void *ctx);
    /* Optional test hook: ring memory [buf, buf+len) becomes writable by
     * the transport (armed = 1, before post) or must no longer be written
     * (armed = 0, right before ra_fill_done/ra_fill_abort). */
    void (*fill_mark)(void *ctx, const void *buf, uint32_t len, int armed);
} rp_ops_t;

typedef struct
{
    uint32_t reads, ring_reads;   /* demand reads, and the whole-2048 ones */
    uint32_t hits;                /* served from the ring at once */
    uint32_t pending_hits;        /* served from the ring after waiting for a fill */
    uint32_t pending_waits;       /* wait slices on in-flight fills */
    uint32_t misses;              /* demand reads that needed a server fetch */
    uint32_t rthru, partial;      /* read-throughs served and partial hits (can overlap) */
    uint32_t stalls, stall_max_ms; /* reads that waited for a fill and longest total fill wait */
    uint32_t direct;              /* demand reads using the direct path */
    uint32_t pf_issued, pf_ok, pf_short, pf_fail, pf_nobuf; /* short: past end of file */
    uint32_t pf_clipped;          /* not sent: past the known file size */
    uint32_t rlim_fail, errors, writes;
    uint32_t worker_gone;         /* fills whose id the transport no longer knew */
    uint32_t direct_slot_waits;   /* demand posts that had to wait for a slot */
    uint32_t max_wait_ms;         /* longest demand read */
    uint32_t rd_kb;               /* KiB returned by successful demand reads */
    uint32_t pf_sum;              /* fills whose reply carried a checksum */
    uint32_t pf_badsum;           /* of those, fills dropped for a wrong checksum */
} rp_stats_t;

/* In flight for ra slot i (rp_t.fill[i]). Its range is that slot's
 * fid/lsn/nsect, fixed while the slot is FILLING. */
typedef struct
{
    uint32_t id, order;
    uint8_t used;
    uint8_t res[8] __attribute__((aligned(4))); /* RESULT_REPLY header */
} rp_fill_t;

#define RP_TARGET_BPUS  5u          /* target bytes per microsecond (5 MB/s) */
#define RP_DIRECT_DEPTH 2           /* base direct read depth */
#define RP_DIRECT_MAX   6           /* most direct reads in flight */
#define RP_MUT_SLOTS    1           /* one mutating request (R13) */
#define RP_ZOMBIE_SLACK 2           /* slots left for zombies (requests awaiting ACKs) */
/* Prefetch requests in flight at most, for a transport of n slots. */
#define RP_PF_MAX(n) ((n) - RP_DIRECT_DEPTH - RP_MUT_SLOTS - RP_ZOMBIE_SLACK)
#define RP_DIRECT_CHUNK (64u * 1024u) /* direct read request size */

/*
 * Fill checksum. Prefetch and read-through BREADs set RP_BREAD_WANT_SUM
 * in the request's reserved byte (offset 1). A server that supports it
 * returns rp_sum24(data) in the RESULT_REPLY's three reserved bytes
 * (offsets 1..3, little-endian). Zero means no checksum. The fill owner
 * verifies the checksum before the slot becomes visible. A bad checksum
 * drops the fill. Prefetch and read-through stop for the session once at
 * least RP_BADSUM_MIN fills have failed and they are more than 1 in
 * RP_BADSUM_RATIO of the checked fills.
 */
#define RP_BREAD_WANT_SUM 0x01
#define RP_BADSUM_MIN     4u
#define RP_BADSUM_RATIO   16u
/* Sum of len bytes at buf (4-aligned). A tail of len % 4 bytes counts as a
 * zero-padded word. Word-wise Fletcher folded to 24 bits, never 0. */
uint32_t rp_sum24(const void *buf, uint32_t len);

typedef struct
{
    rp_ops_t ops;
    ra_t ra;
    rp_fill_t fill[RA_MAX_SLOTS]; /* by ra slot */
    uint32_t nfill, order;
    volatile uint32_t fill_gen; /* ++ on every fill completion (lock held) */
    uint32_t slot_waiters;      /* direct reads waiting for a slot, writes in progress:
                                 * no new prefetches meanwhile */
    uint32_t pf_max;  /* prefetch requests in flight at most */
    uint32_t ddepth;  /* current direct read depth */
    uint32_t dres;    /* slots reserved by direct reads in progress */
    uint32_t win_ovr, depth_ovr; /* overrides, 0 = from RTT */
    uint32_t srtt_us; /* last RTT applied */
    uint8_t pf_off;   /* too many bad checksums, or no prefetch thread: stop prefetch and read-through */
    uint32_t rlim_ms; /* read limit, 0 = none */
    rp_stats_t st;
} rp_t;

/*
 * ring/ring_bytes: read-ahead memory (NULL or too small = ring off, every
 * read direct). slot_bytes: ra slot = prefetch request size. pf_max:
 * transport requests prefetch may hold (leave room for demand reads and
 * one write). rlim_s: read limit in seconds (0 = none).
 */
void rp_init(rp_t *rp, const rp_ops_t *ops, void *ring, uint32_t ring_bytes, uint32_t slot_bytes,
             uint32_t pf_max, uint32_t rlim_s);

/* Requests needed at the target rate when a read costs two round trips. */
uint32_t rp_inflight_for_rtt(uint32_t srtt_us, uint32_t req_bytes);

/* Apply after rp_init. Zero selects automatic tuning for that setting. */
void rp_set_overrides(rp_t *rp, uint32_t win, uint32_t depth);

/* count 512-byte sectors of server handle at sector into buf. Returns
 * count, a short count at end of file, or < 0. */
int rp_read(rp_t *rp, int32_t handle, uint32_t sector, void *buf, uint32_t count);

/* Write through ops.bwrite. Invalidates the range at issue and at reply. */
int rp_write(rp_t *rp, int32_t handle, uint32_t sector, const void *buf, uint32_t count);

/* Forget everything cached for handle (open/close/reopen). */
void rp_invalidate_file(rp_t *rp, int32_t handle);

/* One iteration of the prefetch thread: collect the oldest fill (waiting
 * at most wait_ms) and top up the newest stream's window. With nothing in
 * flight and nothing to issue it idles (ops.idle). Every call blocks, or
 * issues or completes a fill. */
void rp_worker_step(rp_t *rp, uint32_t wait_ms);

/* Prefetch fills in flight (tests only, not in IOP builds). */
uint32_t rp_inflight(rp_t *rp);

#endif
