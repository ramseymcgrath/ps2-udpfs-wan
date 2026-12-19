/*
 * fhi read path: demand reads through the read-ahead ring with pipelined
 * prefetches. See rapath.h for the threading rules.
 *
 * Demand read of whole 2048-byte sectors:
 *   1. Classify and copy cached data under the lock. Wait for the fill
 *      signal if the whole range is covered but some data is in flight.
 *      Fetch a single uncovered range by read-through or direct BREAD.
 *   2. ra_on_read feeds the stream detector and issues the new prefetches
 *      at once (post + send are non-blocking), at most pf_max in flight so
 *      demand reads and the one mutating request always find a transport
 *      slot ("demand jumps the queue": prefetch never takes the last
 *      slots, and a demand read never waits behind prefetch issuing).
 * The worker (prefetch thread) is the only collector of prefetch replies:
 * it waits on the oldest fill, completes it (also when the transport says
 * the id is gone or failed: no buffer is owned any more), signals
 * fill_gen and tops the newest stream's window up (ra_refill).
 * Prefetch gives up if no transport slot is free. Demand reads wait for
 * one within the read limit.
 *
 * Read limit: a demand read gives up after rlim_ms (RP_ERLIM); its own
 * transport requests are cancelled, in-flight prefetches stay with the
 * worker. Writes never give up (ops.bwrite).
 */
#include <string.h>
#include "rapath.h"

#define MSG_BREAD_REQ     0x28
#define MSG_RESULT_REPLY  0x26
#define WAIT_SLICE_MS     10000u /* longest single ops.wait */
#define ISSUE_MAX         8      /* prefetch requests issued per call */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t rp_sum24(const void *buf, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t a = 0, b = 0, w, v, n = len >> 2;
    /* Little-endian words (IOP, and every host the tests run on). */
    for (; n >= 4; n -= 4, p += 16) {
        uint32_t w4[4];
        memcpy(w4, p, 16);
        a += w4[0];
        b += a;
        a += w4[1];
        b += a;
        a += w4[2];
        b += a;
        a += w4[3];
        b += a;
    }
    for (; n; n--, p += 4) {
        memcpy(&w, p, 4);
        a += w;
        b += a;
    }
    if (len & 3) {
        w = 0;
        memcpy(&w, p, len & 3);
        a += w;
        b += a;
    }
    v = a ^ b;
    v = (v ^ (v >> 24)) & 0xFFFFFFu;
    return v ? v : 0xFFFFFFu;
}

static void bread_hdr(uint8_t *h, int32_t handle, uint32_t sector, uint32_t count)
{
    memset(h, 0, 16);
    h[0] = MSG_BREAD_REQ;
    h[2] = (uint8_t)count;
    h[3] = (uint8_t)(count >> 8);
    put32(h + 4, (uint32_t)handle);
    put32(h + 8, sector);
}

/* A BREAD reply of r data bytes with header res (rhl bytes): its result,
 * or RP_EIO if malformed. */
static int reply_result(const uint8_t *res, uint32_t rhl, int r)
{
    if (r < 0)
        return r;
    if (rhl < 8 || res[0] != MSG_RESULT_REPLY)
        return RP_EIO;
    if ((int32_t)get32(res + 4) < 0)
        return (int32_t)get32(res + 4);
    if ((int32_t)get32(res + 4) != r)
        return RP_EIO;
    return r;
}

/* The request of fill f, from its ra slot (FILLING while f is in flight:
 * only ra_fill_done/ra_fill_abort of this request change it). */
static ra_req_t fill_req(const rp_t *rp, const rp_fill_t *f)
{
    ra_req_t q;
    q.slot = (int)(f - rp->fill);
    q.fid = rp->ra.slot[q.slot].fid;
    q.lsn = rp->ra.slot[q.slot].lsn;
    q.nsect = rp->ra.slot[q.slot].nsect;
    return q;
}

static void mark(rp_t *rp, const void *buf, uint32_t len, int armed)
{
    if (rp->ops.fill_mark)
        rp->ops.fill_mark(rp->ops.ctx, buf, len, armed);
}

