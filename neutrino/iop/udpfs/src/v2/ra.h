/*
 * Read-ahead cache: a ring of fixed-size slots in caller-provided memory,
 * filled by prefetches for detected sequential streams. Sector = 2048 B.
 * No allocation, no IOP headers, no division except in ra_init and
 * stream_ahead (a few per prefetch).
 *
 * Caller protocol (one read of fid/lsn/nsect into dst):
 *   n = ra_lookup(ra, fid, lsn, nsect, dst);   // nsect on full hit, else 0
 *   if (n == 0) ... read directly into dst ...
 *   k = ra_on_read(ra, fid, lsn, nsect, req, max);  // after every read
 *   for each req[i]:
 *     buf = ra_fill_begin(ra, &req[i]);   // slot memory, req[i].nsect sectors
 *     ... issue async read of req[i].fid/lsn/nsect into buf ...
 *     (if it cannot be issued: ra_fill_done(ra, &req[i], 0))
 *   on completion: ra_fill_done(ra, &req[i], ok);  // ok: all sectors read
 *
 * A request returned by ra_on_read owns its slot until ra_fill_done; the
 * caller must call ra_fill_done exactly once per request. A short read
 * (end of file) must be reported as ok = 0.
 *
 * Writes: call ra_invalidate for the written range when the write's reply
 * arrives (required) and also when it is issued (recommended). At reply
 * time every fill begun earlier may have read pre-write data, because the
 * server may run a read before a write sent earlier whose packets were
 * lost: VALID slots are freed, FILLING ones are marked stale and dropped
 * by ra_fill_done. Fills begun after the reply always see the write. The
 * issue-time call only stops lookups from serving pre-write data while
 * the write is outstanding. Invalidate the whole file (lsn 0, nsect
 * 0xFFFFFFFF) when a handle (fid) is closed or reopened: fids are reused.
 *
 * Fill buffer lifetime: call ra_fill_done only once the transport can no
 * longer write into the slot buffer, i.e. the reply has completed, or the
 * posted reply buffer has been cancelled/unposted (failed, cancelled,
 * timed-out request, lost session). Calling it earlier frees the slot for
 * reuse while late or retransmitted DATA could still land in it.
 *
 * Execution context: thread context only. Never call ra from _ist or
 * interrupt context; an RX completion must defer ra_fill_done to a thread.
 * Not thread-safe: the caller serializes all calls (one thread, or a
 * lock). If a lock is used it is held across the ra_lookup memcpy (up to
 * nsect*2048 bytes), which matters for priority inversion between the
 * threads that share it (e.g. priorities 6, 7, 8): keep lookups short or
 * copy outside the lock.
 *
 * A whole-file invalidate (nsect 0xFFFFFFFF) also forgets the fid's
 * stream state.
 *
 * Pipelined callers (Task 11): ra_probe tells a demand read whether its
 * range is already in flight (RA_PENDING: wait for that fill instead of
 * fetching it twice). ra_refill tops up the windows of live streams after
 * fills complete (requests that ra_on_read could not issue because the
 * caller passed a small max_out; only the newest stream, so one abandoned
 * by a seek is not topped up). ra_fill_abort releases a request that
 * was never sent (no transport buffer free) without the end-of-file stop
 * that ra_fill_done(.., 0) applies.
 *
 * Window: a live stream (read within the last RA_STREAM_IDLE(n) clock
 * ticks, run >= 2) keeps (nslots - 1) / (live streams) slots ahead of its
 * read position (at least one): one stream gets nearly the whole ring,
 * two interleaved streams split it. A stream idle longer than that no
 * longer protects its slots or takes a share.
 */
#ifndef UDPFS_V2_RA_H
#define UDPFS_V2_RA_H

#include <stdint.h>

#define RA_SECTOR_SIZE  2048u
#define RA_SECTOR_SHIFT 11

