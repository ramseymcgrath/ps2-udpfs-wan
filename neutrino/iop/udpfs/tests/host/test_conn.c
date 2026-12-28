/* Deterministic tests of the v2 connection core (src/v2/conn.c) with fake
 * ops: virtual clock, captured datagrams, injected server packets. */
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "conn.h"

#define SRV_IP    0x7F000002u
#define SRV_PORT  63977
#define DISC_IP   0xFFFFFFFFu
#define DISC_PORT 62976

typedef struct
{
    uint32_t ip;
    uint16_t port;
    uint32_t len;
    uint8_t b[1600];
} dgram_t;

static uint32_t now;
static dgram_t sent[512];
static int nsent;
static uint32_t woke;
static int locked;
static conn_t C;
static void (*copy_hook)(void);

static int f_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *hdr, uint32_t hlen,
                  const void *data, uint32_t dlen)
{
    dgram_t *d = &sent[nsent < 511 ? nsent++ : 511];
    (void)ctx;
    CHECK(!locked);
    d->ip = ip;
    d->port = port;
    d->len = hlen + dlen;
    memcpy(d->b, hdr, hlen);
    if (data)
        memcpy(d->b + hlen, data, dlen);
    else
        memset(d->b + hlen, 0, dlen);
    return 0;
}
static uint32_t f_now(void *ctx)
{
    (void)ctx;
    return now;
}
static void f_wake(void *ctx, uint32_t bits)
{
    (void)ctx;
    CHECK(!locked);
    woke |= bits;
}
static void f_copy(void *ctx, void *rx, uint32_t off, void *dst, uint32_t len)
{
    (void)ctx;
    CHECK(!locked);
    if (copy_hook)
        copy_hook();
    memcpy(dst, (const uint8_t *)rx + off, len);
}
static void f_lock(void *ctx)
{
    (void)ctx;
    CHECK(!locked);
    locked = 1;
}
static void f_unlock(void *ctx)
{
    (void)ctx;
    CHECK(locked);
    locked = 0;
}

static const conn_ops_t OPS = {NULL, f_send, f_now, f_wake, f_copy, f_lock, f_unlock};

static void rx(const uint8_t *b, uint32_t len, uint32_t ip, uint16_t port)
{
    conn_rx(&C, (void *)b, b, len < 22 ? len : 22, len, ip, port);
}

static void hello_ack(uint8_t epoch, uint16_t p, int resumed)
{
    static uint8_t b[1600];
    w2_hello_t h;
    memset(&h, 0, sizeof(h));
    h.ack = 1;
    h.service_id = W2_SERVICE_ID;
    h.version = W2_VERSION;
    h.session_id = C.session_id;
    h.max_payload = p;
    h.flags = resumed ? W2_HELLO_FLAG_RESUMED : 0;
    h.epoch = epoch;
    h.pad_len = (uint32_t)p - 8;
    memset(b, 0, sizeof(b));
    w2_hello_encode(b, &h);
    rx(b, W2_DATA_HDR_LEN + p, SRV_IP, SRV_PORT);
}

/* One server DATA packet (reply). */
static void data(uint16_t seq, uint32_t id, uint32_t off, const void *payload, uint16_t n, uint8_t flags,
                 const void *ahdr, uint8_t words)
{
    uint8_t b[1600];
    w2_data_t d;
    uint32_t l;
    d.seq = seq;
    d.request_id = id;
    d.epoch = C.epoch;
    d.offset = off;
    d.data_len = n;
    d.hdr_words = words;
    d.flags = flags;
    l = (uint32_t)w2_data_encode(b, &d);
    if (words) {
        memcpy(b + l, ahdr, words * 4u);
        l += words * 4u;
    }
    if (n)
        memcpy(b + l, payload, n);
    rx(b, l + n, SRV_IP, SRV_PORT);
}

static void poll_at(uint32_t t)
{
    now = t;
    conn_poll(&C);
}

/* Epoch and payload of the last HELLO sent. Returns its index or -1. */
static int last_hello(uint8_t *epoch, uint16_t *p)
{
    int i;
    for (i = nsent - 1; i >= 0; i--) {
        w2_hello_t h;
        if (w2_hello_decode(sent[i].b, sent[i].len, &h) == W2_OK && !h.ack) {
            if (epoch)
                *epoch = h.epoch;
            if (p)
                *p = h.max_payload;
            return i;
        }
    }
    return -1;
}

