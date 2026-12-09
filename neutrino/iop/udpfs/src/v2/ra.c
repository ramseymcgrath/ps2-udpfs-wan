/*
 * Read-ahead cache; see ra.h for the caller protocol.
 *
 * Slots: nslots fixed slots of slot_sect sectors each. A slot is FREE,
 * FILLING (owned by a prefetch request; invisible to lookups) or VALID.
 * Lookups return data only when every requested sector lies in VALID
 * slots of the same fid.
 *
 * Streams: up to RA_MAX_STREAMS (fid, next_lsn) cursors. A read starting
 * exactly at a stream's next_lsn continues it; anything else replaces the
 * least recently used stream. From the second sequential read on, the
 * stream keeps [next_lsn, next_lsn + ahead_sect) covered by VALID or
 * FILLING slots, issuing one request per uncovered gap (at most slot_sect
 * sectors, clipped to the next cached slot).
 *
 * Eviction: a FREE slot first, else the VALID slot with the lowest stamp
 * that is not ahead of an active stream. A lookup that reads a slot to its
 * end marks it consumed (stamp 0), so it is evicted first.
 */
#include <string.h>
#include "ra.h"

#define NONE 0xFFFFFFFFu

static uint32_t sat_add(uint32_t a, uint32_t b)
{
    uint32_t r = a + b;
    return r < a ? NONE : r;
}

static uint32_t slot_end(const ra_slot_t *s)
{
    return sat_add(s->lsn, s->nsect);
}

static uint32_t tick(ra_t *ra)
{
    if (++ra->clock == 0)
        ra->clock = 1; /* 0 means consumed */
    return ra->clock;
}

static void slot_free(ra_slot_t *s)
{
    s->state = RA_SLOT_FREE;
    s->stale = 0;
    s->stamp = 0;
}

int ra_init(ra_t *ra, void *mem, uint32_t bytes, uint32_t slot_bytes)
{
    uint32_t n;
    memset(ra, 0, sizeof(*ra));
    if (mem == NULL || slot_bytes == 0 || (slot_bytes & (RA_SECTOR_SIZE - 1)) != 0 ||
        slot_bytes > RA_MAX_SLOT_BYTES || bytes < slot_bytes)
        return -1;
    n = bytes / slot_bytes;
    if (n > RA_MAX_SLOTS)
        n = RA_MAX_SLOTS;
    ra->mem = (uint8_t *)mem;
    ra->slot_bytes = slot_bytes;
    ra->slot_sect = slot_bytes >> RA_SECTOR_SHIFT;
    ra->nslots = n;
    /* A single live stream may run nslots - 1 slots ahead (at least one);
     * live streams share that (stream_ahead). */
    ra->ahead_sect = ra->slot_sect * (n >= 2 ? n - 1 : 1);
    return 0;
}

/* Slot of fid covering lsn in one of the states in mask, or -1. */
static int find_slot(const ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t mask)
{
    uint32_t i;
    for (i = 0; i < ra->nslots; i++) {
        const ra_slot_t *s = &ra->slot[i];
        if (((1u << s->state) & mask) && s->fid == fid && lsn >= s->lsn && lsn < slot_end(s))
            return (int)i;
    }
    return -1;
}

#define M_VALID (1u << RA_SLOT_VALID)
#define M_BUSY  ((1u << RA_SLOT_VALID) | (1u << RA_SLOT_FILLING))

uint32_t ra_lookup(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect, void *dst)
{
    uint32_t end = lsn + nsect, cur;
    uint8_t *d = (uint8_t *)dst;
    int i;

    if (ra->nslots == 0 || nsect == 0 || end < lsn)
        return 0;
    /* Pass 1: every sector must be in a VALID slot. */
    for (cur = lsn; cur < end; cur = slot_end(&ra->slot[i])) {
        i = find_slot(ra, fid, cur, M_VALID);
        if (i < 0) {
            ra->st.misses++;
            return 0;
        }
    }
    /* Pass 2: copy. */
    for (cur = lsn; cur < end;) {
        ra_slot_t *s;
        uint32_t se, n;
        i = find_slot(ra, fid, cur, M_VALID);
        s = &ra->slot[i];
        se = slot_end(s);
        n = (se < end ? se : end) - cur;
        memcpy(d, ra->mem + (uint32_t)i * ra->slot_bytes + ((cur - s->lsn) << RA_SECTOR_SHIFT),
               n << RA_SECTOR_SHIFT);
        d += n << RA_SECTOR_SHIFT;
        cur += n;
        s->stamp = (cur == se) ? 0 : tick(ra);
    }
    ra->st.hits++;
    return nsect;
}