/* Fixed (no -D override) so struct ra has one layout in every TU. */
#define RA_MAX_SLOTS 32
#define RA_MAX_STREAMS 4
/* Clock ticks after which a stream that was not read stops being live. */
#define RA_STREAM_IDLE(nslots) (64u + 16u * (nslots))
#define RA_MAX_SLOT_BYTES (1024u * 1024u)

typedef struct
{
    uint32_t fid, lsn, nsect;
    int slot;
} ra_req_t;

#define RA_SLOT_FREE    0
#define RA_SLOT_FILLING 1 /* owned by a request; never returned by lookup */
#define RA_SLOT_VALID   2

typedef struct
{
    uint32_t fid, lsn;        /* cached range */
    uint32_t stamp;           /* LRU clock; 0 = consumed (evict first) */
    uint16_t nsect;           /* <= slot_sect <= RA_MAX_SLOT_BYTES / 2048 = 512 */
    uint8_t state;            /* RA_SLOT_* */
    uint8_t stale;            /* filling slot was invalidated */
} ra_slot_t;

typedef struct
{
    uint32_t fid;
    uint32_t next_lsn; /* lsn the next sequential read would start at */
    uint32_t pf_limit; /* no prefetch at/after this lsn (failed fill) */
    uint32_t stamp;    /* LRU clock for stream replacement */
    uint16_t run;      /* consecutive sequential reads */
    uint8_t used;
} ra_stream_t;

typedef struct
{
    uint32_t hits, misses, prefetches, fill_fail, stale_drop, evictions, aborts;
} ra_stats_t;

struct ra
{
    uint8_t *mem;
    uint32_t slot_bytes;
    uint32_t slot_sect;
    uint32_t ahead_sect; /* prefetch depth of a single live stream */
    uint32_t nslots;     /* 0 = disabled */
    uint32_t clock;
    ra_slot_t slot[RA_MAX_SLOTS];
    ra_stream_t stream[RA_MAX_STREAMS];
    ra_stats_t st;
};
typedef struct ra ra_t;

/*
 * Use bytes of mem as slots of slot_bytes (a multiple of 2048, at most
 * 1 MiB); at most RA_MAX_SLOTS slots. Returns 0 (ra->nslots >= 1) or -1
 * with the cache disabled (all calls become no-ops / misses).
 */
int ra_init(ra_t *ra, void *mem, uint32_t bytes, uint32_t slot_bytes);

/* Copy nsect sectors into dst and return nsect if every sector is in
 * filled slots of fid; otherwise copy nothing and return 0. */
uint32_t ra_lookup(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect, void *dst);

/* Feed one completed-or-served read to the stream detector. Returns the
 * number of prefetch requests written to out (0..max_out). */
int ra_on_read(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect, ra_req_t *out, int max_out);

/* Slot memory for req (req->nsect sectors), or NULL if req is not a
 * pending fill. */
void *ra_fill_begin(ra_t *ra, const ra_req_t *req);

/* Fill finished: ok != 0 makes the slot visible to lookups unless it was
 * invalidated meanwhile; ok == 0 frees it. */
void ra_fill_done(ra_t *ra, const ra_req_t *req, int ok);

#define RA_HIT     1
#define RA_PENDING 2
#define RA_MISS    0
/* Without copying or counting: RA_HIT if every sector of the range is in
 * VALID slots of fid, RA_PENDING if every sector is in VALID or in-flight
 * (FILLING, not invalidated) slots and at least one is in flight (*slot =
 * the in-flight slot covering the lowest such sector), else RA_MISS. */
int ra_probe(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect, int *slot);

/* Top up the window of the most recently read live stream (as ra_on_read
 * would, without a read). Returns the number of requests written to out
 * (0..max_out). */
int ra_refill(ra_t *ra, ra_req_t *out, int max_out);

/* req was never issued: free its slot (no prefetch stop, not a failure). */
void ra_fill_abort(ra_t *ra, const ra_req_t *req);

/* Drop every cached sector of fid in [lsn, lsn+nsect) (saturating);
 * nsect 0xFFFFFFFF also clears fid's stream state. */
void ra_invalidate(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect);

#endif