static void up(void)
{
    uint8_t e;
    uint16_t p;
    memset(&C, 0, sizeof(C));
    nsent = 0;
    now = 1000;
    conn_init(&C, &OPS, 0x12345678, 200, DISC_IP, DISC_PORT);
    conn_start(&C, 0);
    poll_at(1000);
    CHECK(last_hello(&e, &p) >= 0);
    CHECK_EQ(p, 1408);
    hello_ack(e, p, 0);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    nsent = 0;
}

/* Count ACKs sent since index from whose trigger is seq. */
static int acks_for(int from, uint16_t seq)
{
    int i, n = 0;
    for (i = from; i < nsent; i++) {
        w2_ack_t a;
        if (w2_ack_decode(sent[i].b, sent[i].len, &a) == W2_OK && a.seq == seq)
            n++;
    }
    return n;
}

static uint32_t cancel_id;
static int cancel_rc;
static void hook_cancel(void)
{
    cancel_rc = conn_cancel(&C, cancel_id);
}

static void test_cancel_pinned_and_late_data(void)
{
    static uint8_t buf[4096], payload[1000];
    uint8_t rh[16], ah[8] = {0x26, 0, 0, 0, 0, 0, 0, 0};
    uint32_t id, rl;
    int i0;
    up();
    memset(payload, 0xAB, sizeof(payload));
    CHECK(conn_post(&C, buf, sizeof(buf), rh, sizeof(rh), &id) >= 0);
    CHECK_EQ(conn_send(&C, id, ah, 8, NULL, 0, 0), CONN_OK);
    poll_at(2000);
    /* cancel from inside the copy: the slot is pinned -> EBUSY */
    cancel_id = id;
    cancel_rc = 99;
    copy_hook = hook_cancel;
    data(1, id, 0, payload, 1000, W2_FLAG_FIRST, ah, 2);
    copy_hook = NULL;
    CHECK_EQ(cancel_rc, CONN_EBUSY);
    CHECK_EQ(buf[0], 0xAB); /* that copy completed */
    CHECK_EQ(conn_cancel(&C, id), CONN_OK);
    CHECK_EQ(conn_take(&C, id, &rl), CONN_EINVAL);
    /* late DATA for the canceled id: ACKed, never written */
    memset(buf, 0, sizeof(buf));
    i0 = nsent;
    data(2, id, 1000, payload, 1000, W2_FLAG_FIN, NULL, 0);
    poll_at(3000);
    CHECK_EQ(buf[1000], 0);
    CHECK_EQ(acks_for(i0, 2), 1);
    CHECK(C.st.discarded >= 1);
    /* DATA for an id never posted: dropped, not ACKed */
    i0 = nsent;
    data(3, 0x777, 0, payload, 10, W2_FLAG_FIRST | W2_FLAG_FIN, NULL, 0);
    poll_at(30000);
    CHECK_EQ(acks_for(i0, 3), 0);
    CHECK_EQ(C.st.unposted, 1);
}

static void test_fin_past_buffer(void)
{
    uint8_t buf[4], payload[4] = {0};
    uint32_t id;
    up();
    CHECK(conn_post(&C, buf, sizeof(buf), NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, payload, sizeof(payload), NULL, 0, 0), CONN_OK);
    poll_at(now);
    /* Overlapping fragments count eight bytes but both fit the buffer. */
    data(1, id, 0, payload, 4, W2_FLAG_FIRST, NULL, 0);
    data(2, id, 0, payload, 4, 0, NULL, 0);
    data(3, id, 8, NULL, 0, W2_FLAG_FIN, NULL, 0);
    CHECK_EQ(conn_take(&C, id, NULL), CONN_ESHORT);
}

static void test_request_id_wrap(void)
{
    uint32_t a, b, c2;
    up();
    C.next_id = W2_MAX_REQUEST_ID; /* 0xFFFFFF */
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &a) >= 0);
    CHECK_EQ(a, 0xFFFFFF);
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &b) >= 0);
    CHECK_EQ(b, 1); /* wrapped, 0 skipped */
    /* an id still in use is skipped */
    C.next_id = 1;
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &c2) >= 0);
    CHECK_EQ(c2, 2);
    CHECK_EQ(conn_cancel(&C, a), CONN_OK);
    CHECK_EQ(conn_cancel(&C, b), CONN_OK);
    CHECK_EQ(conn_cancel(&C, c2), CONN_OK);
}