/* Only inspect a successful reply with data in the slot buffer. */
static int fill_checksum(const uint8_t *res, const void *buf, uint32_t len)
{
    uint32_t sum = get32(res) >> 8;
    if (sum == 0)
        return 0;
    return rp_sum24(buf, len) == sum ? 1 : -1;
}

/* Lock held. A checked fill contributes to the shared back-off threshold. */
static void account_checksum(rp_t *rp, int sum)
{
    if (sum)
        rp->st.pf_sum++;
    if (sum < 0) {
        rp->st.pf_badsum++;
        if (rp->st.pf_badsum >= RP_BADSUM_MIN && rp->st.pf_badsum * RP_BADSUM_RATIO > rp->st.pf_sum)
            rp->pf_off = 1;
    }
}

static void signal_fill(rp_t *rp)
{
    rp->fill_gen++;
    rp->ops.fill_signal(rp->ops.ctx);
}

void rp_init(rp_t *rp, const rp_ops_t *ops, void *ring, uint32_t ring_bytes, uint32_t slot_bytes,
             uint32_t pf_max, uint32_t rlim_s)
{
    memset(rp, 0, sizeof(*rp));
    rp->ops = *ops;
    rp->ddepth = RP_DIRECT_DEPTH;
    rp->pf_max = pf_max > RA_MAX_SLOTS ? RA_MAX_SLOTS : pf_max;
    rp->rlim_ms = rlim_s * 1000u;
    if (ring != NULL && ring_bytes != 0)
        ra_init(&rp->ra, ring, ring_bytes, slot_bytes); /* nslots 0 on failure */
    if (rp->ra.nslots < 2)
        rp->ra.nslots = 0; /* one slot cannot run ahead of the reader */
    else if (rp->pf_max > rp->ra.nslots - 1)
        rp->pf_max = rp->ra.nslots - 1; /* the window is nslots - 1 slots */
}

/* The 2026-12-12 tunnel test gave 5.19 MB/s with 8 x 64 KiB at 50 ms RTT.
 * A single read took about two round trips. Round up to whole requests. */
uint32_t rp_inflight_for_rtt(uint32_t srtt_us, uint32_t req_bytes)
{
    uint32_t bytes;
    if (!req_bytes || !srtt_us)
        return 0;
    if (srtt_us > 4000000u)
        srtt_us = 4000000u;
    bytes = 2u * srtt_us * RP_TARGET_BPUS;
    return 1u + (bytes - 1u) / req_bytes;
}

/* Lock held. Leave at least half the prefetch requests for the worker. */
static void tune(rp_t *rp, uint32_t srtt_us)
{
    uint32_t win = rp_inflight_for_rtt(srtt_us, rp->ra.slot_bytes);
    uint32_t depth = rp_inflight_for_rtt(srtt_us, RP_DIRECT_CHUNK);
    uint32_t limit = RP_DIRECT_DEPTH + rp->pf_max / 2;

    rp->srtt_us = srtt_us;
    if (win < RA_WIN_START)
        win = RA_WIN_START;
    ra_set_win_start(&rp->ra, rp->win_ovr ? rp->win_ovr : win);
    if (depth < RP_DIRECT_DEPTH)
        depth = RP_DIRECT_DEPTH;
    if (rp->depth_ovr)
        depth = rp->depth_ovr;
    if (depth > RP_DIRECT_MAX)
        depth = RP_DIRECT_MAX;
    rp->ddepth = depth < limit ? depth : limit;
}

void rp_set_overrides(rp_t *rp, uint32_t win, uint32_t depth)
{
    rp->ops.lock(rp->ops.ctx);
    rp->win_ovr = win;
    rp->depth_ovr = depth;
    tune(rp, rp->srtt_us);
    rp->ops.unlock(rp->ops.ctx);
}

/* Lock held. The transport has released the prefetch buffer. */
static void fill_complete(rp_t *rp, rp_fill_t *f, int r, int sum)
{
    ra_req_t q = fill_req(rp, f);
    uint32_t want = q.nsect * RA_SECTOR_SIZE;
    int ok = r == (int)want;

    mark(rp, ra_fill_begin(&rp->ra, &q), want, 0);
    account_checksum(rp, sum);
    if (sum < 0) {
        /* Retry the range without the prefetch end-of-file stop. */
        ra_fill_abort(&rp->ra, &q);
    } else {
        ra_fill_done(&rp->ra, &q, ok);
        if (ok)
            rp->st.pf_ok++;
        else if (r >= 0)
            rp->st.pf_short++;
        else
            rp->st.pf_fail++;
    }
    f->used = 0;
    rp->nfill--;
    signal_fill(rp);
}

