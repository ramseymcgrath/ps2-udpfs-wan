/* wire2: sizes, golden bytes from udpfsd/udprdma2/wire_test.go, parse rules. */
#include <string.h>
#include "check.h"
#include "wire2.h"

/* Compile-time length checks. */
typedef char hello_len_is_22[(W2_HELLO_LEN == 22) ? 1 : -1];
typedef char data_hdr_len_is_14[(W2_DATA_HDR_LEN == 14) ? 1 : -1];
typedef char ack_len_is_16[(W2_ACK_LEN == 16) ? 1 : -1];

static void test_sizes(void)
{
    uint8_t b[64];
    w2_hello_t h;
    w2_data_t d;
    w2_ack_t a;
    memset(&h, 0, sizeof(h));
    memset(&d, 0, sizeof(d));
    memset(&a, 0, sizeof(a));
    CHECK_EQ(w2_hello_encode(b, &h), 22);
    CHECK_EQ(w2_data_encode(b, &d), 14);
    CHECK_EQ(w2_ack_encode(b, &a), 16);
}

/* TestHelloGolden */
static void test_hello_golden(void)
{
    static const uint8_t want[] = {
        0x00, 0x00,
        0xF7, 0xF5, 0x02, 0x00, 0xD4, 0xC3, 0xB2, 0xA1, 0x80, 0x05,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };
    uint8_t b[sizeof(want)];
    w2_hello_t h, g;
    memset(&h, 0, sizeof(h));
    h.service_id = 0xF5F7;
    h.version = 2;
    h.session_id = 0xA1B2C3D4;
    h.max_payload = 1408;
    h.pad_len = 4;
    memset(b, 0xEE, sizeof(b));
    CHECK_EQ(w2_hello_encode(b, &h), W2_HELLO_LEN);
    memset(b + W2_HELLO_LEN, 0, h.pad_len);
    CHECK(memcmp(b, want, sizeof(want)) == 0);

    memset(&g, 0x55, sizeof(g));
    CHECK_EQ(w2_hello_decode(want, sizeof(want), &g), W2_OK);
    CHECK_EQ(g.ack, 0);
    CHECK_EQ(g.service_id, 0xF5F7);
    CHECK_EQ(g.version, 2);
    CHECK_EQ(g.session_id, 0xA1B2C3D4u);
    CHECK_EQ(g.max_payload, 1408);
    CHECK_EQ(g.flags, 0);
    CHECK_EQ(g.server_window, 0);
    CHECK_EQ(g.epoch, 0);
    CHECK_EQ(g.pad_len, 4);

    /* HELLO_ACK base */
    memset(&h, 0, sizeof(h));
    h.ack = 1;
    h.service_id = W2_SERVICE_ID;
    h.version = W2_VERSION;
    h.flags = 1;
    w2_hello_encode(b, &h);
    CHECK_EQ(b[0], 0x01);
    CHECK_EQ(b[1], 0x00);
    CHECK_EQ(w2_hello_decode(b, W2_HELLO_LEN, &g), W2_OK);
    CHECK_EQ(g.ack, 1);
    CHECK_EQ(g.flags, W2_HELLO_FLAG_RESUMED);
}