static void test_settle_adopt(void)
{
    uint8_t e1, e2;
    uint16_t p1, p2;
    memset(&C, 0, sizeof(C));
    nsent = 0;
    conn_init(&C, &OPS, 0xCAFE, 10, DISC_IP, DISC_PORT);
    conn_start(&C, 0);
    poll_at(1000);
    last_hello(&e1, &p1);
    poll_at(1000 + 300000);
    last_hello(&e2, &p2);
    CHECK_EQ(p1, 1408);
    CHECK_EQ(p2, 1280);
    CHECK_EQ((uint8_t)(e2 - e1), 1);
    /* only the older probe answered: settle one interval */
    hello_ack(e1, p1, 0);
    CHECK_EQ(conn_state(&C), CONN_S_PROBING);
    /* an answer with the wrong echoed size is ignored */
    hello_ack(e2, 1152, 0);
    CHECK_EQ(conn_state(&C), CONN_S_PROBING);
    poll_at(now + 200000);
    CHECK_EQ(conn_state(&C), CONN_S_PROBING);
    poll_at(now + 150000);
    /* settled on e1, but probe e2 may have reached the server: confirm with
     * a HELLO past every probe (e2 + 1) at e1's payload, not adopt e1 */
    CHECK_EQ(conn_state(&C), CONN_S_PROBING);
    {
        uint8_t ec;
        uint16_t pc;
        last_hello(&ec, &pc);
        CHECK_EQ(ec, (uint8_t)(e2 + 1));
        CHECK_EQ(pc, 1408);
        /* repeated each interval until answered, and a late e1 answer is ignored */
        poll_at(now + 300000);
        last_hello(&ec, &pc);
        CHECK_EQ(ec, (uint8_t)(e2 + 1));
        hello_ack(e1, 1408, 0);
        CHECK_EQ(conn_state(&C), CONN_S_PROBING);
        hello_ack(ec, pc, 1); /* resumed flag ignored: initial connect */
        CHECK_EQ(conn_state(&C), CONN_S_UP);
        CHECK_EQ(C.payload, 1408);
        CHECK_EQ(C.epoch, (uint8_t)(e2 + 1));
        CHECK_EQ(C.st.sessions_lost, 0);
    }
    /* newest answered -> adopt at once */
    memset(&C, 0, sizeof(C));
    nsent = 0;
    now = 1000;
    conn_init(&C, &OPS, 0xCAFF, 10, DISC_IP, DISC_PORT);
    conn_start(&C, 0);
    poll_at(1000);
    poll_at(1000 + 300000);
    last_hello(&e2, &p2);
    hello_ack(e2, p2, 0);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    CHECK_EQ(C.payload, 1280);
}

/* Get a request outstanding and let it stall into RESUMING. */
static uint32_t stall_with_request(uint8_t *buf, uint32_t cap, int mutating)
{
    uint8_t ah[8] = {0x14, 0, 0, 0, 0, 0, 0, 0};
    uint32_t id;
    up();
    CHECK(conn_post(&C, buf, cap, NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, ah, 8, NULL, 0, mutating), CONN_OK);
    poll_at(2000);
    /* nothing from the server: the request is retransmitted on RTO, then
     * the stall fires after max(2 s, min(4 RTO, 3 s)) = 3 s at RTO 1 s+ */
    for (now = 2000; conn_state(&C) == CONN_S_UP && now < 10000000;)
        poll_at(now + 10000);
    CHECK_EQ(conn_state(&C), CONN_S_RESUMING);
    return id;
}