/* Lock held. Issue k requests from ra; returns the number issued. A
 * request that cannot be issued, and every one after it, is aborted. */
static int issue_all(rp_t *rp, ra_req_t *req, int k)
{
    int i, n = 0;
    for (i = 0; i < k; i++) {
        rp_fill_t *f = &rp->fill[req[i].slot];
        uint8_t hdr[16];
        uint32_t len = req[i].nsect * RA_SECTOR_SIZE;
        uint32_t fsect = rp->ops.file_sect ? rp->ops.file_sect(rp->ops.ctx, req[i].fid) : 0;
        uint8_t *buf = (uint8_t *)ra_fill_begin(&rp->ra, &req[i]);
        if (buf == NULL || f->used)
            break;
        if (fsect && req[i].lsn >= fsect) {
            /* Past end of file: never sent. The failed fill stops this
             * stream's prefetch here (ra pf_limit). */
            ra_fill_done(&rp->ra, &req[i], 0);
            rp->st.pf_clipped++;
            continue;
        }
        mark(rp, buf, len, 1);
        if (rp->ops.post(rp->ops.ctx, buf, len, f->res, sizeof(f->res), &f->id, 0) != 0) {
            mark(rp, buf, len, 0);
            break;
        }
        bread_hdr(hdr, (int32_t)req[i].fid, req[i].lsn << 2, req[i].nsect << 2);
        hdr[1] = RP_BREAD_WANT_SUM;
        if (rp->ops.send(rp->ops.ctx, f->id, hdr, sizeof(hdr)) != 0) {
            rp->ops.cancel(rp->ops.ctx, f->id);
            mark(rp, buf, len, 0);
            break;
        }
        f->used = 1;
        f->order = rp->order++;
        rp->nfill++;
        rp->st.pf_issued++;
        n++;
    }
    for (; i < k; i++) {
        rp->st.pf_nobuf++;
        ra_fill_abort(&rp->ra, &req[i]);
    }
    return n;
}

static int budget(const rp_t *rp)
{
    uint32_t limit = rp->pf_max, b;
    /* Direct reads deeper than the base depth borrow prefetch slots, but
     * only while they run. */
    if (rp->dres > RP_DIRECT_DEPTH) {
        uint32_t held = rp->dres - RP_DIRECT_DEPTH;
        limit = limit > held ? limit - held : 0;
    }
    b = rp->nfill < limit ? limit - rp->nfill : 0;
    if (rp->slot_waiters)
        return 0; /* a demand read waits for a transport slot: it goes first */
    if (rp->pf_off)
        return 0; /* read-ahead gave up on bad checksums */
    return b > ISSUE_MAX ? ISSUE_MAX : (int)b;
}

/* Lock held: feed a served read to the detector, issue its prefetches. */
static int after_read(rp_t *rp, uint32_t fid, uint32_t lsn, uint32_t nsect)
{
    ra_req_t req[ISSUE_MAX];
    int k = ra_on_read(&rp->ra, fid, lsn, nsect, req, budget(rp));
    return k > 0 ? issue_all(rp, req, k) : 0;
}

/* Lock held: top up the newest live stream's window. */
static int refill(rp_t *rp)
{
    ra_req_t req[ISSUE_MAX];
    int k = ra_refill(&rp->ra, req, budget(rp));
    return k > 0 ? issue_all(rp, req, k) : 0;
}

/* Time left of the read limit started at t0: RP_WAIT_FOREVER without a
 * limit, 0 when it is used up. */
static uint32_t remaining(rp_t *rp, uint32_t t0)
{
    uint32_t el;
    if (!rp->rlim_ms)
        return RP_WAIT_FOREVER;
    el = rp->ops.now_ms(rp->ops.ctx) - t0;
    return el >= rp->rlim_ms ? 0 : rp->rlim_ms - el;
}

static uint32_t slice_of(uint32_t left)
{
    return left < WAIT_SLICE_MS ? left : WAIT_SLICE_MS;
}

