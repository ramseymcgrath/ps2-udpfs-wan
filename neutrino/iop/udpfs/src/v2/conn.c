/* UDPRDMA v2 client connection core. See conn.h. Mirrors the client
 * rules of udpfsd/udpfs2client/client.go and the receiver of
 * udpfsd/udprdma2/session.go. */
#include <string.h>
#include "conn.h"

#define SLOT_FREE   0
#define SLOT_ACTIVE 1 /* posted, reply outstanding */
#define SLOT_DONE   2 /* reply complete, not yet taken */
#define SLOT_FAILED 3
#define SLOT_ZOMBIE 4 /* taken/canceled, request packets still unacked */

/* txhdr holds a DATA header with the app header, or a signed HELLO. */
typedef char txhdr_fits_hello[(W2_DATA_HDR_LEN + CONN_MAX_HDR + W2_TOKEN_LEN >= W2_HELLO_LEN + W2_AUTH_LEN) ? 1 : -1];

#define ID_MASK W2_MAX_REQUEST_ID
#define WIN_MASK (CONN_TX_WIN - 1)

static const uint16_t probe_sizes[CONN_NPROBE] = {1408, 1280, 1152};

/* ---- helpers ---- */

static int32_t tdiff(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b);
}

static int due(uint32_t now, uint32_t t)
{
    return tdiff(now, t) >= 0;
}

static void enter(conn_t *c)
{
    c->ops.lock(c->ops.ctx);
}

/* Unlock, then deliver the wake-ups collected under the lock. */
static void leave(conn_t *c)
{
    uint32_t w = c->pending_wake;
    c->pending_wake = 0;
    c->ops.unlock(c->ops.ctx);
    if (w)
        c->ops.wake(c->ops.ctx, w);
}

static int slot_index(conn_t *c, const conn_slot_t *s)
{
    return (int)(s - c->slots);
}

static conn_slot_t *find_slot(conn_t *c, uint32_t id)
{
    int i;
    for (i = 0; i < CONN_SLOTS; i++)
        if (c->slots[i].state != SLOT_FREE && c->slots[i].id == id)
            return &c->slots[i];
    return NULL;
}

static void done_add(conn_t *c, uint32_t id)
{
    c->done_ids[c->done_head] = id;
    c->done_head = (uint8_t)((c->done_head + 1) % CONN_DONE_IDS);
}

static int in_done(conn_t *c, uint32_t id)
{
    int i;
    for (i = 0; i < CONN_DONE_IDS; i++)
        if (c->done_ids[i] == id)
            return 1;
    return 0;
}

static uint16_t span(const conn_t *c)
{
    return (uint16_t)((c->next_seq - c->una) & W2_SEQ_MASK);
}

/* Any request whose reply is still outstanding, or whose data is not ACKed
 * yet (conn_take waits for that). The stall clock runs. */
static int outstanding(const conn_t *c)
{
    int i;
    for (i = 0; i < CONN_SLOTS; i++) {
        const conn_slot_t *s = &c->slots[i];
        if ((s->state == SLOT_ACTIVE && s->sent) || (s->state == SLOT_DONE && s->tx_unacked))
            return 1;
    }
    return 0;
}

static uint32_t stall_timeout(const conn_t *c)
{
    /* R14e/R17: max(2 s, min(4 x RTO, 3 s)), RTO including backoff. */
    uint32_t r = rto_get_us(&c->rto);
    uint32_t t = r > CONN_STALL_CAP_US / 4 ? CONN_STALL_CAP_US : 4 * r;
    return t < CONN_STALL_MIN_US ? CONN_STALL_MIN_US : t;
}

/* ---- transport reset / HELLO outcome ---- */

/* R7: after HELLO the first DATA in each direction is seq 1, cum = 0.
 * Posts survive with their progress cleared (as udprdma2 Reset). */
static void reset_transport(conn_t *c, uint32_t now)
{
    int i;
    c->gen++;
    c->next_seq = c->una = 1;
    memset(c->ring, 0, sizeof(c->ring));
    c->peer_rwnd = W2_MAX_WINDOW;
    rto_clear_backoff(&c->rto);
    c->last_progress_us = now;
    rxmap_init(&c->rx, 1, W2_MAX_WINDOW);
    c->unacked = 0;
    c->delack_on = 0;
    c->rx_seen = 0;
    c->rx_high = 0;
    c->ackq_n = 0;
    c->holding = 0;
    if (c->mut_cancel) {
        c->mut_cancel = 0;
        c->mut_busy = 0;
    }
    for (i = 0; i < CONN_SLOTS; i++) {
        conn_slot_t *s = &c->slots[i];
        if (s->state == SLOT_ZOMBIE) {
            s->state = SLOT_FREE;
            continue;
        }
        s->tx_unacked = 0;
        if (s->state != SLOT_ACTIVE) {
            s->tx_pending = 0;
            continue;
        }
        s->rx_first = s->rx_fin = s->rx_short = 0;
        s->rhdr_got = 0;
        s->rx_bytes = s->rx_end = 0;
        s->tx_off = 0;
        s->tx_first = 1;
        s->tx_pending = s->sent; /* R14d: re-issue byte-identical, in order */
    }
    c->pending_wake |= CONN_WAKE_ALL_SLOTS | CONN_WAKE_NET;
}

static void fail_all(conn_t *c, int32_t err)
{
    int i;
    for (i = 0; i < CONN_SLOTS; i++) {
        conn_slot_t *s = &c->slots[i];
        if (s->state == SLOT_ACTIVE) {
            s->state = SLOT_FAILED;
            s->err = err;
            s->tx_pending = 0;
            done_add(c, s->id);
        }
    }
    c->mut_busy = 0;
    c->mut_cancel = 0;
    c->pending_wake |= CONN_WAKE_ALL_SLOTS | CONN_WAKE_CONN;
}