static void test_resume_pacing_stepdown_epoch_cap(void)
{
    static uint8_t buf[64];
    uint8_t e0, e;
    uint16_t p;
    uint32_t t0;
    int i, i0, peer = 0, disc = 0;
    stall_with_request(buf, sizeof(buf), 0);
    e0 = C.epoch;
    t0 = now;
    /* first round (sent when the stall fired): unicast only. up() cleared
     * the probe HELLOs, so every HELLO so far is a resume HELLO. */
    i0 = 0;
    poll_at(t0 + 1000);
    for (i = i0; i < nsent; i++)
        if (sent[i].b[0] == W2_T_HELLO)
            *(sent[i].ip == DISC_IP ? &disc : &peer) += 1;
    CHECK_EQ(peer, 1);
    CHECK_EQ(disc, 0);
    /* next round: unicast + discovery */
    peer = disc = 0;
    i0 = nsent;
    poll_at(t0 + 301000);
    for (i = i0; i < nsent; i++)
        if (sent[i].b[0] == W2_T_HELLO)
            *(sent[i].ip == DISC_IP ? &disc : &peer) += 1;
    CHECK_EQ(peer, 1);
    CHECK_EQ(disc, 1);
    last_hello(&e, &p);
    CHECK_EQ((uint8_t)(e - e0), 1);
    CHECK_EQ(p, 1408);
    /* every 3 s: next payload in the cycle, epoch + 1 */
    poll_at(t0 + 3000000 + 100000);
    last_hello(&e, &p);
    CHECK_EQ(p, 1280);
    CHECK_EQ((uint8_t)(e - e0), 2);
    poll_at(t0 + 6000000 + 100000);
    last_hello(&e, &p);
    CHECK_EQ(p, 1152);
    poll_at(t0 + 9000000 + 100000);
    last_hello(&e, &p);
    CHECK_EQ(p, 1408); /* cycles, not pinned at 1152 */
    CHECK_EQ((uint8_t)(e - e0), 4);
    /* the epoch advance is capped at + 8 past the adopted epoch */
    for (now = t0 + 9100000; now < t0 + 60000000;)
        poll_at(now + 100000);
    last_hello(&e, &p);
    CHECK_EQ((uint8_t)(e - e0), CONN_RESUME_MAX_ADVANCE);
    /* answering the current HELLO resumes */
    hello_ack(e, p, 1);
    poll_at(now + 400000);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    CHECK_EQ(C.epoch, e);
    CHECK_EQ(C.payload, p);
}

static void test_rto_after_idle(void)
{
    uint8_t hdr[8] = {0};
    uint32_t id;
    up();
    now += 40u * 60 * 1000000;
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, hdr, sizeof(hdr), NULL, 0, 0), CONN_OK);
    poll_at(now);
    poll_at(now + RTO_INITIAL_US - 1);
    CHECK_EQ(C.st.retx, 0);
    poll_at(now + 1);
    CHECK_EQ(C.st.retx, 1);
    CHECK_EQ(C.st.stalls, 0);
}

static void test_long_resume(void)
{
    static const uint16_t sizes[] = {1408, 1280, 1152};
    static const int steps[] = {256, 718, 1441};
    uint8_t buf[64], e = 0;
    uint16_t p = 0;
    int i, round;
    for (i = 0; i < 3; i++) {
        stall_with_request(buf, sizeof(buf), 0);
        for (round = 1; round <= steps[i] * 10 + 2; round++) {
            nsent = 0;
            poll_at(now + CONN_HELLO_INTERVAL_US);
            CHECK(last_hello(&e, &p) >= 0);
            CHECK_EQ(p, sizes[(round / 10) % 3]);
        }
        CHECK_EQ(p, 1280);
        hello_ack(e, 1280, 1);
        poll_at(now + CONN_HELLO_INTERVAL_US);
        CHECK_EQ(conn_state(&C), CONN_S_UP);
        CHECK_EQ(C.payload, 1280);
    }
}

static void test_hold_then_lost(void)
{
    static uint8_t buf[64];
    uint8_t e;
    uint16_t p;
    uint32_t id, rl;
    id = stall_with_request(buf, sizeof(buf), 0);
    poll_at(now + 1000);
    last_hello(&e, &p);
    hello_ack(e, p, 1); /* resumed = 1: held */
    CHECK_EQ(conn_state(&C), CONN_S_RESUMING);
    poll_at(now + 100000);
    CHECK_EQ(conn_state(&C), CONN_S_RESUMING);
    hello_ack(e, p, 0); /* a resumed = 0 for the same epoch wins */
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    CHECK_EQ(conn_take(&C, id, &rl), CONN_ESESSION);
    CHECK_EQ(C.st.sessions_lost, 1);
    CHECK_EQ(conn_session_gen(&C), 1);
}