/* Wait for a demand request's reply within the read limit (lock not held). */
static int wait_rlim(rp_t *rp, uint32_t id, uint32_t t0, uint32_t *rhl)
{
    for (;;) {
        uint32_t left = remaining(rp, t0);
        int r;
        if (left == 0)
            return RP_ETIMEDOUT;
        r = rp->ops.wait(rp->ops.ctx, id, slice_of(left), rhl);
        if (r != RP_ETIMEDOUT)
            return r;
    }
}

/* Post a demand request, waiting for a free transport slot within the read
 * limit: 0, RP_ETIMEDOUT (limit reached), or another error. */
static int post_rlim(rp_t *rp, void *buf, uint32_t cap, void *rhdr, uint32_t rhcap, uint32_t *id, uint32_t t0)
{
    int kick, r = rp->ops.post(rp->ops.ctx, buf, cap, rhdr, rhcap, id, 0);
    if (r != RP_ENOBUF)
        return r;
    rp->ops.lock(rp->ops.ctx);
    rp->st.direct_slot_waits++;
    rp->slot_waiters++; /* no new prefetches until this read has its slot */
    rp->ops.unlock(rp->ops.ctx);
    for (;;) {
        uint32_t left = remaining(rp, t0);
        if (left == 0) {
            r = RP_ETIMEDOUT;
            break;
        }
        r = rp->ops.post(rp->ops.ctx, buf, cap, rhdr, rhcap, id, slice_of(left));
        if (r != RP_ENOBUF)
            break;
    }
    rp->ops.lock(rp->ops.ctx);
    rp->slot_waiters--;
    kick = rp->slot_waiters == 0;
    rp->ops.unlock(rp->ops.ctx);
    if (kick)
        rp->ops.kick(rp->ops.ctx); /* prefetch may top up again */
    return r;
}

/* Lock held on entry and exit: wait (lock released) for the next fill
 * completion. RP_ETIMEDOUT only when the read limit is used up; 0 means
 * probe again (a fill completed, or a wait slice ended). */
static int wait_fill(rp_t *rp, uint32_t t0)
{
    uint32_t seen = rp->fill_gen, left = remaining(rp, t0);
    if (left == 0)
        return RP_ETIMEDOUT;
    rp->ops.unlock(rp->ops.ctx);
    /* Short slices: a waiter can miss a wake with several waiters (see
     * udpfs_fhi.c o_fill_wait), so it re-checks at least every slice. */
    rp->ops.fill_wait(rp->ops.ctx, &rp->fill_gen, seen, left < RP_FILL_SLICE_MS ? left : RP_FILL_SLICE_MS);
    rp->ops.lock(rp->ops.ctx);
    return 0;
}

/*
 * Pipelined BREADs of count 512-byte sectors straight into buf.
 * Lock held on entry, not held on return. The depth is fixed before
 * unlocking so another reader cannot change the queue size mid-read. It
 * only takes slots that prefetch and other direct reads are not using, but
 * the base depth is always allowed. The slots stay reserved (rp->dres)
 * until the read ends, so prefetch can't take them back in the meantime.
 * Returns sectors read (short at end of file) or < 0.
 */