static void adopt(conn_t *c, uint8_t epoch, uint16_t p, uint32_t ip, uint16_t port, int resumed,
                  uint16_t flags, uint32_t now)
{
    int was = c->state, i;
    c->epoch = epoch;
    c->token_on = c->auth_on && (flags & W2_HELLO_ACK_TOKEN);
    c->token_pending = c->token_on;
    c->payload = p;
    c->peer_ip = ip;
    c->peer_port = port;
    c->have_peer = 1;
    c->settling = 0;
    c->confirming = 0;
    c->best_valid = 0;
    c->state = CONN_S_UP;
    reset_transport(c, now);
    c->last_rx_us = now;
    if (p > c->ceil_p)
        c->ceil_p = p;
    if (c->upprobing || p >= c->ceil_p)
        c->up_shift = 0; /* answered, or nothing to regain */
    c->upprobing = 0;
    c->up_at_us = now + (CONN_UPPROBE_US << c->up_shift);
    if (was == CONN_S_RESUMING) {
        c->st.resumes++;
        if (!resumed) {
            /* R14b: the server lost the session: fail, never re-issue. */
            c->st.sessions_lost++;
            c->session_gen++;
            fail_all(c, CONN_ESESSION);
        } else {
            for (i = 0; i < CONN_SLOTS; i++)
                if (c->slots[i].state == SLOT_ACTIVE && c->slots[i].sent)
                    c->st.reissued++;
        }
    }
    c->pending_wake |= CONN_WAKE_CONN | CONN_WAKE_NET;
}

static void begin_resume(conn_t *c, uint32_t now)
{
    /* R14e: HELLO with epoch + 1, the agreed payload, every 300 ms. */
    c->state = CONN_S_RESUMING;
    c->upprobing = 0;
    c->hello_epoch = (uint8_t)(c->epoch + 1);
    c->resume_p = c->payload;
    c->resume_rounds = 0;
    c->holding = 0;
    c->hello_start_us = now;
    c->hello_next_us = now;
    c->hello_peer_done = 0;
    c->st.stalls++;
    c->pending_wake |= CONN_WAKE_NET | CONN_WAKE_CONN;
}

/* ---- public: setup ---- */

void conn_init(conn_t *c, const conn_ops_t *ops, uint32_t session_id, uint8_t epoch0,
               uint32_t disc_ip, uint16_t disc_port)
{
    memset(c, 0, sizeof(*c));
    c->ops = *ops;
    c->session_id = session_id;
    c->epoch = epoch0;
    c->disc_ip = disc_ip;
    c->disc_port = disc_port;
    c->next_id = 1;
    c->max_probe = CONN_MAX_PROBE;
    rto_init(&c->rto);
    rxmap_init(&c->rx, 1, W2_MAX_WINDOW);
    c->next_seq = c->una = 1;
    c->peer_rwnd = W2_MAX_WINDOW;
}

void conn_set_auth(conn_t *c, const uint8_t key[CONN_AUTH_KEY_LEN], const uint8_t mac[6])
{
    memcpy(c->auth_key, key, CONN_AUTH_KEY_LEN);
    memset(c->auth_id, 0, sizeof(c->auth_id));
    memcpy(c->auth_id, mac, 6);
    c->auth_on = 1;
}

void conn_start(conn_t *c, uint16_t hint)
{
    uint32_t now = c->ops.now_us(c->ops.ctx);
    int i;
    enter(c);
    if (hint) {
        /* Below, a request header may not fit. Above, no server answers and
         * the padded HELLO is larger than the send buffer. */
        if (hint < CONN_MIN_PAYLOAD)
            hint = CONN_MIN_PAYLOAD;
        if (hint > probe_sizes[0])
            hint = probe_sizes[0];
        c->sizes[0] = hint & ~3u; /* packet data stays word-aligned */
        c->nsizes = 1;
        for (i = 1; i < CONN_NPROBE; i++)
            if (probe_sizes[i] < c->sizes[0])
                c->sizes[c->nsizes++] = probe_sizes[i];
    } else {
        for (i = 0; i < CONN_NPROBE; i++)
            c->sizes[i] = probe_sizes[i];
        c->nsizes = CONN_NPROBE;
    }
    c->max_probe = 0;
    for (i = 0; i < c->nsizes; i++)
        if (c->sizes[i] > c->max_probe)
            c->max_probe = c->sizes[i];
    c->probe_i = 0;
    c->probes = 0;
    c->best_valid = 0;
    c->settling = 0;
    c->confirming = 0;
    c->hello_epoch = c->epoch;
    c->hello_next_us = now;
    c->hello_peer_done = 0;
    c->state = CONN_S_PROBING;
    c->pending_wake |= CONN_WAKE_NET | CONN_WAKE_CONN;
    leave(c);
}

void conn_stop(conn_t *c)
{
    enter(c);
    fail_all(c, CONN_ENOTCONN);
    c->state = CONN_S_IDLE;
    c->pending_wake |= CONN_WAKE_CONN;
    leave(c);
}

int conn_state(conn_t *c)
{
    return c->state;
}

/* ---- receive path (smap RX thread on the IOP: no TX, no blocking) ---- */

/* Queue an immediate ACK carrying trig (R9) and a snapshot of the map. */
static void ack_queue(conn_t *c, uint16_t trig)
{
    conn_ackq_t *q;
    if (c->ackq_n < CONN_ACKQ) {
        q = &c->ackq[(c->ackq_head + c->ackq_n) % CONN_ACKQ];
        c->ackq_n++;
    } else {
        /* Full: refresh the newest entry rather than lose the latest state. */
        q = &c->ackq[(c->ackq_head + CONN_ACKQ - 1) % CONN_ACKQ];
    }
    q->trig = trig;
    rxmap_ack(&c->rx, &q->cum, &q->lo, &q->hi);
    c->unacked = 0;
    c->delack_on = 0;
    c->pending_wake |= CONN_WAKE_NET;
}

/* Mark seq received and apply the receiver ACK policy (Transport rules). */
static void accept_seq(conn_t *c, const w2_data_t *d, uint32_t now)
{
    int in_order = d->seq == w2_seq_add(c->rx.cum, 1);
    rxmap_mark(&c->rx, d->seq);
    if (!c->rx_seen || w2_seq_less(c->rx_high, d->seq))
        c->rx_high = d->seq;
    c->rx_seen = 1;
    c->st.data_rx++;
    c->unacked++;
    if (c->unacked >= CONN_ACK_EVERY || (d->flags & W2_FLAG_FIN) || !in_order || c->rx.received > 0) {
        ack_queue(c, d->seq);
    } else if (!c->delack_on) {
        c->delack_on = 1;
        c->delack_us = now + CONN_ACK_DELAY_US;
        c->pending_wake |= CONN_WAKE_NET; /* new timer for the network thread */
    }
}