/* Live: a sequential stream read within the last RA_STREAM_IDLE ticks. */
static int live(const ra_t *ra, const ra_stream_t *st)
{
    return st->used && st->run >= 2 && ra->clock - st->stamp <= RA_STREAM_IDLE(ra->nslots);
}

/* Prefetch depth of each live stream: the single-stream depth split
 * between the live streams, at least one slot. */
static uint32_t stream_ahead(const ra_t *ra)
{
    uint32_t j, nlive = 0, slots;
    for (j = 0; j < RA_MAX_STREAMS; j++)
        nlive += (uint32_t)live(ra, &ra->stream[j]);
    slots = ra->ahead_sect / ra->slot_sect;
    if (nlive > 1)
        slots /= nlive;
    return ra->slot_sect * (slots ? slots : 1);
}

/* Is VALID slot s inside the prefetch window of a live stream? */
static int protected_slot(const ra_t *ra, const ra_slot_t *s, uint32_t ahead)
{
    uint32_t j;
    for (j = 0; j < RA_MAX_STREAMS; j++) {
        const ra_stream_t *st = &ra->stream[j];
        if (live(ra, st) && st->fid == s->fid && slot_end(s) > st->next_lsn &&
            s->lsn < sat_add(st->next_lsn, ahead))
            return 1;
    }
    return 0;
}

static int alloc_slot(ra_t *ra, uint32_t ahead)
{
    uint32_t i, best_stamp = NONE;
    int best = -1;
    for (i = 0; i < ra->nslots; i++)
        if (ra->slot[i].state == RA_SLOT_FREE)
            return (int)i;
    for (i = 0; i < ra->nslots; i++) {
        const ra_slot_t *s = &ra->slot[i];
        if (s->state == RA_SLOT_VALID && (best < 0 || s->stamp < best_stamp) && !protected_slot(ra, s, ahead)) {
            best = (int)i;
            best_stamp = s->stamp;
        }
    }
    if (best >= 0) {
        ra->st.evictions++;
        slot_free(&ra->slot[best]);
    }
    return best;
}

/* Lowest start lsn of a busy slot of fid above p, or NONE. */
static uint32_t next_cached(const ra_t *ra, uint32_t fid, uint32_t p)
{
    uint32_t i, best = NONE;
    for (i = 0; i < ra->nslots; i++) {
        const ra_slot_t *s = &ra->slot[i];
        if (s->state != RA_SLOT_FREE && s->fid == fid && s->lsn > p && s->lsn < best)
            best = s->lsn;
    }
    return best;
}

static int prefetch(ra_t *ra, ra_stream_t *st, ra_req_t *out, int max_out)
{
    uint32_t ahead = stream_ahead(ra);
    uint32_t p = st->next_lsn, lim = sat_add(p, ahead);
    int k = 0;

    if (st->pf_limit < lim)
        lim = st->pf_limit;
    while (p < lim && k < max_out) {
        ra_slot_t *s;
        uint32_t n, nx;
        int i = find_slot(ra, st->fid, p, M_BUSY);
        if (i >= 0) {
            p = slot_end(&ra->slot[i]);
            continue;
        }
        n = ra->slot_sect;
        nx = next_cached(ra, st->fid, p);
        if (nx - p < n)
            n = nx - p;
        if (sat_add(p, n) == NONE)
            break;
        i = alloc_slot(ra, ahead);
        if (i < 0)
            break;
        s = &ra->slot[i];
        s->fid = st->fid;
        s->lsn = p;
        s->nsect = (uint16_t)n; /* <= slot_sect */
        s->state = RA_SLOT_FILLING;
        s->stale = 0;
        s->stamp = tick(ra);
        out[k].fid = st->fid;
        out[k].lsn = p;
        out[k].nsect = n;
        out[k].slot = i;
        k++;
        ra->st.prefetches++;
        p += n;
    }
    return k;
}

int ra_on_read(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect, ra_req_t *out, int max_out)
{
    ra_stream_t *st = NULL;
    uint32_t j, end;

    if (ra->nslots == 0 || nsect == 0)
        return 0;
    end = sat_add(lsn, nsect);
    for (j = 0; j < RA_MAX_STREAMS; j++) {
        ra_stream_t *c = &ra->stream[j];
        if (c->used && c->fid == fid && c->next_lsn == lsn) {
            st = c;
            break;
        }
    }
    if (st != NULL) {
        if (st->run < 0xFFFF)
            st->run++;
    } else {
        /* New stream: an unused entry, else the least recently used. */
        st = &ra->stream[0];
        for (j = 0; j < RA_MAX_STREAMS; j++) {
            ra_stream_t *c = &ra->stream[j];
            if (!c->used) {
                st = c;
                break;
            }
            if (c->stamp < st->stamp)
                st = c;
        }
        st->used = 1;
        st->fid = fid;
        st->run = 1;
        st->pf_limit = NONE;
    }
    st->next_lsn = end;
    st->stamp = tick(ra);
    /* The stream read past a failed prefetch: that data exists. */
    if (st->pf_limit != NONE && end > st->pf_limit)
        st->pf_limit = NONE;
    if (st->run < 2 || max_out <= 0 || out == NULL)
        return 0;
    return prefetch(ra, st, out, max_out);
}