/* TestDataGolden */
static void test_data_golden(void)
{
    static const uint8_t app[] = {1, 2, 3, 4, 5, 6, 7, 8};
    static const uint8_t pl[] = {0xAA, 0xBB, 0xCC, 0xDD};
    static const uint8_t want[] = {
        0x32, 0x12,
        0x07, 0x00, 0x00, 0x00,
        0x00, 0x0B, 0x00, 0x00,
        0x04, 0x00,
        0x02, 0x02,
        1, 2, 3, 4, 5, 6, 7, 8,
        0xAA, 0xBB, 0xCC, 0xDD,
    };
    uint8_t b[sizeof(want)];
    w2_data_t d, g;
    memset(&d, 0, sizeof(d));
    d.seq = 0x123;
    d.request_id = 7;
    d.offset = 2816;
    d.data_len = sizeof(pl);
    d.hdr_words = 2;
    d.flags = W2_FLAG_FIRST;
    CHECK_EQ(w2_data_encode(b, &d), W2_DATA_HDR_LEN);
    memcpy(b + 14, app, sizeof(app));
    memcpy(b + 22, pl, sizeof(pl));
    CHECK(memcmp(b, want, sizeof(want)) == 0);

    memset(&g, 0x55, sizeof(g));
    CHECK_EQ(w2_data_decode(want, sizeof(want), &g), W2_OK);
    CHECK_EQ(g.seq, 0x123);
    CHECK_EQ(g.request_id, 7);
    CHECK_EQ(g.epoch, 0);
    CHECK_EQ(g.offset, 2816);
    CHECK_EQ(g.data_len, 4);
    CHECK_EQ(g.hdr_words, 2);
    CHECK_EQ(g.flags, W2_FLAG_FIRST);
}

/* TestAckGolden */
static void test_ack_golden(void)
{
    static const uint8_t want[] = {
        0x03, 0x00,
        0x02, 0x01, 0x04, 0x03,
        0x44, 0x33, 0x22, 0x11,
        0x88, 0x77, 0x66, 0x55,
        0x00, 0x00,
    };
    uint8_t b[sizeof(want)];
    w2_ack_t a, g;
    memset(&a, 0, sizeof(a));
    a.cum = 0x0102;
    a.rwnd = 0x0304;
    a.sack_lo = 0x11223344;
    a.sack_hi = 0x55667788;
    memset(b, 0xEE, sizeof(b));
    CHECK_EQ(w2_ack_encode(b, &a), W2_ACK_LEN);
    CHECK(memcmp(b, want, sizeof(want)) == 0);
    CHECK_EQ(w2_ack_decode(want, sizeof(want), &g), W2_OK);
    CHECK_EQ(g.seq, 0);
    CHECK_EQ(g.cum, 0x0102);
    CHECK_EQ(g.rwnd, 0x0304);
    CHECK_EQ(g.sack_lo, 0x11223344u);
    CHECK_EQ(g.sack_hi, 0x55667788u);
    CHECK_EQ(g.epoch, 0);
}

/* TestEpochGolden: nonzero epoch in HELLO, DATA and ACK. */
static void test_epoch_golden(void)
{
    static const uint8_t wantH[] = {
        0x00, 0x00,
        0xF7, 0xF5, 0x02, 0x00, 0xD4, 0xC3, 0xB2, 0xA1, 0x80, 0x05,
        0x00, 0x00, 0x00, 0x00, 0x7F, 0x00, 0x04, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };
    static const uint8_t wantD[] = {
        0x32, 0x12,
        0x0C, 0x0B, 0x0A, 0xE5,
        0x00, 0x0B, 0x00, 0x00,
        0x01, 0x00,
        0x00, 0x01,
        0xAA,
    };
    static const uint8_t wantA[] = {
        0x03, 0x00,
        0x02, 0x01, 0x04, 0x03,
        0x44, 0x33, 0x22, 0x11,
        0x88, 0x77, 0x66, 0x55,
        0xB7, 0x00,
    };
    uint8_t b[64];
    w2_hello_t h, gh;
    w2_data_t d, gd;
    w2_ack_t a, ga;

    memset(&h, 0, sizeof(h));
    h.service_id = 0xF5F7;
    h.version = 2;
    h.session_id = 0xA1B2C3D4;
    h.max_payload = 1408;
    h.epoch = 0x7F;
    h.pad_len = 4;
    memset(b, 0xEE, sizeof(b));
    w2_hello_encode(b, &h);
    memset(b + W2_HELLO_LEN, 0, 4);
    CHECK(memcmp(b, wantH, sizeof(wantH)) == 0);
    CHECK_EQ(w2_hello_decode(wantH, sizeof(wantH), &gh), W2_OK);
    CHECK_EQ(gh.epoch, 0x7F);
    CHECK_EQ(gh.pad_len, 4);

    memset(&d, 0, sizeof(d));
    d.seq = 0x123;
    d.request_id = 0x0A0B0C;
    d.epoch = 0xE5;
    d.offset = 2816;
    d.data_len = 1;
    d.flags = W2_FLAG_FIN;
    memset(b, 0xEE, sizeof(b));
    CHECK_EQ(w2_data_encode(b, &d), 14);
    b[14] = 0xAA;
    CHECK(memcmp(b, wantD, sizeof(wantD)) == 0);
    CHECK_EQ(w2_data_decode(wantD, sizeof(wantD), &gd), W2_OK);
    CHECK_EQ(gd.request_id, 0x0A0B0C);
    CHECK_EQ(gd.epoch, 0xE5);
    CHECK_EQ(gd.flags, W2_FLAG_FIN);
    CHECK_EQ(gd.data_len, 1);

    memset(&a, 0, sizeof(a));
    a.cum = 0x0102;
    a.rwnd = 0x0304;
    a.sack_lo = 0x11223344;
    a.sack_hi = 0x55667788;
    a.epoch = 0xB7;
    memset(b, 0xEE, sizeof(b));
    w2_ack_encode(b, &a);
    CHECK(memcmp(b, wantA, sizeof(wantA)) == 0);
    CHECK_EQ(w2_ack_decode(wantA, sizeof(wantA), &ga), W2_OK);
    CHECK_EQ(ga.epoch, 0xB7);
}

