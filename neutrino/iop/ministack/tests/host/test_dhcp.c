/* Host tests for dhcp_proto.c: message building and reply parsing. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "dhcp_proto.h"

static const uint8_t MAC[6] = {0x00, 0x15, 0xc1, 0x12, 0x34, 0x56};
#define XID 0xdeadbeefu

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

/* Find option code in a built message. Returns a pointer to its length byte. */
static const uint8_t *find_opt(const uint8_t *m, int len, uint8_t code)
{
    int i = DHCP_OPTS_OFF;
    while (i < len && m[i] != 255) {
        if (m[i] == 0) {
            i++;
            continue;
        }
        if (m[i] == code)
            return &m[i + 1];
        i += 2 + m[i + 1];
    }
    return NULL;
}

/* Server reply builder. */
typedef struct
{
    uint8_t m[DHCP_MAX_MSG];
    int len;
} reply_t;

static void reply_init(reply_t *r, uint8_t type, uint32_t yiaddr)
{
    memset(r, 0, sizeof(*r));
    r->m[0] = 2;
    r->m[1] = 1;
    r->m[2] = 6;
    wr32(&r->m[4], XID);
    wr32(&r->m[16], yiaddr);
    memcpy(&r->m[28], MAC, 6);
    r->m[236] = 99;
    r->m[237] = 130;
    r->m[238] = 83;
    r->m[239] = 99;
    r->len = DHCP_OPTS_OFF;
    r->m[r->len++] = 53;
    r->m[r->len++] = 1;
    r->m[r->len++] = type;
}

static void reply_opt32(reply_t *r, uint8_t code, uint32_t v)
{
    r->m[r->len++] = code;
    r->m[r->len++] = 4;
    wr32(&r->m[r->len], v);
    r->len += 4;
}

static void reply_end(reply_t *r)
{
    r->m[r->len++] = 255;
}

static void test_build_discover(void)
{
    uint8_t m[DHCP_MIN_MSG + 8];
    const uint8_t *o;
    int n = dhcp_build(m, sizeof(m), DHCPDISCOVER, XID, 3, MAC, 0, 0);

    CHECK_EQ(n, DHCP_MIN_MSG);
    CHECK_EQ(m[0], 1);
    CHECK_EQ(m[1], 1);
    CHECK_EQ(m[2], 6);
    CHECK_EQ(rd32(&m[4]), XID);
    CHECK_EQ((m[8] << 8) | m[9], 3);
    CHECK_EQ((m[10] << 8) | m[11], 0);  /* flags: no broadcast bit */
    CHECK_EQ(rd32(&m[12]), 0);          /* ciaddr */
    CHECK(memcmp(&m[28], MAC, 6) == 0);
    CHECK_EQ(rd32(&m[236]), 0x63825363);

    o = find_opt(m, n, 53);
    CHECK(o && o[0] == 1 && o[1] == DHCPDISCOVER);
    o = find_opt(m, n, 61);
    CHECK(o && o[0] == 7 && o[1] == 1 && memcmp(&o[2], MAC, 6) == 0);
    CHECK(find_opt(m, n, 50) == NULL);
    CHECK(find_opt(m, n, 54) == NULL);
    o = find_opt(m, n, 55); /* mask, router, DNS, lease, server id */
    CHECK(o && o[0] == 5 && o[1] == 1 && o[2] == 3 && o[3] == 6 && o[4] == 51 && o[5] == 54);
    o = find_opt(m, n, 12);
    CHECK(o && o[0] == 3 && memcmp(&o[1], "ps2", 3) == 0);
}