static int peer_ok(const conn_t *c, uint32_t ip, uint16_t port)
{
    return (c->state == CONN_S_UP || c->state == CONN_S_RESUMING) && c->have_peer &&
           ip == c->peer_ip && port == c->peer_port;
}

static void rx_data(conn_t *c, void *rx, const uint8_t *h, uint32_t len, uint32_t ip,
                    uint16_t port, uint32_t now)
{
    w2_data_t d;
    conn_slot_t *s;
    uint32_t hb, hcopy = 0, off, n = 0, g;
    int r, i, short_buf = 0;

    if (w2_data_decode(h, len, &d) != W2_OK)
        return;
    hb = (uint32_t)d.hdr_words * 4;
    enter(c);
    if (!peer_ok(c, ip, port))
        goto out;
    if (d.epoch != c->epoch) {
        c->st.stale_epoch++;
        goto out;
    }
    c->last_rx_us = now; /* only current-epoch traffic proves the link */
    if (hb + d.data_len > c->max_probe)
        goto out;
    r = rxmap_check(&c->rx, d.seq);
    if (r < 0)
        goto out; /* outside the window: drop un-ACKed */
    if (r == 0) {
        c->st.dup_rx++;
        ack_queue(c, d.seq); /* re-ACK every duplicate */
        goto out;
    }
    s = find_slot(c, d.request_id);
    if (s == NULL || s->state != SLOT_ACTIVE) {
        if (s != NULL || in_done(c, d.request_id)) {
            /* A late reply for a finished/canceled request: ACK, discard. */
            c->st.discarded++;
            if (c->mut_cancel && d.request_id == c->mut_cancel_id && (d.flags & W2_FLAG_FIN)) {
                c->mut_cancel = 0; /* the canceled mutating request is over */
                c->mut_busy = 0;
                c->pending_wake |= CONN_WAKE_CONN;
            }
            accept_seq(c, &d, now);
        } else {
            c->st.unposted++; /* no posted buffer: drop un-ACKed */
        }
        goto out;
    }
    if ((d.flags & W2_FLAG_FIRST) && hb)
        hcopy = hb < s->rhcap ? hb : s->rhcap;
    off = d.offset;
    if (d.data_len) {
        if (off >= s->rcap) {
            short_buf = 1;
        } else {
            n = d.data_len;
            if (n > s->rcap - off) {
                n = s->rcap - off;
                short_buf = 1;
            }
        }
    }
    /* Place with the lock released: pins keep the slot (and its buffers)
     * from being released meanwhile. */
    s->pins++;
    g = c->gen;
    leave(c);
    if (hcopy)
        c->ops.copy(c->ops.ctx, rx, W2_DATA_HDR_LEN, s->rhdr, hcopy);
    if (n)
        c->ops.copy(c->ops.ctx, rx, W2_DATA_HDR_LEN + hb, s->rbuf + off, n);
    enter(c);
    s->pins--;
    i = slot_index(c, s);
    if (g != c->gen || s->state != SLOT_ACTIVE) {
        /* Reset or failed while copying: not received. Someone may be
         * waiting for the pin to drop. */
        if (s->pins == 0)
            c->pending_wake |= CONN_WAKE_SLOT(i);
        goto out;
    }
    if (short_buf)
        s->rx_short = 1;
    if (d.flags & W2_FLAG_FIRST) {
        s->rx_first = 1;
        s->rhdr_got = (uint8_t)hcopy;
    }
    s->rx_bytes += d.data_len;
    if (d.flags & W2_FLAG_FIN) {
        s->rx_fin = 1;
        s->rx_end = d.offset + d.data_len;
    }
    accept_seq(c, &d, now);
    if (s->rx_first && s->rx_fin && s->rx_bytes == s->rx_end) {
        s->state = SLOT_DONE;
        s->err = s->rx_short || s->rx_end > s->rcap ? CONN_ESHORT : 0;
        s->tx_pending = 0;
        done_add(c, s->id);
        if (s->mutating)
            c->mut_busy = 0;
        c->pending_wake |= CONN_WAKE_SLOT(i);
    }
out:
    leave(c);
}

/* Sender: one request packet acknowledged. */
static void ack_one(conn_t *c, uint16_t seq, uint32_t *newest, int *have, int *newly)
{
    conn_txpkt_t *p = &c->ring[seq & WIN_MASK];
    conn_slot_t *s;
    if (!p->used || p->acked)
        return;
    p->acked = 1;
    p->need_tx = 0;
    (*newly)++;
    if (!p->retx && (!*have || tdiff(p->first_us, *newest) > 0)) {
        /* Karn: only never-retransmitted packets give RTT samples. */
        *newest = p->first_us;
        *have = 1;
    }
    s = &c->slots[p->slot];
    if (s->tx_unacked && --s->tx_unacked == 0) {
        if (s->state == SLOT_ZOMBIE) {
            s->state = SLOT_FREE;
            c->pending_wake |= CONN_WAKE_CONN; /* a slot freed */
        } else
            c->pending_wake |= CONN_WAKE_SLOT(p->slot);
    }
}