/* TestAckGoldenTriggerSeq (R9) */
static void test_ack_trigger_seq_golden(void)
{
    static const uint8_t want[] = {
        0xC3, 0xAB,
        0x02, 0x01, 0x04, 0x03,
        0x44, 0x33, 0x22, 0x11,
        0x88, 0x77, 0x66, 0x55,
        0x07, 0x00,
    };
    uint8_t b[16], typ = 0xFF;
    uint16_t seq = 0;
    w2_ack_t a, g;
    memset(&a, 0, sizeof(a));
    a.seq = 0xABC;
    a.cum = 0x0102;
    a.rwnd = 0x0304;
    a.sack_lo = 0x11223344;
    a.sack_hi = 0x55667788;
    a.epoch = 7;
    w2_ack_encode(b, &a);
    CHECK(memcmp(b, want, sizeof(want)) == 0);
    CHECK_EQ(w2_peek(want, sizeof(want), &typ, &seq), W2_OK);
    CHECK_EQ(typ, W2_T_ACK);
    CHECK_EQ(seq, 0xABC);
    CHECK_EQ(w2_ack_decode(want, sizeof(want), &g), W2_OK);
    CHECK_EQ(g.seq, 0xABC);
    CHECK_EQ(g.cum, 0x0102);
    CHECK_EQ(g.epoch, 7);
}