static void test_build_request_forms(void)
{
    uint8_t m[DHCP_MIN_MSG];
    const uint8_t *o;
    int n;

    /* SELECTING: requested address and server id */
    n = dhcp_build(m, sizeof(m), DHCPREQUEST, XID, 0, MAC, 0xc0a80332, 0xc0a80301);
    CHECK_EQ(n, DHCP_MIN_MSG);
    o = find_opt(m, n, 53);
    CHECK(o && o[1] == DHCPREQUEST);
    o = find_opt(m, n, 50);
    CHECK(o && o[0] == 4 && rd32(&o[1]) == 0xc0a80332);
    o = find_opt(m, n, 54);
    CHECK(o && o[0] == 4 && rd32(&o[1]) == 0xc0a80301);
    CHECK_EQ(rd32(&m[12]), 0); /* ciaddr stays 0 in SELECTING/INIT-REBOOT */

    /* INIT-REBOOT: requested address only */
    n = dhcp_build(m, sizeof(m), DHCPREQUEST, XID, 0, MAC, 0xc0a80332, 0);
    CHECK(find_opt(m, n, 50) != NULL);
    CHECK(find_opt(m, n, 54) == NULL);
}

static void test_build_small_buffer(void)
{
    uint8_t m[DHCP_MIN_MSG - 1];
    CHECK_EQ(dhcp_build(m, sizeof(m), DHCPDISCOVER, XID, 0, MAC, 0, 0), -1);
}

static void test_parse_offer(void)
{
    reply_t r;
    dhcp_reply_t out;

    reply_init(&r, DHCPOFFER, 0xc0a80332);
    reply_opt32(&r, 54, 0xc0a80301);
    reply_opt32(&r, 51, 86400);
    reply_opt32(&r, 1, 0xffffff00);
    /* option 3 with two routers: the first is taken */
    r.m[r.len++] = 3;
    r.m[r.len++] = 8;
    wr32(&r.m[r.len], 0xc0a80301);
    wr32(&r.m[r.len + 4], 0xc0a80302);
    r.len += 8;
    r.m[r.len++] = 0; /* pad */
    /* option 6 with two DNS servers: the first is taken */
    r.m[r.len++] = 6;
    r.m[r.len++] = 8;
    wr32(&r.m[r.len], 0xc0a80305);
    wr32(&r.m[r.len + 4], 0x01010101);
    r.len += 8;
    reply_end(&r);

    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), 0);
    CHECK_EQ(out.dns, 0xc0a80305);
    CHECK_EQ(out.type, DHCPOFFER);
    CHECK_EQ(out.yiaddr, 0xc0a80332);
    CHECK_EQ(out.server_id, 0xc0a80301);
    CHECK_EQ(out.lease_s, 86400);
    CHECK_EQ(out.mask, 0xffffff00);
    CHECK_EQ(out.router, 0xc0a80301);

    /* padded to the full buffer, as read from the adapter FIFO */
    CHECK_EQ(dhcp_parse(r.m, DHCP_MAX_MSG, XID, MAC, &out), 0);
}

static void test_parse_ack_nak(void)
{
    reply_t r;
    dhcp_reply_t out;

    /* ACK without server id is accepted (the client keeps the OFFER's) */
    reply_init(&r, DHCPACK, 0xc0a80332);
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), 0);
    CHECK_EQ(out.type, DHCPACK);
    CHECK_EQ(out.server_id, 0);

    /* ACK must carry an address */
    reply_init(&r, DHCPACK, 0);
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);

    /* NAK carries none */
    reply_init(&r, DHCPNAK, 0);
    reply_opt32(&r, 54, 0xc0a80301);
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), 0);
    CHECK_EQ(out.type, DHCPNAK);

    /* missing END is tolerated */
    reply_init(&r, DHCPACK, 0xc0a80332);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), 0);
}