static void rx_ack(conn_t *c, const uint8_t *h, uint32_t len, uint32_t ip, uint16_t port,
                   uint32_t now)
{
    w2_ack_t a;
    uint16_t sp, dcum, i, seq;
    uint32_t newest = 0;
    int have = 0, newly = 0, sacked;

    if (w2_ack_decode(h, len, &a) != W2_OK)
        return;
    enter(c);
    if (!peer_ok(c, ip, port))
        goto out;
    if (a.epoch != c->epoch) {
        c->st.stale_epoch++;
        goto out;
    }
    c->last_rx_us = now; /* only current-epoch traffic proves the link */
    c->st.acks_rx++;
    c->peer_rwnd = a.rwnd;
    sp = span(c);
    if (sp == 0)
        goto out;
    /* R9 trigger seq: the peer has seen it. Seq 0 is ignored. */
    if (a.seq != 0 && ((a.seq - c->una) & W2_SEQ_MASK) < sp)
        ack_one(c, a.seq, &newest, &have, &newly);
    dcum = (uint16_t)((a.cum + 1 - c->una) & W2_SEQ_MASK);
    if (dcum <= sp)
        for (i = 0; i < dcum; i++)
            ack_one(c, w2_seq_add(c->una, i), &newest, &have, &newly);
    for (i = 0; i < 64; i++) {
        uint32_t bit = i < 32 ? (a.sack_lo >> i) & 1 : (a.sack_hi >> (i - 32)) & 1;
        seq = w2_seq_add(a.cum, 1 + i);
        if (bit && ((seq - c->una) & W2_SEQ_MASK) < sp)
            ack_one(c, seq, &newest, &have, &newly);
    }
    while (c->una != c->next_seq && c->ring[c->una & WIN_MASK].used &&
           c->ring[c->una & WIN_MASK].acked) {
        memset(&c->ring[c->una & WIN_MASK], 0, sizeof(conn_txpkt_t));
        c->una = w2_seq_add(c->una, 1);
    }
    if (newly) {
        c->last_progress_us = now; /* RFC 6298 5.3: restart the RTO timer */
        if (have)
            rto_sample(&c->rto, (uint32_t)tdiff(now, newest));
    }
    /* SACK holes: a never-retransmitted packet with >= 3 later packets
     * reported received is lost. */
    sacked = 0;
    sp = span(c);
    for (i = sp; i-- > 0;) {
        conn_txpkt_t *p = &c->ring[w2_seq_add(c->una, i) & WIN_MASK];
        if (!p->used)
            continue;
        if (p->acked) {
            sacked++;
        } else if (!p->retx && !p->need_tx && sacked >= CONN_DUPTHRESH) {
            p->need_tx = 1;
            p->retx = 1;
            c->st.sack_retx++;
            c->pending_wake |= CONN_WAKE_NET;
        }
    }
out:
    leave(c);
}

static void rx_hello(conn_t *c, const uint8_t *h, uint32_t len, uint32_t ip, uint16_t port,
                     uint32_t now)
{
    w2_hello_t hh;
    uint16_t p;
    int i, found = 0, ok_len;

    if (w2_hello_decode(h, len, &hh) != W2_OK || !hh.ack)
        return;
    if (hh.service_id != W2_SERVICE_ID || hh.version != W2_VERSION)
        return;
    p = hh.max_payload;
    /* R14c: the answer echoes P and is padded to 14 + P (proves the downlink). */
    ok_len = len >= (uint32_t)W2_DATA_HDR_LEN + p;
    enter(c);
    if (hh.session_id != c->session_id)
        goto out;
    if (c->state == CONN_S_PROBING && c->confirming) {
        /* Answer to the confirm HELLO: the session is fresh, not resumed. */
        if (hh.epoch == c->hello_epoch && p == c->best_p && ok_len)
            adopt(c, hh.epoch, p, ip, port, 0, hh.flags, now);
    } else if (c->state == CONN_S_PROBING) {
        for (i = 0; i < 8 && i < (int)c->probes; i++)
            if (c->sent_epoch[i] == hh.epoch && c->sent_p[i] == p)
                found = 1;
        if (!found || !ok_len)
            goto out;
        if (!c->best_valid || (int8_t)(hh.epoch - c->best_epoch) > 0) {
            c->best_valid = 1;
            c->best_epoch = hh.epoch;
            c->best_p = p;
            c->best_ip = ip;
            c->best_port = port;
        }
        if (c->best_epoch == c->hello_epoch) {
            /* The newest probe was answered: adopt at once. */
            adopt(c, c->best_epoch, c->best_p, c->best_ip, c->best_port, 0, hh.flags, now);
        } else if (!c->settling) {
            /* Wait one interval for the newer probe's answer. */
            c->settling = 1;
            c->settle_us = now + CONN_HELLO_INTERVAL_US;
            c->pending_wake |= CONN_WAKE_NET;
        }
    } else if (c->state == CONN_S_UP && c->upprobing) {
        /* The re-probe was answered: the path carries ceil_p again.
         * Nothing was outstanding when it went out (new request packets
         * waited for this answer), so the reset loses nothing. */
        if (hh.epoch != c->up_epoch || p != c->ceil_p || !ok_len || ip != c->peer_ip ||
            port != c->peer_port)
            goto out;
        c->st.upprobe_ok++;
        adopt(c, hh.epoch, p, ip, port, 1, hh.flags, now);
        if (!(hh.flags & W2_HELLO_FLAG_RESUMED)) {
            /* The server lost the session (R14b): handle it as a resume does. */
            c->st.sessions_lost++;
            c->session_gen++;
            fail_all(c, CONN_ESESSION);
        }
    } else if (c->state == CONN_S_RESUMING) {
        if (hh.epoch != c->hello_epoch || p != c->resume_p || !ok_len)
            goto out;
        if (!(hh.flags & W2_HELLO_FLAG_RESUMED)) {
            /* resumed = 0 for this epoch, even during the hold: lost. */
            adopt(c, hh.epoch, p, ip, port, 0, hh.flags, now);
        } else if (!c->holding) {
            /* resumed = 1: hold the re-issue one interval, so a resumed = 0
             * for the same epoch (a restarted server's first answer,
             * reordered) still wins (R22: the server answers resumed = 1
             * only for a session whose requests ran, so it is consistent). */
            c->holding = 1;
            c->hold_us = now + CONN_HELLO_INTERVAL_US;
            c->hold_p = p;
            c->hold_flags = hh.flags;
            c->hold_ip = ip;
            c->hold_port = port;
            c->pending_wake |= CONN_WAKE_NET;
        }
    }
out:
    leave(c);
}

void conn_rx(conn_t *c, void *rx, const uint8_t *hdr, uint32_t avail, uint32_t pkt_len,
             uint32_t src_ip, uint16_t src_port)
{
    uint8_t type;
    uint16_t seq;
    uint32_t now;
    if (avail > pkt_len)
        avail = pkt_len;
    if (w2_peek(hdr, avail, &type, &seq) != W2_OK)
        return;
    now = c->ops.now_us(c->ops.ctx);
    switch (type) {
        case W2_T_HELLO_ACK:
            if (avail >= W2_HELLO_LEN)
                rx_hello(c, hdr, pkt_len, src_ip, src_port, now);
            break;
        case W2_T_DATA:
            if (avail >= W2_DATA_HDR_LEN)
                rx_data(c, rx, hdr, pkt_len, src_ip, src_port, now);
            break;
        case W2_T_ACK:
            if (avail >= W2_ACK_LEN)
                rx_ack(c, hdr, pkt_len, src_ip, src_port, now);
            break;
        default:
            break;
    }
}