static int direct(rp_t *rp, int32_t handle, uint32_t sector, uint8_t *buf, uint32_t count, uint32_t t0)
{
    struct
    {
        uint32_t id, n;
        uint8_t res[8] __attribute__((aligned(4)));
    } q[RP_DIRECT_MAX];
    const uint32_t chunk = RP_DIRECT_CHUNK / 512u;
    uint32_t depth = rp->ddepth, room = rp->pf_max + RP_DIRECT_DEPTH;
    uint32_t next = 0, done = 0, head = 0, nout = 0;
    int err = 0, eof = 0;

    room = room > rp->nfill + rp->dres ? room - rp->nfill - rp->dres : 0;
    if (depth > room)
        depth = room;
    if (depth < RP_DIRECT_DEPTH)
        depth = RP_DIRECT_DEPTH;
    rp->dres += depth;
    rp->ops.unlock(rp->ops.ctx);
    while (nout || (!err && !eof && next < count)) {
        uint32_t rhl = 0;
        int r;
        while (!err && !eof && nout < depth && next < count) {
            uint32_t k = (head + nout) % depth;
            uint32_t n = count - next < chunk ? count - next : chunk;
            uint8_t hdr[16];
            int pr = post_rlim(rp, buf + next * 512u, n * 512u, q[k].res, sizeof(q[k].res), &q[k].id, t0);
            if (pr != 0) {
                err = pr == RP_ETIMEDOUT ? RP_ERLIM : RP_EIO;
                break;
            }
            bread_hdr(hdr, handle, sector + next, n);
            if (rp->ops.send(rp->ops.ctx, q[k].id, hdr, sizeof(hdr)) != 0) {
                rp->ops.cancel(rp->ops.ctx, q[k].id);
                err = RP_EIO;
                break;
            }
            q[k].n = n;
            next += n;
            nout++;
        }
        if (nout == 0)
            break;
        if (err || eof) {
            rp->ops.cancel(rp->ops.ctx, q[head].id);
        } else {
            r = wait_rlim(rp, q[head].id, t0, &rhl);
            if (r == RP_ETIMEDOUT) {
                rp->ops.cancel(rp->ops.ctx, q[head].id);
                err = RP_ERLIM;
            } else {
                r = reply_result(q[head].res, rhl, r);
                if (r < 0) {
                    err = r;
                } else {
                    done += (uint32_t)r / 512u;
                    if ((uint32_t)r < q[head].n * 512u)
                        eof = 1;
                }
            }
        }
        head = (head + 1) % depth;
        nout--;
    }
    rp->ops.lock(rp->ops.ctx);
    rp->dres -= depth;
    rp->ops.unlock(rp->ops.ctx);
    if (depth > RP_DIRECT_DEPTH)
        rp->ops.kick(rp->ops.ctx); /* prefetch may top up again */
    return err ? err : (int)done;
}

/* Fetch a demand fill into its slot. The transport releases the buffer
 * before returning, including on cancellation. */
static int fetch_fill(rp_t *rp, const ra_req_t *q, void *buf, uint32_t len, uint32_t t0, int *sum)
{
    uint8_t hdr[16], res[8] __attribute__((aligned(4)));
    uint32_t id, rhl = 0;
    int r = post_rlim(rp, buf, len, res, sizeof(res), &id, t0);

    if (r != 0)
        return r == RP_ETIMEDOUT ? RP_ERLIM : RP_EIO;
    bread_hdr(hdr, (int32_t)q->fid, q->lsn << 2, q->nsect << 2);
    hdr[1] = RP_BREAD_WANT_SUM;
    if (rp->ops.send(rp->ops.ctx, id, hdr, sizeof(hdr)) != 0) {
        rp->ops.cancel(rp->ops.ctx, id);
        return RP_EIO;
    }
    r = wait_rlim(rp, id, t0, &rhl);
    if (r == RP_ETIMEDOUT) {
        rp->ops.cancel(rp->ops.ctx, id);
        return RP_ERLIM;
    }
    r = reply_result(res, rhl, r);
    if (r > (int)len)
        return RP_EIO;
    if (r > 0)
        *sum = fill_checksum(res, buf, (uint32_t)r);
    return r;
}

/* Lock held on entry. Only this demand thread owns a claimed fill. */
static int read_miss(rp_t *rp, int32_t handle, uint32_t lsn, uint32_t nsect, uint8_t *dst, uint32_t t0)
{
    uint32_t max_n = rp->ra.slot_sect;
    ra_req_t q;

    rp->st.misses++;
    if (!rp->pf_off && nsect < max_n) {
        uint32_t fsect = rp->ops.file_sect ? rp->ops.file_sect(rp->ops.ctx, (uint32_t)handle) : 0;
        if (fsect)
            max_n = fsect <= lsn ? 0 : fsect - lsn;
        if (ra_claim(&rp->ra, (uint32_t)handle, lsn, nsect, max_n, &q)) {
            uint8_t *buf = ra_fill_begin(&rp->ra, &q);
            uint32_t len = q.nsect * RA_SECTOR_SIZE;
            int r, sum = 0, stale;

            mark(rp, buf, len, 1);
            rp->ops.unlock(rp->ops.ctx);
            r = fetch_fill(rp, &q, buf, len, t0, &sum);
            rp->ops.lock(rp->ops.ctx);
            mark(rp, buf, len, 0);
            account_checksum(rp, sum);
            stale = rp->ra.slot[q.slot].stale;
            if (r == (int)len && sum >= 0)
                ra_fill_done(&rp->ra, &q, 1);
            else
                ra_fill_abort(&rp->ra, &q);
            signal_fill(rp);
            if (r >= 0 && sum >= 0 && !stale) {
                uint32_t sectors = (uint32_t)r / 512u;
                if (sectors > (nsect << 2))
                    sectors = nsect << 2;
                memcpy(dst, buf, sectors * 512u);
                rp->st.rthru++;
                rp->ops.unlock(rp->ops.ctx);
                return (int)sectors;
            }
            if (r < 0) {
                rp->ops.unlock(rp->ops.ctx);
                return r;
            }
            /* A bad checksum or invalidation requires a fresh direct read. */
        }
    }
    rp->st.direct++;
    return direct(rp, handle, lsn << 2, dst, nsect << 2, t0);
}