/* TestRoundTrip (DATA with seq 4095 and 24-bit request_id + epoch). */
static void test_round_trip(void)
{
    uint8_t b[64], typ;
    uint16_t seq;
    w2_data_t d, g;
    w2_hello_t h, gh;
    w2_ack_t a, ga;

    memset(&d, 0, sizeof(d));
    d.seq = 4095;
    d.request_id = 0xADBEEF;
    d.epoch = 0xDE;
    d.offset = 123456;
    d.hdr_words = 1;
    d.flags = W2_FLAG_FIRST | W2_FLAG_FIN;
    d.data_len = 5;
    CHECK_EQ(w2_data_encode(b, &d), 14);
    memcpy(b + 14, "\x09\x08\x07\x06hello", 9);
    CHECK_EQ(w2_peek(b, 23, &typ, &seq), W2_OK);
    CHECK_EQ(typ, W2_T_DATA);
    CHECK_EQ(seq, 4095);
    CHECK_EQ(w2_data_decode(b, 23, &g), W2_OK);
    CHECK_EQ(g.seq, 4095);
    CHECK_EQ(g.request_id, 0xADBEEF);
    CHECK_EQ(g.epoch, 0xDE);
    CHECK_EQ(g.offset, 123456);
    CHECK_EQ(g.hdr_words, 1);
    CHECK_EQ(g.flags, W2_FLAG_FIRST | W2_FLAG_FIN);
    CHECK_EQ(g.data_len, 5);

    memset(&h, 0, sizeof(h));
    h.service_id = W2_SERVICE_ID;
    h.version = W2_VERSION;
    h.session_id = 9;
    h.max_payload = 1280;
    h.flags = 1;
    h.server_window = 512;
    h.epoch = 0x42;
    h.pad_len = 8;
    w2_hello_encode(b, &h);
    CHECK_EQ(w2_peek(b, 22, &typ, &seq), W2_OK);
    CHECK_EQ(typ, W2_T_HELLO);
    CHECK_EQ(seq, 0);
    CHECK_EQ(w2_hello_decode(b, 22, &gh), W2_OK);
    CHECK_EQ(gh.session_id, 9);
    CHECK_EQ(gh.max_payload, 1280);
    CHECK_EQ(gh.server_window, 512);
    CHECK_EQ(gh.epoch, 0x42);
    CHECK_EQ(gh.pad_len, 8);

    memset(&a, 0, sizeof(a));
    a.cum = 77;
    a.rwnd = 1024;
    a.sack_lo = 5;
    a.sack_hi = 6;
    a.epoch = 0x9C;
    w2_ack_encode(b, &a);
    CHECK_EQ(w2_ack_decode(b, 16, &ga), W2_OK);
    CHECK_EQ(ga.cum, 77);
    CHECK_EQ(ga.rwnd, 1024);
    CHECK_EQ(ga.sack_lo, 5);
    CHECK_EQ(ga.sack_hi, 6);
    CHECK_EQ(ga.epoch, 0x9C);
}

/* TestParseShort: every truncation of a fixed header is rejected. */
static void test_parse_short(void)
{
    uint8_t b[64], typ;
    uint16_t seq;
    uint32_t n;
    w2_hello_t h;
    w2_data_t d;
    w2_ack_t a;

    CHECK_EQ(w2_peek(b, 1, &typ, &seq), W2_ESHORT);
    memset(&h, 0, sizeof(h));
    w2_hello_encode(b, &h);
    for (n = 0; n < 22; n++)
        CHECK_EQ(w2_hello_decode(b, n, &h), W2_ESHORT);

    memset(&d, 0, sizeof(d));
    d.seq = 1;
    d.flags = W2_FLAG_FIRST;
    d.hdr_words = 2;
    d.data_len = 16;
    w2_data_encode(b, &d);
    memset(b + 14, 0, 24);
    CHECK_EQ(w2_data_decode(b, 38, &d), W2_OK);
    for (n = 0; n < 38; n++)
        CHECK(w2_data_decode(b, n, &d) != W2_OK);
    for (n = 0; n < 14; n++)
        CHECK_EQ(w2_data_decode(b, n, &d), W2_ESHORT);

    memset(&a, 0, sizeof(a));
    w2_ack_encode(b, &a);
    for (n = 0; n < 16; n++)
        CHECK_EQ(w2_ack_decode(b, n, &a), W2_ESHORT);

    /* data_len claims more than present */
    memset(&d, 0, sizeof(d));
    d.data_len = 4;
    w2_data_encode(b, &d);
    b[10] = 0xFF;
    CHECK_EQ(w2_data_decode(b, 18, &d), W2_EDATA);
}