/* ---- network thread ---- */

typedef struct
{
    uint32_t ip;
    uint16_t port;
    uint32_t hlen;
    const void *data;
    uint32_t dlen;
    uint8_t sign; /* signed HELLO: conn_poll fills in the tag (hello_sign) */
} txd_t;

static void build_ack(conn_t *c, uint16_t trig, uint16_t cum, uint32_t lo, uint32_t hi, txd_t *t)
{
    w2_ack_t a;
    a.seq = trig;
    a.cum = cum;
    a.rwnd = W2_MAX_WINDOW;
    a.sack_lo = lo;
    a.sack_hi = hi;
    a.epoch = c->epoch;
    t->hlen = (uint32_t)w2_ack_encode(c->txhdr, &a);
    if (c->token_on)
        t->hlen += w2_token_encode(c->txhdr + t->hlen, c->token);
    t->ip = c->peer_ip;
    t->port = c->peer_port;
    t->data = NULL;
    t->dlen = 0;
    c->st.acks_tx++;
}

/* Encode HELLO h into txhdr. With a key: flag it and leave room for the
 * auth block (device id, tag) at the start of the padding. The padding is
 * P - 8 bytes, so every size in probe_sizes has the room. A payload hint
 * below 32 does not, and its HELLO goes out unsigned. The tag is computed
 * later, by hello_sign: we hold the lock here, and on the IOP that means
 * interrupts are off. */
static void hello_build(conn_t *c, w2_hello_t *h, txd_t *t)
{
    t->data = NULL;
    if (!c->auth_on || h->pad_len < W2_AUTH_LEN) {
        t->hlen = (uint32_t)w2_hello_encode(c->txhdr, h);
        t->dlen = h->pad_len;
        return;
    }
    h->flags |= W2_HELLO_FLAG_AUTH | W2_HELLO_FLAG_TOKEN;
    w2_hello_encode(c->txhdr, h);
    memcpy(c->txhdr + W2_HELLO_LEN, c->auth_id, W2_AUTH_ID_LEN);
    memset(c->txhdr + W2_HELLO_LEN + W2_AUTH_ID_LEN, 0, W2_AUTH_TAG_LEN);
    t->hlen = W2_HELLO_LEN + W2_AUTH_LEN;
    t->dlen = h->pad_len - W2_AUTH_LEN;
    t->sign = 1;
}

/* A HELLO (not ACK) for payload p and epoch, padded to 14 + P. */
static void hello_out(conn_t *c, uint16_t p, uint8_t epoch, txd_t *t)
{
    w2_hello_t h;
    h.ack = 0;
    h.service_id = W2_SERVICE_ID;
    h.version = W2_VERSION;
    h.session_id = c->session_id;
    h.max_payload = p;
    h.flags = 0;
    h.server_window = 0;
    h.epoch = epoch;
    h.pad_len = (uint32_t)p - 8; /* UDP payload = 14 + P */
    hello_build(c, &h, t);
    c->st.hellos_tx++;
}

/* Fill in the tag of the signed HELLO in txhdr. Network thread, lock not
 * held: txhdr, the key and auth_work belong to this thread. */
static void hello_sign(conn_t *c)
{
    uint8_t mac[HS_DIGEST_LEN];

    hs_hmac(&c->auth_work, c->auth_key, CONN_AUTH_KEY_LEN, c->txhdr, W2_HELLO_LEN + W2_AUTH_ID_LEN, mac);
    memcpy(c->txhdr + W2_HELLO_LEN + W2_AUTH_ID_LEN, mac, W2_AUTH_TAG_LEN);
}

static void derive_token(conn_t *c, uint8_t epoch)
{
    uint8_t msg[10 + 4 + 1 + W2_AUTH_ID_LEN] = "udpfs2-pkt";
    uint8_t mac[HS_DIGEST_LEN];

    w2_put32(msg + 10, c->session_id);
    msg[14] = epoch;
    memcpy(msg + 15, c->auth_id, W2_AUTH_ID_LEN);
    hs_hmac(&c->auth_work, c->auth_key, CONN_AUTH_KEY_LEN, msg, sizeof(msg), mac);
    memcpy(c->token, mac, W2_TOKEN_LEN);
}

static void build_data(conn_t *c, uint16_t seq, const conn_txpkt_t *p, txd_t *t)
{
    const conn_slot_t *s = &c->slots[p->slot];
    w2_data_t d;
    d.seq = seq;
    d.request_id = s->id;
    d.epoch = c->epoch;
    d.offset = p->offset;
    if (s->tx_empty) {
        /* Canceled: the caller's data may be gone, but the seq must stay alive. */
        d.data_len = 0;
        d.hdr_words = 0;
        d.flags = 0;
    } else {
        d.data_len = p->data_len;
        d.hdr_words = p->hdr_words;
        d.flags = p->flags;
    }
    t->hlen = (uint32_t)w2_data_encode(c->txhdr, &d);
    if (c->token_on)
        t->hlen += w2_token_encode(c->txhdr + t->hlen, c->token);
    if (d.hdr_words) {
        memcpy(c->txhdr + t->hlen, s->hdr, (uint32_t)d.hdr_words * 4);
        t->hlen += (uint32_t)d.hdr_words * 4;
    }
    t->data = d.data_len ? s->data + p->offset : NULL;
    t->dlen = d.data_len;
    t->ip = c->peer_ip;
    t->port = c->peer_port;
}

/* Cycle through the probe sizes so a long outage does not pin the session low. */
static uint16_t next_cycle(const conn_t *c, uint16_t p)
{
    int i;
    for (i = 0; i < c->nsizes; i++)
        if (c->sizes[i] == p)
            return c->sizes[(i + 1) % c->nsizes];
    return c->sizes[0];
}