static void test_parse_rejects(void)
{
    reply_t r;
    dhcp_reply_t out;
    uint8_t other_mac[6] = {0, 0x15, 0xc1, 0x12, 0x34, 0x57};

    reply_init(&r, DHCPOFFER, 0xc0a80332);
    reply_opt32(&r, 54, 0xc0a80301);
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), 0);

    CHECK_EQ(dhcp_parse(r.m, r.len, XID + 1, MAC, &out), -1); /* other xid */
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, other_mac, &out), -1);
    CHECK_EQ(dhcp_parse(r.m, DHCP_OPTS_OFF - 1, XID, MAC, &out), -1); /* short */

    r.m[0] = 1; /* a request, e.g. another client's broadcast */
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);
    r.m[0] = 2;

    r.m[236] = 0; /* bad cookie */
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);
    r.m[236] = 99;

    /* OFFER without server id */
    reply_init(&r, DHCPOFFER, 0xc0a80332);
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);

    /* no message type: plain BOOTP */
    reply_init(&r, DHCPOFFER, 0xc0a80332);
    r.len = DHCP_OPTS_OFF;
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);

    /* unexpected types */
    reply_init(&r, DHCPDISCOVER, 0xc0a80332);
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);
}

static void test_parse_truncated_options(void)
{
    reply_t r;
    dhcp_reply_t out;

    /* option length runs past the message */
    reply_init(&r, DHCPACK, 0xc0a80332);
    r.m[r.len++] = 51;
    r.m[r.len++] = 4;
    r.m[r.len++] = 0;
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);

    /* option code as the last byte, no length */
    reply_init(&r, DHCPACK, 0xc0a80332);
    r.m[r.len++] = 51;
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), -1);

    /* wrong-length fixed options are ignored, not misread */
    reply_init(&r, DHCPACK, 0xc0a80332);
    r.m[r.len++] = 51;
    r.m[r.len++] = 2;
    r.m[r.len++] = 1;
    r.m[r.len++] = 2;
    reply_end(&r);
    CHECK_EQ(dhcp_parse(r.m, r.len, XID, MAC, &out), 0);
    CHECK_EQ(out.lease_s, 0);
}

/* Random bytes after a valid header must never read out of bounds (ASan). */
static void test_parse_fuzz(void)
{
    uint8_t *m;
    dhcp_reply_t out;
    int iter, len;

    srand(1);
    for (iter = 0; iter < 20000; iter++) {
        len = DHCP_OPTS_OFF + rand() % (DHCP_MAX_MSG - DHCP_OPTS_OFF + 1);
        m = malloc(len); /* exact size so ASan sees any overread */
        for (int i = 0; i < len; i++)
            m[i] = rand();
        m[0] = 2;
        m[1] = 1;
        m[2] = 6;
        wr32(&m[4], XID);
        memcpy(&m[28], MAC, 6);
        m[236] = 99;
        m[237] = 130;
        m[238] = 83;
        m[239] = 99;
        (void)dhcp_parse(m, len, XID, MAC, &out);
        free(m);
    }
    CHECK(1);
}

/* Build -> mirror into a reply -> parse round trip of the identity fields. */
static void test_roundtrip_identity(void)
{
    uint8_t m[DHCP_MAX_MSG];
    dhcp_reply_t out;
    int n = dhcp_build(m, sizeof(m), DHCPREQUEST, XID, 0, MAC, 0xc0a80332, 0xc0a80301);

    CHECK_EQ(n, DHCP_MIN_MSG);
    m[0] = 2; /* turn it into a server reply */
    wr32(&m[16], 0xc0a80332);
    memset(&m[DHCP_OPTS_OFF], 0, n - DHCP_OPTS_OFF);
    m[DHCP_OPTS_OFF] = 53;
    m[DHCP_OPTS_OFF + 1] = 1;
    m[DHCP_OPTS_OFF + 2] = DHCPACK;
    m[DHCP_OPTS_OFF + 3] = 255;
    CHECK_EQ(dhcp_parse(m, n, XID, MAC, &out), 0);
    CHECK_EQ(out.yiaddr, 0xc0a80332);
}

int main(void)
{
    RUN(test_build_discover);
    RUN(test_build_request_forms);
    RUN(test_build_small_buffer);
    RUN(test_parse_offer);
    RUN(test_parse_ack_nak);
    RUN(test_parse_rejects);
    RUN(test_parse_truncated_options);
    RUN(test_parse_fuzz);
    RUN(test_roundtrip_identity);
    return DONE("test_dhcp");
}