static void test_hold_then_reissue(void)
{
    static uint8_t buf[64];
    uint8_t e, ah[8] = {0x26, 0, 0, 0, 3, 0, 0, 0};
    uint16_t p;
    uint32_t id, rl;
    int i, i0, reissued = 0;
    id = stall_with_request(buf, sizeof(buf), 0);
    poll_at(now + 1000);
    last_hello(&e, &p);
    hello_ack(e, p, 1);
    i0 = nsent;
    poll_at(now + 310000);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    for (i = i0; i < nsent; i++) {
        w2_data_t d;
        if (w2_data_decode(sent[i].b, sent[i].len, &d) == W2_OK && d.request_id == id && d.seq == 1 &&
            d.epoch == e)
            reissued++;
    }
    CHECK_EQ(reissued, 1);
    data(1, id, 0, "abc", 3, W2_FLAG_FIRST | W2_FLAG_FIN, ah, 2);
    CHECK_EQ(conn_take(&C, id, &rl), 3);
    CHECK_EQ(memcmp(buf, "abc", 3), 0);
}

static void test_cancel_keeps_r13(void)
{
    uint8_t ah[8] = {0x16, 0, 0, 0, 0, 0, 0, 0}, rh[8] = {0x18, 0, 0, 0, 0, 0, 0, 0};
    uint32_t a, b;
    up();
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &a) >= 0);
    CHECK_EQ(conn_send(&C, a, ah, 8, NULL, 0, 1), CONN_OK);
    poll_at(2000);
    CHECK_EQ(conn_cancel(&C, a), CONN_OK);
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &b) >= 0);
    CHECK_EQ(conn_send(&C, b, ah, 8, NULL, 0, 1), CONN_EBUSY); /* still R13-busy */
    woke = 0;
    data(1, a, 0, NULL, 0, W2_FLAG_FIRST | W2_FLAG_FIN, rh, 2); /* its reply, discarded */
    CHECK(woke & CONN_WAKE_CONN);
    CHECK_EQ(conn_send(&C, b, ah, 8, NULL, 0, 1), CONN_OK);
}

/* One server ACK (any epoch). */
static void srv_ack(uint8_t epoch, uint16_t trig, uint16_t cum)
{
    uint8_t b[64];
    w2_ack_t a;
    memset(&a, 0, sizeof(a));
    a.seq = trig;
    a.cum = cum;
    a.rwnd = W2_MAX_WINDOW;
    a.epoch = epoch;
    rx(b, (uint32_t)w2_ack_encode(b, &a), SRV_IP, SRV_PORT);
}

/* Stale-epoch ACKs from the peer do not hold off stall detection. */
static void test_stale_epoch_does_not_delay_stall(void)
{
    uint8_t ah[8] = {0x14, 0, 0, 0, 0, 0, 0, 0};
    uint32_t id, t0;
    up();
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, ah, 8, NULL, 0, 0), CONN_OK);
    t0 = now;
    poll_at(t0 + 1000);
    for (now = t0 + 1000; conn_state(&C) == CONN_S_UP && now < t0 + 10000000;) {
        srv_ack((uint8_t)(C.epoch - 1), 0, 0);
        poll_at(now + 50000);
    }
    CHECK_EQ(conn_state(&C), CONN_S_RESUMING);
    CHECK(now - t0 <= CONN_STALL_CAP_US + 100000);
    CHECK(C.st.stale_epoch > 0);
}

/* A write's reply arrives, but the ACK of its data is lost and the server
 * restarts. The write must still finish. */
static void test_done_write_with_dead_session(void)
{
    static uint8_t block[512];
    uint8_t ah[8] = {0x16, 0, 0, 0, 0, 0, 0, 0}, rh[8] = {0x18, 0, 0, 0, 0, 0, 0, 0}, rb[8], e;
    uint16_t p;
    uint32_t id, rl, t0;
    up();
    CHECK(conn_post(&C, NULL, 0, rb, sizeof(rb), &id) >= 0);
    CHECK_EQ(conn_send(&C, id, ah, 8, block, sizeof(block), 1), CONN_OK);
    t0 = now;
    poll_at(t0 + 1000);
    data(1, id, 0, NULL, 0, W2_FLAG_FIRST | W2_FLAG_FIN, rh, 2);
    CHECK_EQ(conn_take(&C, id, &rl), CONN_EAGAIN); /* block may be sent again */
    while (conn_state(&C) == CONN_S_UP && now < t0 + 10000000)
        poll_at(now + 50000);
    CHECK_EQ(conn_state(&C), CONN_S_RESUMING);
    poll_at(now + 1000);
    last_hello(&e, &p);
    hello_ack(e, p, 0);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    CHECK_EQ(conn_take(&C, id, &rl), 0);
    CHECK_EQ(rl, 8);
}

