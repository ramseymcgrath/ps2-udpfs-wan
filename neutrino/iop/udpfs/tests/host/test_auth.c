/* Host tests: HMAC-SHA-256, the server=/key= parsers, and signed HELLOs. */
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "conn.h"
#include "netargs.h"

static hs_work_t W;

static void hex(const uint8_t *b, int n, char *out)
{
    static const char d[] = "0123456789abcdef";
    int i;
    for (i = 0; i < n; i++) {
        out[2 * i] = d[b[i] >> 4];
        out[2 * i + 1] = d[b[i] & 15];
    }
    out[2 * n] = 0;
}

static void test_sha256_vectors(void)
{
    uint8_t out[32], *big;
    char h[65];

    hs_sha256(&W, (const uint8_t *)"", 0, out);
    hex(out, 32, h);
    CHECK(!strcmp(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    hs_sha256(&W, (const uint8_t *)"abc", 3, out);
    hex(out, 32, h);
    CHECK(!strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    /* two blocks, and a length (56) that pushes the padding into a new block */
    hs_sha256(&W, (const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, out);
    hex(out, 32, h);
    CHECK(!strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    big = malloc(1000000);
    memset(big, 'a', 1000000);
    hs_sha256(&W, big, 1000000, out);
    free(big);
    hex(out, 32, h);
    CHECK(!strcmp(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

static void test_hmac_vectors(void)
{
    uint8_t key[64], out[32];
    char h[65];

    /* RFC 4231 test case 1 and 2 */
    memset(key, 0x0b, 20);
    CHECK_EQ(hs_hmac(&W, key, 20, (const uint8_t *)"Hi There", 8, out), 0);
    hex(out, 32, h);
    CHECK(!strcmp(h, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    CHECK_EQ(hs_hmac(&W, (const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, out), 0);
    hex(out, 32, h);
    CHECK(!strcmp(h, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    CHECK_EQ(hs_hmac(&W, key, 65, (const uint8_t *)"x", 1, out), -1);
    /* RFC 4231 test case 3 */
    {
        uint8_t data[200];
        uint32_t i;
        memset(key, 0xaa, 20);
        memset(data, 0xdd, 50);
        CHECK_EQ(hs_hmac(&W, key, 20, data, 50, out), 0);
        hex(out, 32, h);
        CHECK(!strcmp(h, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"));
        /* a full-block (64-byte) key and a multi-block message (Python hmac) */
        for (i = 0; i < 64; i++)
            key[i] = (uint8_t)i;
        for (i = 0; i < 200; i++)
            data[i] = (uint8_t)(i * 7);
        CHECK_EQ(hs_hmac(&W, key, 64, data, 200, out), 0);
        hex(out, 32, h);
        CHECK(!strcmp(h, "885f162b3d94ef9efb7fed5686665c3feb8d32759fafe10f512aba2482e53adf"));
    }
}

static void test_parse_server(void)
{
    uint32_t ip = 1;
    uint16_t port = 62977;

    CHECK_EQ(na_parse_server("203.0.113.7", &ip, &port), 0);
    CHECK_EQ(ip, 0xCB007107u);
    CHECK_EQ(port, 62977); /* untouched */
    CHECK_EQ(na_parse_server("10.1.2.3:4000", &ip, &port), 0);
    CHECK_EQ(ip, 0x0A010203u);
    CHECK_EQ(port, 4000);
    CHECK_EQ(na_parse_server("10.1.2.3:65535", &ip, &port), 0);

    ip = 7, port = 9;
    CHECK_EQ(na_parse_server("", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10.1.2", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10.1.2.3.4", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10.1.2.256", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10..2.3", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10.1.2.3:", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10.1.2.3:0", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10.1.2.3:65536", &ip, &port), -1);
    CHECK_EQ(na_parse_server("10.1.2.3:80x", &ip, &port), -1);
    CHECK_EQ(na_parse_server("example.com", &ip, &port), -1);
    CHECK_EQ(na_parse_server("0.0.0.0", &ip, &port), -1);
    CHECK_EQ(na_parse_server("255.255.255.255", &ip, &port), -1);
    CHECK_EQ(na_parse_server("0010.1.2.3", &ip, &port), -1);
    CHECK_EQ(ip, 7); /* failures leave the outputs alone */
    CHECK_EQ(port, 9);
}

static void test_parse_host(void)
{
    char host[NA_MAX_HOST + 1];
    char long_name[NA_MAX_HOST + 2];
    uint16_t port = 62977;

    CHECK_EQ(na_parse_host("ps2.example.com", host, &port), 0);
    CHECK(!strcmp(host, "ps2.example.com"));
    CHECK_EQ(port, 62977); /* untouched */
    CHECK_EQ(na_parse_host("Home-Server_1.lan:4000", host, &port), 0);
    CHECK(!strcmp(host, "Home-Server_1.lan"));
    CHECK_EQ(port, 4000);

    memset(long_name, 'a', NA_MAX_HOST);
    long_name[NA_MAX_HOST] = 0;
    CHECK_EQ(na_parse_host(long_name, host, &port), 0);
    CHECK_EQ(strlen(host), NA_MAX_HOST);
    long_name[NA_MAX_HOST] = 'a';
    long_name[NA_MAX_HOST + 1] = 0;
    CHECK_EQ(na_parse_host(long_name, host, &port), -1);

    port = 9;
    CHECK_EQ(na_parse_host("", host, &port), -1);
    CHECK_EQ(na_parse_host(":80", host, &port), -1);
    CHECK_EQ(na_parse_host("10.1.2", host, &port), -1); /* no letter: a bad address */
    CHECK_EQ(na_parse_host("10.1.2.3", host, &port), -1);
    CHECK_EQ(na_parse_host("ps2 box", host, &port), -1);
    CHECK_EQ(na_parse_host("ps2.example.com:", host, &port), -1);
    CHECK_EQ(na_parse_host("ps2.example.com:0", host, &port), -1);
    CHECK_EQ(na_parse_host("ps2.example.com:65536", host, &port), -1);
    CHECK_EQ(na_parse_host("ps2.example.com:1:2", host, &port), -1);
    CHECK_EQ(port, 9);
}

static void test_parse_key(void)
{
    uint8_t key[NA_KEY_LEN];
    const char *v;

    CHECK_EQ(na_parse_key("000102030405060708090a0b0c0d0E0F", key), 0);
    CHECK_EQ(key[0], 0);
    CHECK_EQ(key[10], 10);
    CHECK_EQ(key[15], 15);
    CHECK_EQ(na_parse_key("", key), -1);
    CHECK_EQ(na_parse_key("000102030405060708090a0b0c0d0e", key), -1);    /* short */
    CHECK_EQ(na_parse_key("000102030405060708090a0b0c0d0e0f00", key), -1); /* long */
    CHECK_EQ(na_parse_key("000102030405060708090a0b0c0d0e0g", key), -1);

    CHECK(na_arg_is("key=abc", "key=", &v) && !strcmp(v, "abc"));
    CHECK(!na_arg_is("keys=abc", "key=", &v));
    CHECK(!na_arg_is("ke", "key=", &v));
}

/* ---- signed HELLO through conn ---- */

static uint8_t pkt[1600];
static uint32_t pkt_len, pkt_ip, now;
static uint16_t pkt_port;
static int npkt;

static int f_send(void *ctx, uint32_t ip, uint16_t port, const uint8_t *hdr, uint32_t hlen,
                  const void *data, uint32_t dlen)
{
    (void)ctx;
    npkt++;
    pkt_ip = ip;
    pkt_port = port;
    pkt_len = hlen + dlen;
    memcpy(pkt, hdr, hlen);
    if (data)
        memcpy(pkt + hlen, data, dlen);
    else
        memset(pkt + hlen, 0, dlen);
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
    (void)bits;
}
static void f_copy(void *ctx, void *rx, uint32_t off, void *dst, uint32_t len)
{
    (void)ctx;
    memcpy(dst, (const uint8_t *)rx + off, len);
}
/* The lock is "interrupts off" on the IOP: the HMAC must not run under it.
 * The scratch area's h[0] changes whenever a hash runs, so f_unlock checks it. */
static conn_t C;
static uint32_t lock_h0;
static int hmac_locked;
static void f_lock(void *ctx)
{
    (void)ctx;
    lock_h0 = C.auth_work.h[0];
}
static void f_unlock(void *ctx)
{
    (void)ctx;
    if (C.auth_work.h[0] != lock_h0)
        hmac_locked++;
}
static const conn_ops_t OPS = {NULL, f_send, f_now, f_wake, f_copy, f_lock, f_unlock};

static const uint8_t KEY[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
static const uint8_t MAC[6] = {0x00, 0x15, 0xc1, 0x12, 0x34, 0x56};
#define SRV_IP 0xCB007107u

static int all_zero(const uint8_t *b, uint32_t n)
{
    while (n--)
        if (*b++)
            return 0;
    return 1;
}

static void test_unsigned_hello_unchanged(void)
{
    w2_hello_t h;
    npkt = 0;
    conn_init(&C, &OPS, 0x12345678, 200, 0xFFFFFFFFu, W2_DISCOVERY_PORT);
    conn_start(&C, 0);
    conn_poll(&C);
    CHECK_EQ(npkt, 1);
    CHECK_EQ(pkt_ip, 0xFFFFFFFFu);
    CHECK_EQ(pkt_len, 14 + 1408);
    CHECK_EQ(w2_hello_decode(pkt, pkt_len, &h), W2_OK);
    CHECK_EQ(h.flags, 0);
    CHECK(all_zero(pkt + W2_HELLO_LEN, pkt_len - W2_HELLO_LEN));
}

static void test_signed_hello(void)
{
    static hs_work_t w2;
    w2_hello_t h;
    uint8_t want[32], msg[W2_HELLO_LEN + W2_AUTH_ID_LEN];
    char hx[33];

    npkt = 0;
    conn_init(&C, &OPS, 0x12345678, 200, SRV_IP, W2_DATA_PORT);
    conn_set_auth(&C, KEY, MAC);
    conn_start(&C, 1280);
    conn_poll(&C);
    CHECK_EQ(npkt, 1);
    CHECK_EQ(pkt_ip, SRV_IP);     /* unicast to the configured server */
    CHECK_EQ(pkt_port, W2_DATA_PORT);
    CHECK_EQ(pkt_len, 14 + 1280); /* same size on the wire as unsigned */
    CHECK_EQ(w2_hello_decode(pkt, pkt_len, &h), W2_OK);
    CHECK_EQ(h.flags, W2_HELLO_FLAG_AUTH | W2_HELLO_FLAG_TOKEN);
    CHECK_EQ(h.pad_len, 1280 - 8);
    CHECK_EQ(h.epoch, 200);
    /* device id: MAC then two zero bytes */
    CHECK(!memcmp(pkt + W2_HELLO_LEN, MAC, 6));
    CHECK(all_zero(pkt + W2_HELLO_LEN + 6, 2));
    /* tag: HMAC over the header as sent and the device id */
    memcpy(msg, pkt, sizeof(msg));
    hs_hmac(&w2, KEY, 16, msg, sizeof(msg), want);
    CHECK(!memcmp(pkt + W2_HELLO_LEN + W2_AUTH_ID_LEN, want, W2_AUTH_TAG_LEN));
    CHECK(all_zero(pkt + W2_HELLO_LEN + W2_AUTH_LEN, pkt_len - W2_HELLO_LEN - W2_AUTH_LEN));
    /* fixed vector, shared with udpfsd (udprdma2/auth_test.go) */
    hex(pkt + W2_HELLO_LEN + W2_AUTH_ID_LEN, W2_AUTH_TAG_LEN, hx);
    CHECK(!strcmp(hx, "d53d5747a953e9b2c80a36327347b24a"));

    /* the next probe (new epoch) carries a different tag */
    memcpy(want, pkt + W2_HELLO_LEN + W2_AUTH_ID_LEN, W2_AUTH_TAG_LEN);
    now += CONN_HELLO_INTERVAL_US;
    conn_poll(&C);
    CHECK_EQ(npkt, 2);
    CHECK(memcmp(pkt + W2_HELLO_LEN + W2_AUTH_ID_LEN, want, W2_AUTH_TAG_LEN) != 0);
    CHECK_EQ(hmac_locked, 0);
}

static void answer_hello(uint16_t flags)
{
    w2_hello_t h;
    CHECK_EQ(w2_hello_decode(pkt, pkt_len, &h), W2_OK);
    CHECK(!h.ack);
    h.ack = 1;
    h.flags = flags;
    w2_hello_encode(pkt, &h);
    conn_rx(&C, pkt, pkt, W2_HELLO_LEN, pkt_len, SRV_IP, W2_DATA_PORT);
}

static void test_packet_tokens(void)
{
    static uint8_t data[1280];
    uint8_t hdr[CONN_MAX_HDR] = {0x26};
    uint32_t id;
    int enabled;
    char hx[17];

    for (enabled = 0; enabled <= 1; enabled++) {
        uint32_t extra = enabled ? W2_TOKEN_LEN : 0;
        uint32_t n = 1280 - sizeof(hdr) - extra;
        conn_init(&C, &OPS, 0x12345678, 200, SRV_IP, W2_DATA_PORT);
        conn_set_auth(&C, KEY, MAC);
        conn_start(&C, 1280);
        conn_poll(&C);
        answer_hello(enabled ? W2_HELLO_ACK_TOKEN : 0);
        CHECK_EQ(C.payload, 1280);
        C.peer_rwnd = 1; /* capture the first full fragment */
        CHECK(conn_post(&C, NULL, 0, NULL, 0, &id) >= 0);
        CHECK_EQ(conn_send(&C, id, hdr, sizeof(hdr), data, sizeof(data), 1), CONN_OK);
        conn_poll(&C);
        CHECK_EQ(pkt_len, W2_DATA_HDR_LEN + 1280);
        CHECK_EQ(w2_get16(pkt + 10), n);
        CHECK(!memcmp(pkt + W2_DATA_HDR_LEN + extra, hdr, sizeof(hdr)));
        if (!enabled)
            continue;
        hex(pkt + W2_DATA_HDR_LEN, W2_TOKEN_LEN, hx);
        CHECK(!strcmp(hx, "59174b71e0a89649"));

        now += CONN_STALL_CAP_US + 1;
        conn_poll(&C);
        CHECK_EQ(C.state, CONN_S_RESUMING);
        answer_hello(W2_HELLO_FLAG_RESUMED | W2_HELLO_ACK_TOKEN);
        now += CONN_HELLO_INTERVAL_US;
        conn_poll(&C);
        CHECK_EQ(C.st.reissued, 1);
        CHECK_EQ(pkt[5], 201);
        CHECK_EQ(w2_get32(pkt + 6), n);
        CHECK_EQ(w2_get16(pkt + 10), sizeof(data) - n);
        hex(pkt + W2_DATA_HDR_LEN, W2_TOKEN_LEN, hx);
        CHECK(!strcmp(hx, "99445a107e47acb1"));
        CHECK_EQ(hmac_locked, 0);

        /* A normal server reply triggers a token-bearing client ACK. */
        w2_data_t d = {.seq = 1, .request_id = id, .epoch = 201, .flags = W2_FLAG_FIRST | W2_FLAG_FIN};
        w2_data_encode(pkt, &d);
        conn_rx(&C, pkt, pkt, W2_DATA_HDR_LEN, W2_DATA_HDR_LEN, SRV_IP, W2_DATA_PORT);
        conn_poll(&C);
        CHECK_EQ(pkt[0] & 15, W2_T_ACK);
        CHECK_EQ(pkt_len, W2_ACK_LEN + W2_TOKEN_LEN);
        hex(pkt + W2_ACK_LEN, W2_TOKEN_LEN, hx);
        CHECK(!strcmp(hx, "99445a107e47acb1"));
    }
}

static void test_token_reprobe(void)
{
    uint32_t id;
    uint8_t hdr[4] = {1};
    char hx[17];

    conn_init(&C, &OPS, 0x12345678, 199, SRV_IP, W2_DATA_PORT);
    conn_set_auth(&C, KEY, MAC);
    conn_start(&C, 1408);
    conn_poll(&C);
    answer_hello(W2_HELLO_ACK_TOKEN);
    CHECK(conn_post(&C, NULL, 0, NULL, 0, &id) >= 0);
    CHECK_EQ(conn_send(&C, id, hdr, sizeof(hdr), NULL, 0, 0), CONN_OK);
    conn_poll(&C);
    now += CONN_STALL_CAP_US + 1;
    conn_poll(&C);
    now += CONN_REPROBE_US;
    conn_poll(&C);
    answer_hello(W2_HELLO_FLAG_RESUMED | W2_HELLO_ACK_TOKEN);
    now += CONN_HELLO_INTERVAL_US;
    conn_poll(&C);
    CHECK_EQ(C.payload, 1280);
    hex(pkt + W2_DATA_HDR_LEN, W2_TOKEN_LEN, hx);
    CHECK(!strcmp(hx, "99445a107e47acb1"));

    w2_ack_t a = {.seq = 1, .cum = 1, .epoch = 201};
    w2_ack_encode(pkt, &a);
    conn_rx(&C, pkt, pkt, W2_ACK_LEN, W2_ACK_LEN, SRV_IP, W2_DATA_PORT);
    CHECK_EQ(conn_cancel(&C, id), CONN_OK);
    now += CONN_UPPROBE_US;
    conn_poll(&C);
    CHECK(C.upprobing);
    answer_hello(W2_HELLO_FLAG_RESUMED | W2_HELLO_ACK_TOKEN);
    CHECK_EQ(C.payload, 1408);
    now += CONN_KEEPALIVE_US;
    conn_poll(&C);
    CHECK_EQ(pkt_len, W2_ACK_LEN + W2_TOKEN_LEN);
    hex(pkt + W2_ACK_LEN, W2_TOKEN_LEN, hx);
    CHECK(!strcmp(hx, "f7c88af8f4048293"));
    CHECK_EQ(hmac_locked, 0);
}

static void test_split_servers(void)
{
    const char *list = " , \t192.168.1.10 \t,\t,  ps2.example.com:62977 ,  ,";
    char entry[64];

    CHECK_EQ(na_next_server(&list, entry, sizeof(entry)), 12);
    CHECK(!strcmp(entry, "192.168.1.10"));
    CHECK_EQ(na_next_server(&list, entry, sizeof(entry)), 21);
    CHECK(!strcmp(entry, "ps2.example.com:62977"));
    CHECK_EQ(na_next_server(&list, entry, sizeof(entry)), 0);
    CHECK(!strcmp(entry, ""));
    CHECK_EQ(na_next_server(&list, entry, sizeof(entry)), 0);

    list = " example.com:1234, last";
    CHECK_EQ(na_next_server(&list, entry, 8), 16);
    CHECK(!strcmp(entry, "example"));
    CHECK_EQ(na_next_server(&list, NULL, 0), 4);
    CHECK_EQ(na_next_server(&list, NULL, 0), 0);
}

int main(void)
{
    RUN(test_sha256_vectors);
    RUN(test_hmac_vectors);
    RUN(test_parse_server);
    RUN(test_parse_host);
    RUN(test_parse_key);
    RUN(test_split_servers);
    RUN(test_unsigned_hello_unchanged);
    RUN(test_signed_hello);
    RUN(test_packet_tokens);
    RUN(test_token_reprobe);
    return DONE("test_auth");
}