/* The slot req owns, if req is a pending fill. */
static ra_slot_t *req_slot(ra_t *ra, const ra_req_t *req)
{
    ra_slot_t *s;
    if (req == NULL || req->slot < 0 || (uint32_t)req->slot >= ra->nslots)
        return NULL;
    s = &ra->slot[req->slot];
    if (s->state != RA_SLOT_FILLING || s->fid != req->fid || s->lsn != req->lsn || s->nsect != req->nsect)
        return NULL;
    return s;
}

void *ra_fill_begin(ra_t *ra, const ra_req_t *req)
{
    if (req_slot(ra, req) == NULL)
        return NULL;
    return ra->mem + (uint32_t)req->slot * ra->slot_bytes;
}

void ra_fill_done(ra_t *ra, const ra_req_t *req, int ok)
{
    ra_slot_t *s = req_slot(ra, req);
    uint32_t j;

    if (s == NULL)
        return;
    if (s->stale) {
        ra->st.stale_drop++;
        slot_free(s);
        return;
    }
    if (!ok) {
        ra->st.fill_fail++;
        slot_free(s);
        /* Don't retry at or past this lsn (e.g. end of file) until the
         * stream reads past it. */
        for (j = 0; j < RA_MAX_STREAMS; j++) {
            ra_stream_t *st = &ra->stream[j];
            if (st->used && st->fid == req->fid && req->lsn >= st->next_lsn && req->lsn < st->pf_limit)
                st->pf_limit = req->lsn;
        }
        return;
    }
    s->state = RA_SLOT_VALID;
    s->stamp = tick(ra);
}

int ra_probe(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect, int *slot)
{
    uint32_t end = lsn + nsect, cur;
    int i, pending = -1;
    if (ra->nslots == 0 || nsect == 0 || end < lsn)
        return RA_MISS;
    for (cur = lsn; cur < end; cur = slot_end(&ra->slot[i])) {
        i = find_slot(ra, fid, cur, M_BUSY);
        if (i < 0 || ra->slot[i].stale)
            return RA_MISS;
        if (ra->slot[i].state == RA_SLOT_FILLING && pending < 0)
            pending = i;
    }
    if (pending < 0)
        return RA_HIT;
    if (slot)
        *slot = pending;
    return RA_PENDING;
}

int ra_refill(ra_t *ra, ra_req_t *out, int max_out)
{
    ra_stream_t *newest = NULL;
    uint32_t j;
    if (ra->nslots == 0 || out == NULL || max_out <= 0)
        return 0;
    /* Only the most recently read live stream: one abandoned by a seek is
     * not topped up any more (ra_on_read still serves a stream that is
     * read again). */
    for (j = 0; j < RA_MAX_STREAMS; j++) {
        ra_stream_t *st = &ra->stream[j];
        if (live(ra, st) && (newest == NULL || (int32_t)(st->stamp - newest->stamp) > 0))
            newest = st;
    }
    return newest ? prefetch(ra, newest, out, max_out) : 0;
}

void ra_fill_abort(ra_t *ra, const ra_req_t *req)
{
    ra_slot_t *s = req_slot(ra, req);
    if (s == NULL)
        return;
    ra->st.aborts++;
    slot_free(s);
}

void ra_invalidate(ra_t *ra, uint32_t fid, uint32_t lsn, uint32_t nsect)
{
    uint32_t i, end;
    if (ra->nslots == 0 || nsect == 0)
        return;
    if (nsect == NONE) {
        /* Whole file (close/reopen): its streams are gone too. */
        for (i = 0; i < RA_MAX_STREAMS; i++)
            if (ra->stream[i].fid == fid)
                memset(&ra->stream[i], 0, sizeof(ra->stream[i]));
    }
    end = sat_add(lsn, nsect);
    for (i = 0; i < ra->nslots; i++) {
        ra_slot_t *s = &ra->slot[i];
        if (s->state == RA_SLOT_FREE || s->fid != fid || s->lsn >= end || slot_end(s) <= lsn)
            continue;
        if (s->state == RA_SLOT_VALID)
            slot_free(s);
        else
            s->stale = 1; /* in flight: dropped by ra_fill_done */
    }
}