/* A resume that settled on 1152, then the request completes. */
static uint32_t degraded_idle(void)
{
    static uint8_t buf[64];
    uint8_t e, ah[8] = {0x26, 0, 0, 0, 3, 0, 0, 0};
    uint16_t p = 0;
    uint32_t id, rl;
    id = stall_with_request(buf, sizeof(buf), 0);
    while (p != 1152) {
        poll_at(now + 100000);
        last_hello(&e, &p);
    }
    hello_ack(e, p, 1);
    poll_at(now + 310000);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    CHECK_EQ(C.payload, 1152);
    CHECK_EQ(C.ceil_p, 1408);
    data(1, id, 0, "abc", 3, W2_FLAG_FIRST | W2_FLAG_FIN, ah, 2);
    srv_ack(C.epoch, 1, 1);
    CHECK_EQ(conn_take(&C, id, &rl), 3);
    poll_at(now + 1000);
    return now;
}

/* After a degraded resume, one HELLO goes out at the old payload once the
 * link is healthy and idle. Request packets wait for its answer, and an
 * answer is adopted. */
static void test_reprobe_up_answered(void)
{
    uint8_t e, e0, ah[8] = {0x14, 0, 0, 0, 0, 0, 0, 0};
    uint16_t p;
    uint32_t t0 = degraded_idle(), id;
    int i, i0, n;
    e0 = C.epoch;
    i0 = nsent;
    poll_at(t0 + CONN_UPPROBE_US - 100000);
    CHECK_EQ(C.upprobing, 0);
    CHECK(last_hello(NULL, NULL) < i0); /* not yet */
    poll_at(t0 + CONN_UPPROBE_US + 1000);
    poll_at(now + 1000);
    CHECK_EQ(C.upprobing, 1);
    i = last_hello(&e, &p);
    CHECK(i >= i0);
    CHECK_EQ(e, (uint8_t)(e0 + 1));
    CHECK_EQ(p, 1408);
    CHECK_EQ(sent[i].ip, SRV_IP);
    CHECK_EQ(sent[i].len, W2_DATA_HDR_LEN + 1408u);
    /* exactly one probe HELLO */
    for (n = 0, i = i0; i < nsent; i++)
        n += sent[i].b[0] == W2_T_HELLO;
    CHECK_EQ(n, 1);
    /* a request posted meanwhile waits */
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, ah, 8, NULL, 0, 0), CONN_OK);
    i0 = nsent;
    poll_at(now + 100000);
    CHECK_EQ(nsent, i0);
    /* a wrong-size answer is ignored, the right one is adopted */
    hello_ack(e, 1280, 1);
    CHECK_EQ(C.payload, 1152);
    hello_ack(e, 1408, 1);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    CHECK_EQ(C.payload, 1408);
    CHECK_EQ(C.epoch, e);
    CHECK_EQ(C.upprobing, 0);
    CHECK_EQ(C.st.upprobe_ok, 1);
    CHECK_EQ(C.st.sessions_lost, 0);
    poll_at(now + 1000);
    for (n = 0, i = i0; i < nsent; i++) {
        w2_data_t d;
        if (w2_data_decode(sent[i].b, sent[i].len, &d) == W2_OK && d.request_id == id && d.seq == 1 &&
            d.epoch == e)
            n++;
    }
    CHECK_EQ(n, 1);
    /* back at the ceiling: no further probes */
    conn_cancel(&C, id);
    srv_ack(C.epoch, 1, 1);
    i0 = nsent;
    poll_at(now + 4 * CONN_UPPROBE_US);
    poll_at(now + 4 * CONN_UPPROBE_US);
    CHECK(last_hello(NULL, NULL) < i0);
}

/* An unanswered re-probe releases the held request at the old epoch and
 * backs off. A resumed = 0 answer is a session loss (R14b). */