int rp_read(rp_t *rp, int32_t handle, uint32_t sector, void *buf, uint32_t count)
{
    uint32_t t0 = rp->ops.now_ms(rp->ops.ctx), fid = (uint32_t)handle, lsn, nsect, el;
    uint32_t hole_lsn, hole_n, fill_ms = 0;
    uint32_t srtt_us = rp->ops.srtt_us ? rp->ops.srtt_us(rp->ops.ctx) : 0;
    int p, r, waited = 0, kick = 0;

    rp->st.reads++;
    if (count == 0)
        return 0;
    rp->ops.lock(rp->ops.ctx);
    if (srtt_us != rp->srtt_us)
        tune(rp, srtt_us);
    if (rp->ra.nslots == 0 || ((sector | count) & 3) != 0) {
        rp->st.direct++;
        rp->st.misses++;
        r = direct(rp, handle, sector, (uint8_t *)buf, count, t0);
        goto out;
    }
    lsn = sector >> 2;
    nsect = count >> 2;
    hole_lsn = lsn;
    hole_n = nsect;
    rp->st.ring_reads++;
    for (;;) {
        uint32_t before;
        p = ra_classify(&rp->ra, fid, lsn, nsect, NULL, &hole_lsn, &hole_n);
        if (p != RA_PENDING)
            break;
        before = rp->ops.now_ms(rp->ops.ctx);
        if (wait_fill(rp, t0) == RP_ETIMEDOUT)
            break;
        waited = 1;
        rp->st.pending_waits++;
        fill_ms += rp->ops.now_ms(rp->ops.ctx) - before;
    }
    if (waited) {
        rp->st.stalls++;
        if (fill_ms > rp->st.stall_max_ms)
            rp->st.stall_max_ms = fill_ms;
    }
    if (p == RA_PENDING) {
        rp->ops.unlock(rp->ops.ctx);
        r = RP_ERLIM;
        goto out;
    }
    if (p == RA_HIT) {
        ra_lookup(&rp->ra, fid, lsn, nsect, buf);
        if (waited)
            rp->st.pending_hits++;
        else
            rp->st.hits++;
        kick = after_read(rp, fid, lsn, nsect);
        rp->ops.unlock(rp->ops.ctx);
        r = (int)count;
    } else {
        uint32_t prefix = hole_lsn - lsn;
        if (p == RA_PARTIAL) {
            uint32_t suffix = prefix + hole_n;
            /* Cached bytes have the same write ordering as a ring hit
             * followed by a direct read of the hole. */
            if (prefix)
                ra_lookup(&rp->ra, fid, lsn, prefix, buf);
            if (suffix < nsect)
                ra_lookup(&rp->ra, fid, lsn + suffix, nsect - suffix,
                          (uint8_t *)buf + suffix * RA_SECTOR_SIZE);
            rp->st.partial++;
        }
        r = read_miss(rp, handle, hole_lsn, hole_n, (uint8_t *)buf + prefix * RA_SECTOR_SIZE, t0);
        if (r == (int)(hole_n << 2))
            r = (int)count;
        else if (r >= 0)
            r += (int)(prefix << 2);
        if (r > 0) {
            rp->ops.lock(rp->ops.ctx);
            kick = after_read(rp, fid, lsn, (uint32_t)r >> 2);
            rp->ops.unlock(rp->ops.ctx);
        }
    }
out:
    if (kick)
        rp->ops.kick(rp->ops.ctx);
    if (r == RP_ERLIM)
        rp->st.rlim_fail++;
    if (r < 0)
        rp->st.errors++;
    if (r > 0)
        rp->st.rd_kb += (uint32_t)r >> 1; /* r = 512-byte sectors */
    el = rp->ops.now_ms(rp->ops.ctx) - t0;
    if (el > rp->st.max_wait_ms)
        rp->st.max_wait_ms = el;
    return r;
}