/* Task 2 review: hdr_words without FIRST, and hdr_words > 15. */
static void test_data_reject_hdr_words(void)
{
    uint8_t b[14 + 64 * 4];
    w2_data_t d;
    memset(b, 0, sizeof(b));
    memset(&d, 0, sizeof(d));
    d.flags = W2_FLAG_FIRST;
    d.hdr_words = 2;
    d.data_len = 1;
    CHECK_EQ(w2_data_encode(b, &d), 14);
    b[13] = 0; /* clear FIRST */
    CHECK_EQ(w2_data_decode(b, sizeof(b), &d), W2_EDATA);
    b[13] = W2_FLAG_FIN; /* FIN alone is not enough */
    CHECK_EQ(w2_data_decode(b, sizeof(b), &d), W2_EDATA);
    b[13] = W2_FLAG_FIRST;
    CHECK_EQ(w2_data_decode(b, sizeof(b), &d), W2_OK);
    b[12] = 15;
    CHECK_EQ(w2_data_decode(b, sizeof(b), &d), W2_OK);
    b[12] = 16;
    CHECK_EQ(w2_data_decode(b, sizeof(b), &d), W2_EDATA);
    b[12] = 0xFF;
    CHECK_EQ(w2_data_decode(b, sizeof(b), &d), W2_EDATA);

    /* encoder refuses the same, and a request_id wider than 24 bits */
    memset(&d, 0, sizeof(d));
    d.hdr_words = 1;
    CHECK_EQ(w2_data_encode(b, &d), W2_EINVAL);
    d.flags = W2_FLAG_FIRST;
    d.hdr_words = 16;
    CHECK_EQ(w2_data_encode(b, &d), W2_EINVAL);
    d.hdr_words = 0;
    d.request_id = 0x1000000;
    CHECK_EQ(w2_data_encode(b, &d), W2_EINVAL);
    d.request_id = 0xFFFFFF;
    CHECK_EQ(w2_data_encode(b, &d), 14);
}

static void test_peek_and_seq(void)
{
    uint8_t b[2] = {0x0F, 0x00}, typ;
    uint16_t seq;
    CHECK_EQ(w2_peek(b, 2, &typ, &seq), W2_OK);
    CHECK_EQ(typ, 0xF); /* caller rejects unknown types */
    CHECK_EQ(w2_base(W2_T_DATA, 0x123), 0x1232);
    CHECK_EQ(w2_base(W2_T_ACK, 0xFFFF), 0xFFF3);
    CHECK(w2_seq_less(4095, 0));
    CHECK(!w2_seq_less(0, 4095));
    CHECK_EQ(w2_seq_add(4095, 1), 0);
    CHECK_EQ(w2_seq_add(0, -1), 4095);
    CHECK(w2_seq_less(0, 2047));
    CHECK(!w2_seq_less(0, 2049));
    CHECK(!w2_seq_less(0, 2048) && !w2_seq_less(2048, 0));
    CHECK(!w2_seq_less(5, 5));
}

/* Unaligned buffers: the codec must not assume alignment. */
static void test_unaligned(void)
{
    uint8_t raw[40];
    uint8_t *b = raw + 1;
    w2_ack_t a, g;
    memset(&a, 0, sizeof(a));
    a.seq = 7;
    a.cum = 0xBEEF & 0xFFFF;
    a.sack_lo = 0xDEADBEEF;
    a.sack_hi = 0x01020304;
    a.epoch = 3;
    CHECK_EQ(w2_ack_encode(b, &a), 16);
    CHECK_EQ(w2_ack_decode(b, 16, &g), W2_OK);
    CHECK_EQ(g.cum, 0xBEEF);
    CHECK_EQ(g.sack_lo, 0xDEADBEEFu);
    CHECK_EQ(g.sack_hi, 0x01020304u);
    CHECK_EQ(w2_get32(b + 6), 0xDEADBEEFu);
}

int main(void)
{
    RUN(test_sizes);
    RUN(test_hello_golden);
    RUN(test_data_golden);
    RUN(test_ack_golden);
    RUN(test_epoch_golden);
    RUN(test_ack_trigger_seq_golden);
    RUN(test_round_trip);
    RUN(test_parse_short);
    RUN(test_data_reject_hdr_words);
    RUN(test_peek_and_seq);
    RUN(test_unaligned);
    return DONE("test_wire");
}