static void test_reprobe_up_unanswered_and_lost(void)
{
    uint8_t e, e0, ah[8] = {0x14, 0, 0, 0, 0, 0, 0, 0};
    uint16_t p;
    uint32_t t0 = degraded_idle(), id, t1, rl;
    int i, i0, n;
    e0 = C.epoch;
    poll_at(t0 + CONN_UPPROBE_US + 1000);
    CHECK_EQ(C.upprobing, 1);
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, ah, 8, NULL, 0, 0), CONN_OK);
    i0 = nsent;
    poll_at(now + CONN_UPPROBE_WAIT_MAX_US + 1000);
    poll_at(now + 1000);
    CHECK_EQ(C.upprobing, 0);
    CHECK_EQ(C.payload, 1152);
    CHECK_EQ(C.epoch, e0);
    for (n = 0, i = i0; i < nsent; i++) {
        w2_data_t d;
        if (w2_data_decode(sent[i].b, sent[i].len, &d) == W2_OK && d.request_id == id && d.epoch == e0)
            n++;
    }
    CHECK_EQ(n, 1); /* released at the old epoch */
    /* finish it */
    data(2, id, 0, NULL, 0, W2_FLAG_FIRST | W2_FLAG_FIN, ah, 2);
    srv_ack(C.epoch, 2, 2);
    CHECK(conn_take(&C, id, &rl) >= 0);
    /* backoff: the next attempt only after 2 x CONN_UPPROBE_US */
    t1 = now;
    i0 = nsent;
    poll_at(t1 + CONN_UPPROBE_US + 1000);
    CHECK_EQ(C.upprobing, 0);
    poll_at(t1 + 2 * CONN_UPPROBE_US + 1000);
    CHECK_EQ(C.upprobing, 1);
    last_hello(&e, &p);
    CHECK_EQ(e, (uint8_t)(e0 + 1));
    CHECK_EQ(C.st.upprobes, 2);
    /* resumed = 0: the server lost the session */
    hello_ack(e, 1408, 0);
    CHECK_EQ(conn_state(&C), CONN_S_UP);
    CHECK_EQ(C.payload, 1408);
    CHECK_EQ(C.st.sessions_lost, 1);
    CHECK_EQ(conn_session_gen(&C), 1);
}

/* A connection that never had a larger payload never re-probes. */
static void test_no_reprobe_at_ceiling(void)
{
    int i0;
    up();
    i0 = nsent;
    poll_at(now + 3 * CONN_UPPROBE_US);
    poll_at(now + 3 * CONN_UPPROBE_US);
    CHECK_EQ(C.st.upprobes, 0);
    CHECK(last_hello(NULL, NULL) < i0);
}

/* Idle while UP: one ACK to the peer every CONN_KEEPALIVE_US, none sooner,
 * and none at all before the connection is up. */
static void test_keepalive(void)
{
    conn_stats_t st;
    uint32_t t0;
    uint8_t type;
    uint16_t seq;
    int i;

    up();
    t0 = now;
    for (i = 1; i < 20; i++) /* 19 s: nothing */
        poll_at(t0 + (uint32_t)i * 1000000u);
    CHECK_EQ(nsent, 0);
    poll_at(t0 + CONN_KEEPALIVE_US);
    CHECK_EQ(nsent, 1);
    CHECK_EQ(sent[0].ip, SRV_IP);
    CHECK_EQ(sent[0].port, SRV_PORT);
    CHECK_EQ(sent[0].len, W2_ACK_LEN);
    CHECK(w2_peek(sent[0].b, sent[0].len, &type, &seq) == W2_OK && type == W2_T_ACK);
    /* the timer restarts from the keepalive itself */
    poll_at(t0 + CONN_KEEPALIVE_US + 19000000u);
    CHECK_EQ(nsent, 1);
    poll_at(t0 + 2 * CONN_KEEPALIVE_US);
    CHECK_EQ(nsent, 2);
    conn_get_stats(&C, &st);
    CHECK_EQ(st.keepalives, 2);

    /* not connected: only HELLOs, however long it takes */
    memset(&C, 0, sizeof(C));
    nsent = 0;
    now = 1000;
    conn_init(&C, &OPS, 0x12345678, 200, DISC_IP, DISC_PORT);
    conn_start(&C, 0);
    for (i = 0; i < 60; i++)
        poll_at(1000 + (uint32_t)i * 1000000u);
    conn_get_stats(&C, &st);
    CHECK_EQ(st.keepalives, 0);
    for (i = 0; i < nsent; i++)
        CHECK(w2_peek(sent[i].b, sent[i].len, &type, &seq) == W2_OK && type == W2_T_HELLO);
}