static void end_hello_round(conn_t *c, uint32_t now)
{
    c->hello_peer_done = 0;
    c->hello_next_us = now + CONN_HELLO_INTERVAL_US;
    if (c->state == CONN_S_RESUMING && c->resume_rounds < 255)
        c->resume_rounds++;
}

/* Prepare the next due datagram in c->txhdr. Lock held. */
static int next_tx(conn_t *c, uint32_t now, txd_t *t)
{
    int i;

    /* 1. Immediate ACKs, one per triggering arrival. */
    if (c->ackq_n) {
        conn_ackq_t *q = &c->ackq[c->ackq_head];
        c->ackq_head = (uint8_t)((c->ackq_head + 1) % CONN_ACKQ);
        c->ackq_n--;
        build_ack(c, q->trig, q->cum, q->lo, q->hi, t);
        return 1;
    }
    /* 2. Delayed ACK: trigger seq = highest seq received this epoch. */
    if (c->delack_on && due(now, c->delack_us)) {
        uint16_t cum;
        uint32_t lo, hi;
        rxmap_ack(&c->rx, &cum, &lo, &hi);
        c->delack_on = 0;
        c->unacked = 0;
        build_ack(c, c->rx_seen ? c->rx_high : 0, cum, lo, hi, t);
        return 1;
    }
    /* 3. HELLO (probe or resume). */
    if ((c->state == CONN_S_PROBING && !c->settling) || (c->state == CONN_S_RESUMING && !c->holding)) {
        if (due(now, c->hello_next_us)) {
            uint16_t p;
            if (c->hello_peer_done == 0) {
                if (c->state == CONN_S_PROBING && c->confirming) {
                    /* Repeat the confirm HELLO (same epoch, best payload). */
                } else if (c->state == CONN_S_PROBING) {
                    if (c->probes)
                        c->hello_epoch++; /* each probe is a fresh HELLO */
                    p = c->sizes[c->probe_i % c->nsizes];
                    c->probe_i++;
                    c->sent_epoch[c->probes % 8] = c->hello_epoch;
                    c->sent_p[c->probes % 8] = p;
                    c->probes++;
                } else if (tdiff(now, c->hello_start_us) >= (int32_t)CONN_REPROBE_US) {
                    /* No answer for 3 s. The server may have restarted with a
                     * lower cap, or adopted a later probe epoch than we know
                     * (slow settle). Try the next payload, epoch + 1 (max + 8). */
                    c->hello_start_us = now;
                    c->resume_p = next_cycle(c, c->resume_p);
                    if ((uint8_t)(c->hello_epoch - c->epoch) < CONN_RESUME_MAX_ADVANCE)
                        c->hello_epoch++;
                    c->st.reprobes++;
                }
            }
            p = c->state != CONN_S_PROBING ? c->resume_p
                : c->confirming            ? c->best_p
                                           : c->sent_p[(c->probes - 1) % 8];
            hello_out(c, p, c->hello_epoch, t);
            if (c->have_peer && c->hello_peer_done == 0) {
                /* Unicast to the data socket first. The discovery copy (for a
                 * server restarted on another data port) goes out only once
                 * the unicast went unanswered for one interval. */
                t->ip = c->peer_ip;
                t->port = c->peer_port;
                c->hello_peer_done = 1;
                if (c->state == CONN_S_RESUMING && c->resume_rounds == 0)
                    end_hello_round(c, now);
                return 1;
            }
            t->ip = c->disc_ip;
            t->port = c->disc_port;
            end_hello_round(c, now);
            return 1;
        }
    }
    if (c->state != CONN_S_UP)
        return 0;
    /* 3b. Payload re-probe: one HELLO, unicast to the peer. */
    if (c->upprobing && !c->up_sent) {
        c->up_sent = 1;
        hello_out(c, c->ceil_p, c->up_epoch, t);
        t->ip = c->peer_ip;
        t->port = c->peer_port;
        return 1;
    }
    /* 4. Retransmissions (SACK holes, RTO). */
    for (i = 0; i < span(c); i++) {
        uint16_t seq = w2_seq_add(c->una, i);
        conn_txpkt_t *p = &c->ring[seq & WIN_MASK];
        if (p->used && p->need_tx && !p->acked) {
            p->need_tx = 0;
            p->last_us = now;
            c->st.retx++;
            build_data(c, seq, p, t);
            return 1;
        }
    }
    /* 5. New request packets, in request order, inside the window. While a
     * re-probe is out they wait (at most CONN_UPPROBE_WAIT_MAX_US): if the
     * server adopts the probe's epoch, packets of the old one are dropped. */
    if (!c->upprobing) {
        uint16_t w = c->peer_rwnd ? c->peer_rwnd : 1;
        conn_slot_t *best = NULL;
        if (w > CONN_TX_WIN)
            w = CONN_TX_WIN;
        if (span(c) >= w)
            return 0;
        for (i = 0; i < CONN_SLOTS; i++) {
            conn_slot_t *s = &c->slots[i];
            if (s->state == SLOT_ACTIVE && s->tx_pending &&
                (best == NULL || tdiff(s->order, best->order) < 0))
                best = s;
        }
        if (best) {
            uint16_t seq = c->next_seq;
            conn_txpkt_t *p = &c->ring[seq & WIN_MASK];
            uint32_t n = c->payload - (c->token_on ? W2_TOKEN_LEN : 0);
            memset(p, 0, sizeof(*p));
            p->used = 1;
            p->slot = (uint8_t)slot_index(c, best);
            p->offset = best->tx_off;
            if (best->tx_first) {
                p->flags = W2_FLAG_FIRST;
                p->hdr_words = (uint8_t)(best->hdr_len / 4);
                n -= best->hdr_len;
            }
            if (n > best->data_len - best->tx_off)
                n = best->data_len - best->tx_off;
            p->data_len = (uint16_t)n;
            best->tx_off += n;
            best->tx_first = 0;
            if (best->tx_off == best->data_len) {
                p->flags |= W2_FLAG_FIN;
                best->tx_pending = 0;
            }
            p->first_us = p->last_us = now;
            best->tx_unacked++;
            if (seq == c->una)
                c->last_progress_us = now; /* RFC 6298 5.1: start the RTO timer */
            c->next_seq = w2_seq_add(seq, 1);
            c->st.data_tx++;
            build_data(c, seq, p, t);
            return 1;
        }
    }
    /* 6. Keepalive: nothing sent for CONN_KEEPALIVE_US. An ACK that repeats
     * what the server already knows, as a delayed ACK would. */
    if (tdiff(now, c->last_tx_us) >= (int32_t)CONN_KEEPALIVE_US) {
        uint16_t cum;
        uint32_t lo, hi;
        rxmap_ack(&c->rx, &cum, &lo, &hi);
        build_ack(c, c->rx_seen ? c->rx_high : 0, cum, lo, hi, t);
        c->st.keepalives++;
        return 1;
    }
    return 0;
}