int rp_write(rp_t *rp, int32_t handle, uint32_t sector, const void *buf, uint32_t count)
{
    uint32_t lo = sector >> 2, hi = (sector + count + 3) >> 2;
    int r, kick;
    rp->ops.lock(rp->ops.ctx);
    ra_invalidate(&rp->ra, (uint32_t)handle, lo, hi - lo); /* issue */
    rp->slot_waiters++; /* no new prefetches while the write may need a slot */
    rp->ops.unlock(rp->ops.ctx);
    r = rp->ops.bwrite(rp->ops.ctx, handle, sector, buf, count);
    rp->ops.lock(rp->ops.ctx);
    ra_invalidate(&rp->ra, (uint32_t)handle, lo, hi - lo); /* reply (required, ra.h) */
    rp->slot_waiters--;
    kick = rp->slot_waiters == 0;
    rp->st.writes++;
    rp->ops.unlock(rp->ops.ctx);
    if (kick)
        rp->ops.kick(rp->ops.ctx); /* prefetch may top up again */
    return r;
}

void rp_invalidate_file(rp_t *rp, int32_t handle)
{
    rp->ops.lock(rp->ops.ctx);
    ra_invalidate(&rp->ra, (uint32_t)handle, 0, 0xFFFFFFFFu);
    rp->ops.unlock(rp->ops.ctx);
}

void rp_worker_step(rp_t *rp, uint32_t wait_ms)
{
    rp_fill_t *oldest = NULL;
    uint32_t i, id, rhl = 0, want;
    const uint8_t *buf;
    int r, kick = 0, sum = 0, gone;

    rp->ops.lock(rp->ops.ctx);
    for (i = 0; i < rp->ra.nslots; i++) {
        rp_fill_t *f = &rp->fill[i];
        if (f->used && (oldest == NULL || (int32_t)(f->order - oldest->order) < 0))
            oldest = f;
    }
    if (oldest == NULL) {
        kick = refill(rp);
        rp->ops.unlock(rp->ops.ctx);
        if (!kick)
            rp->ops.idle(rp->ops.ctx);
        return;
    }
    id = oldest->id;
    i = (uint32_t)(oldest - rp->fill); /* its ra slot */
    want = rp->ra.slot[i].nsect * RA_SECTOR_SIZE;
    buf = rp->ra.mem + i * rp->ra.slot_bytes;
    rp->ops.unlock(rp->ops.ctx);

    r = rp->ops.wait(rp->ops.ctx, id, wait_ms, &rhl);
    if (r == RP_ETIMEDOUT)
        return; /* blocked wait_ms */
    /* A reply, an error, or RP_EGONE (the transport no longer knows the
     * id, so nothing writes its buffer): complete it either way, so this
     * step made progress and the next one waits on another fill. */
    /* The slot stays FILLING while the owner checks the checksum outside
     * the lock (about 2 ms per 64 KiB on the IOP). */
    gone = r == RP_EGONE;
    r = reply_result(oldest->res, rhl, r);
    if (r == (int)want)
        sum = fill_checksum(oldest->res, buf, want);
    rp->ops.lock(rp->ops.ctx);
    if (gone)
        rp->st.worker_gone++;
    if (oldest->used && oldest->id == id)
        fill_complete(rp, oldest, r, sum);
    refill(rp);
    rp->ops.unlock(rp->ops.ctx);
}

#ifndef _IOP /* tests only */
uint32_t rp_inflight(rp_t *rp)
{
    uint32_t n;
    rp->ops.lock(rp->ops.ctx);
    n = rp->nfill;
    rp->ops.unlock(rp->ops.ctx);
    return n;
}
#endif