/* The mtu= argument: a value the packets can't have is moved into range. */
static void test_payload_hint_range(void)
{
    static const uint16_t in[] = {1, 7, 8, 31, 511, 512, 1281, 1408, 1409, 65535};
    static const uint16_t want[] = {512, 512, 512, 512, 512, 512, 1280, 1408, 1408, 1408};
    uint32_t i;
    for (i = 0; i < sizeof(in) / sizeof(in[0]); i++) {
        w2_hello_t h;
        memset(&C, 0, sizeof(C));
        nsent = 0;
        now = 1000;
        conn_init(&C, &OPS, 0x12345678, 200, DISC_IP, DISC_PORT);
        conn_start(&C, in[i]);
        poll_at(1000);
        CHECK(nsent > 0 && w2_hello_decode(sent[0].b, sent[0].len, &h) == W2_OK);
        CHECK_EQ(h.max_payload, want[i]);
        CHECK_EQ(h.pad_len, want[i] - 8u);
        CHECK_EQ(sent[0].len, 14u + want[i]);
    }
}

static void test_payload_hint_fallback(void)
{
    static const uint16_t sizes[] = {1344, 1280, 1152, 1344};
    uint8_t e = 0, hdr[8] = {0};
    uint16_t p = 0;
    uint32_t id;
    int i;
    nsent = now = 0;
    conn_init(&C, &OPS, 123, 1, DISC_IP, DISC_PORT);
    conn_start(&C, 1281);
    CHECK_EQ(C.nsizes, 2);
    conn_start(&C, 1347);
    for (i = 0; i < 4; i++) {
        poll_at(now + CONN_HELLO_INTERVAL_US);
        CHECK(last_hello(&e, &p) >= 0);
        CHECK_EQ(p, sizes[i]);
    }
    hello_ack(e, p, 0);
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, hdr, sizeof(hdr), NULL, 0, 0), CONN_OK);
    poll_at(now);
    poll_at(now + CONN_STALL_CAP_US);
    CHECK_EQ(conn_state(&C), CONN_S_RESUMING);
    for (i = 0; i < 4; i++) {
        CHECK(last_hello(&e, &p) >= 0);
        CHECK_EQ(p, sizes[i]);
        poll_at(now + CONN_REPROBE_US);
    }
}

/* Request app headers: up to CONN_MAX_HDR (32) bytes go out byte-identical
 * (8 words), anything longer is refused before it is queued. */
static void test_req_hdr_limit(void)
{
    static uint8_t buf[64];
    uint8_t rh[16], ah[CONN_MAX_HDR + 4];
    uint32_t id, i;
    w2_data_t d;
    up();
    for (i = 0; i < sizeof(ah); i++)
        ah[i] = (uint8_t)(0x40 + i);
    CHECK(conn_post(&C, buf, sizeof(buf), rh, sizeof(rh), &id) >= 0);
    CHECK_EQ(conn_send(&C, id, ah, CONN_MAX_HDR + 4, NULL, 0, 0), CONN_EINVAL);
    CHECK_EQ(conn_send(&C, id, ah, CONN_MAX_HDR, NULL, 0, 0), CONN_OK);
    poll_at(2000);
    CHECK_EQ(nsent, 1);
    CHECK(w2_data_decode(sent[0].b, sent[0].len, &d) == W2_OK);
    CHECK_EQ(d.hdr_words, CONN_MAX_HDR / 4);
    CHECK_EQ(d.flags, W2_FLAG_FIRST | W2_FLAG_FIN);
    CHECK_EQ(sent[0].len, W2_DATA_HDR_LEN + CONN_MAX_HDR);
    CHECK(memcmp(sent[0].b + W2_DATA_HDR_LEN, ah, CONN_MAX_HDR) == 0);
}

int main(void)
{
    RUN(test_keepalive);
    RUN(test_cancel_pinned_and_late_data);
    RUN(test_request_id_wrap);
    RUN(test_fin_past_buffer);
    RUN(test_settle_adopt);
    RUN(test_resume_pacing_stepdown_epoch_cap);
    RUN(test_long_resume);
    RUN(test_rto_after_idle);
    RUN(test_hold_then_lost);
    RUN(test_hold_then_reissue);
    RUN(test_cancel_keeps_r13);
    RUN(test_stale_epoch_does_not_delay_stall);
    RUN(test_reprobe_up_answered);
    RUN(test_reprobe_up_unanswered_and_lost);
    RUN(test_no_reprobe_at_ceiling);
    RUN(test_done_write_with_dead_session);
    RUN(test_payload_hint_range);
    RUN(test_payload_hint_fallback);
    RUN(test_req_hdr_limit);
    return DONE("test_conn");
}