/* Timers. Returns microseconds to wait (0 = run again now). Lock held. */
static uint32_t run_timers(conn_t *c, uint32_t now)
{
    uint32_t wait = CONN_MAX_WAIT_US;
#define CONSIDER(t)                                \
    do {                                           \
        int32_t _d = tdiff((t), now);              \
        uint32_t _w = _d < 0 ? 0 : (uint32_t)_d;   \
        if (_w < wait)                             \
            wait = _w;                             \
    } while (0)

    if (c->delack_on)
        CONSIDER(c->delack_us);
    if (c->state == CONN_S_PROBING) {
        if (c->settling) {
            if (due(now, c->settle_us)) {
                /* Settled on an older probe. A later probe may have reached
                 * the server (only its answer lost), and then the server is
                 * ahead: a request in best's epoch would be dropped and the
                 * stall resume would hit a fresh session (resumed = 0, R22).
                 * So confirm with a HELLO past every probe, at best's payload,
                 * and adopt its answer. It repeats without limit, like the
                 * initial probe. Any connect timeout is the caller's. */
                c->settling = 0;
                c->confirming = 1;
                c->hello_epoch++;
                c->hello_next_us = now;
                c->hello_peer_done = 0;
                return 0;
            }
            CONSIDER(c->settle_us);
        } else {
            CONSIDER(c->hello_next_us);
        }
        return wait;
    }
    if (c->state == CONN_S_RESUMING) {
        if (c->holding) {
            if (due(now, c->hold_us)) {
                /* No resumed = 0 within the hold: re-issue (R14d). */
                adopt(c, c->hello_epoch, c->hold_p, c->hold_ip, c->hold_port, 1, c->hold_flags, now);
                return 0;
            }
            CONSIDER(c->hold_us);
        } else {
            CONSIDER(c->hello_next_us);
        }
        return wait;
    }
    if (c->state != CONN_S_UP)
        return wait;
    if (span(c)) {
        /* RTO: one RTO after the later of the oldest unacked packet's
         * (re)transmission and the last ACK progress. */
        uint32_t oldest = 0, dl, r = rto_get_us(&c->rto);
        int have = 0, i;
        for (i = 0; i < span(c); i++) {
            conn_txpkt_t *p = &c->ring[w2_seq_add(c->una, i) & WIN_MASK];
            if (p->used && !p->acked && !p->need_tx && (!have || tdiff(p->last_us, oldest) < 0)) {
                oldest = p->last_us;
                have = 1;
            }
        }
        if (have) {
            dl = (tdiff(c->last_progress_us, oldest) > 0 ? c->last_progress_us : oldest) + r;
            if (due(now, dl)) {
                c->st.timeouts++;
                rto_backoff(&c->rto);
                for (i = 0; i < span(c); i++) {
                    conn_txpkt_t *p = &c->ring[w2_seq_add(c->una, i) & WIN_MASK];
                    if (p->used && !p->acked && tdiff(now, p->last_us) >= (int32_t)r) {
                        p->need_tx = 1;
                        p->retx = 1;
                    }
                }
                return 0;
            }
            CONSIDER(dl);
        }
    }
    if (outstanding(c)) {
        uint32_t dl = c->last_rx_us + stall_timeout(c);
        if (due(now, dl)) {
            begin_resume(c, now);
            return 0;
        }
        CONSIDER(dl);
    }
    if (c->upprobing) {
        if (due(now, c->up_deadline_us)) {
            /* Unanswered: the path does not carry ceil_p yet, so try again
             * later. If the probe did reach the server and only its answer
             * was lost, the server is one epoch ahead. The next request then
             * stalls, and the resume (first HELLO: epoch + 1 at the current
             * payload) puts both sides back in step (R14c). */
            c->upprobing = 0;
            if (c->up_shift < CONN_UPPROBE_MAX_SHIFT)
                c->up_shift++;
            c->up_at_us = now + (CONN_UPPROBE_US << c->up_shift);
            c->pending_wake |= CONN_WAKE_NET; /* release held requests */
            return 0;
        }
        CONSIDER(c->up_deadline_us);
    } else if (c->payload < c->ceil_p) {
        if (due(now, c->up_at_us)) {
            if (!outstanding(c) && span(c) == 0 && c->ackq_n == 0 && !c->delack_on) {
                uint32_t w = 3 * c->rto.srtt_us;
                if (w < CONN_UPPROBE_WAIT_MIN_US)
                    w = CONN_UPPROBE_WAIT_MIN_US;
                if (w > CONN_UPPROBE_WAIT_MAX_US)
                    w = CONN_UPPROBE_WAIT_MAX_US;
                c->upprobing = 1;
                c->up_sent = 0;
                c->up_epoch = (uint8_t)(c->epoch + 1);
                c->up_deadline_us = now + w;
                c->st.upprobes++;
                c->pending_wake |= CONN_WAKE_NET;
                return 0;
            }
            c->up_at_us = now; /* busy: stay due (no 32-bit wrap) */
        } else {
            CONSIDER(c->up_at_us);
        }
    }
#undef CONSIDER
    return wait;
}

uint32_t conn_poll(conn_t *c)
{
    uint32_t now, wait;
    txd_t t;
    int rounds = 0;
    for (;;) {
        now = c->ops.now_us(c->ops.ctx);
        enter(c);
        t.sign = 0;
        for (;;) {
            /* RX can adopt an epoch while send or the hash runs unlocked. */
            if (c->token_pending) {
                uint8_t epoch = c->epoch;
                c->token_pending = 0;
                leave(c);
                derive_token(c, epoch);
                enter(c);
                continue;
            }
            if (!next_tx(c, now, &t))
                break;
            c->last_tx_us = now;
            leave(c);
            if (t.sign) {
                hello_sign(c);
                t.sign = 0;
            }
            c->ops.send(c->ops.ctx, t.ip, t.port, c->txhdr, t.hlen, t.data, t.dlen);
            enter(c);
        }
        wait = run_timers(c, now);
        leave(c);
        if (wait || ++rounds > 8)
            return wait;
    }
}

/* ---- requests ---- */

int conn_post(conn_t *c, void *rbuf, uint32_t rcap, void *rhdr, uint32_t rhcap, uint32_t *id_out)
{
    conn_slot_t *s = NULL;
    uint32_t id;
    int i, ret;
    enter(c);
    if (c->state != CONN_S_UP && c->state != CONN_S_RESUMING) {
        ret = CONN_ENOTCONN;
        goto out;
    }
    for (i = 0; i < CONN_SLOTS; i++)
        if (c->slots[i].state == SLOT_FREE) {
            s = &c->slots[i];
            break;
        }
    if (s == NULL) {
        ret = CONN_ENOSLOT;
        goto out;
    }
    /* Wrapping 24-bit counter, never 0, skipping ids still in use. */
    id = c->next_id & ID_MASK;
    while (id == 0 || find_slot(c, id) != NULL)
        id = (id + 1) & ID_MASK;
    c->next_id = (id + 1) & ID_MASK;
    memset(s, 0, sizeof(*s));
    s->state = SLOT_ACTIVE;
    s->id = id;
    s->rbuf = (uint8_t *)rbuf;
    s->rcap = rbuf ? rcap : 0;
    s->rhdr = (uint8_t *)rhdr;
    s->rhcap = rhdr ? rhcap : 0;
    *id_out = id;
    ret = i;
out:
    leave(c);
    return ret;
}

int conn_send(conn_t *c, uint32_t id, const void *hdr, uint32_t hdr_len, const void *data,
              uint32_t data_len, int mutating)
{
    conn_slot_t *s;
    int ret = CONN_OK;
    uint32_t now;
    if ((hdr_len & 3) || hdr_len > CONN_MAX_HDR || data_len > (1u << 20) + 60 ||
        (data_len && data == NULL))
        return CONN_EINVAL;
    now = c->ops.now_us(c->ops.ctx);
    enter(c);
    s = find_slot(c, id);
    if (s == NULL || s->sent || (s->state != SLOT_ACTIVE && s->state != SLOT_FAILED)) {
        ret = CONN_EINVAL;
        goto out;
    }
    if (s->state == SLOT_FAILED) {
        ret = s->err; /* session lost between post and send */
        goto out;
    }
    if (mutating && c->mut_busy) {
        ret = CONN_EBUSY; /* R13 */
        goto out;
    }
    if (!outstanding(c))
        c->last_rx_us = now; /* the stall clock starts now */
    memcpy(s->hdr, hdr, hdr_len);
    s->hdr_len = (uint8_t)hdr_len;
    s->data = (const uint8_t *)data;
    s->data_len = data_len;
    s->mutating = mutating ? 1 : 0;
    s->sent = 1;
    s->order = c->next_order++;
    s->tx_off = 0;
    s->tx_first = 1;
    s->tx_pending = 1;
    if (mutating)
        c->mut_busy = 1;
    c->pending_wake |= CONN_WAKE_NET;
out:
    leave(c);
    return ret;
}

static void release(conn_t *c, conn_slot_t *s)
{
    if (s->tx_unacked) {
        s->state = SLOT_ZOMBIE;
        s->tx_pending = 0;
    } else {
        s->state = SLOT_FREE;
        c->pending_wake |= CONN_WAKE_CONN; /* a slot freed */
    }
}

int conn_take(conn_t *c, uint32_t id, uint32_t *rhdr_len)
{
    conn_slot_t *s;
    int ret;
    enter(c);
    s = find_slot(c, id);
    if (s == NULL || s->state == SLOT_ZOMBIE) {
        ret = CONN_EINVAL;
    } else if (s->pins || s->state == SLOT_ACTIVE) {
        ret = CONN_EAGAIN;
    } else if (s->state == SLOT_DONE && s->data_len && s->tx_unacked) {
        /* Keep the caller's request data until every packet is ACKed. */
        ret = CONN_EAGAIN;
    } else {
        if (s->state == SLOT_DONE) {
            ret = s->err ? s->err : (int)s->rx_end;
            if (rhdr_len)
                *rhdr_len = s->rhdr_got;
        } else {
            ret = s->err;
            if (rhdr_len)
                *rhdr_len = 0;
        }
        release(c, s);
    }
    leave(c);
    return ret;
}

int conn_cancel(conn_t *c, uint32_t id)
{
    conn_slot_t *s;
    int ret = CONN_OK;
    enter(c);
    s = find_slot(c, id);
    if (s == NULL || s->state == SLOT_ZOMBIE) {
        ret = CONN_EINVAL;
        goto out;
    }
    if (s->pins) {
        ret = CONN_EBUSY;
        goto out;
    }
    if (s->state == SLOT_ACTIVE) {
        done_add(c, id);
        if (s->mutating && s->sent) {
            /* R13 still holds until the server is done with it: keep
             * mut_busy until its reply is discarded or a reset. */
            c->mut_cancel = 1;
            c->mut_cancel_id = id;
        }
    }
    s->tx_empty = 1;
    release(c, s);
out:
    leave(c);
    return ret;
}

int conn_slot_of(conn_t *c, uint32_t id)
{
    conn_slot_t *s;
    int r;
    enter(c);
    s = find_slot(c, id);
    r = s ? slot_index(c, s) : CONN_EINVAL;
    leave(c);
    return r;
}

uint32_t conn_session_gen(conn_t *c)
{
    return c->session_gen;
}

void conn_get_stats(conn_t *c, conn_stats_t *st)
{
    enter(c);
    *st = c->st;
    st->srtt_us = c->rto.srtt_us;
    st->rto_us = rto_get_us(&c->rto);
    st->payload = c->payload;
    st->peer_ip = c->peer_ip;
    st->have_peer = c->have_peer;
    st->epoch = c->epoch;
    st->state = c->state;
    leave(c);
}
