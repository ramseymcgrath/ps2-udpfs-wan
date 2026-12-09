/* Host tests for dns_proto.c: names, queries, and replies (real and hostile). */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "dns_proto.h"

#define ID 0x4a2f

/* A reply builder: header, our question, then records appended in order. */
typedef struct
{
    uint8_t b[DNS_MAX_MSG + 64];
    size_t n;
} msg_t;

static void put16(msg_t *m, uint16_t v)
{
    m->b[m->n++] = (uint8_t)(v >> 8);
    m->b[m->n++] = (uint8_t)v;
}

static void put_name(msg_t *m, const char *name)
{
    while (*name) {
        const char *dot = strchr(name, '.');
        size_t len = dot ? (size_t)(dot - name) : strlen(name);
        m->b[m->n++] = (uint8_t)len;
        memcpy(&m->b[m->n], name, len);
        m->n += len;
        name += len;
        if (*name == '.')
            name++;
    }
    m->b[m->n++] = 0;
}

static void put_ptr(msg_t *m, uint16_t off)
{
    put16(m, (uint16_t)(0xC000 | off));
}

/* Header for a reply with an (as yet) empty answer section */
static void reply(msg_t *m, uint16_t id, uint16_t flags, const char *qname)
{
    m->n = 0;
    put16(m, id);
    put16(m, flags);
    put16(m, 1); /* QDCOUNT */
    put16(m, 0); /* ANCOUNT, counted by rr() */
    put16(m, 0);
    put16(m, 0);
    put_name(m, qname);
    put16(m, 1); /* A */
    put16(m, 1); /* IN */
}

/* Record header after its owner name has been put */
static void rr(msg_t *m, uint16_t type, uint16_t rdlen)
{
    uint16_t an = (uint16_t)((m->b[6] << 8 | m->b[7]) + 1);
    m->b[6] = (uint8_t)(an >> 8);
    m->b[7] = (uint8_t)an;
    put16(m, type);
    put16(m, 1); /* IN */
    put16(m, 0);
    put16(m, 300); /* TTL */
    put16(m, rdlen);
}

static void a_rec(msg_t *m, uint32_t ip)
{
    rr(m, 1, 4);
    m->b[m->n++] = (uint8_t)(ip >> 24);
    m->b[m->n++] = (uint8_t)(ip >> 16);
    m->b[m->n++] = (uint8_t)(ip >> 8);
    m->b[m->n++] = (uint8_t)ip;
}

#define OK_FLAGS 0x8180 /* response, RD, RA, NOERROR */

static void test_name_ok(void)
{
    char longest[DNS_MAX_NAME + 2];
    int i;

    CHECK(dns_name_ok("ps2.example.com"));
    CHECK(dns_name_ok("localhost"));
    CHECK(dns_name_ok("home-server_1.LAN"));
    CHECK(dns_name_ok("1.2.3.example"));
    CHECK(dns_name_ok("a.b3"));

    CHECK(!dns_name_ok(""));
    CHECK(!dns_name_ok("192.168.1"));       /* a mistyped address */
    CHECK(!dns_name_ok("192.168.1.10"));
    CHECK(!dns_name_ok("example.com."));    /* trailing dot */
    CHECK(!dns_name_ok(".example.com"));
    CHECK(!dns_name_ok("a..b"));
    CHECK(!dns_name_ok("ps2 box.lan"));
    CHECK(!dns_name_ok("ps2.example.com:80"));

    /* labels up to 63, names up to 253 */
    memset(longest, 'a', 64);
    longest[63] = 0;
    CHECK(dns_name_ok(longest));
    longest[63] = 'a';
    longest[64] = 0;
    CHECK(!dns_name_ok(longest));
    for (i = 0; i < DNS_MAX_NAME; i++)
        longest[i] = (i % 2) ? '.' : 'a';
    longest[DNS_MAX_NAME] = 0; /* "a.a. ... .a", 253 characters */
    CHECK(dns_name_ok(longest));
    longest[DNS_MAX_NAME] = '.';
    longest[DNS_MAX_NAME + 1] = 0;
    CHECK(!dns_name_ok(longest));
}

static void test_build_query(void)
{
    uint8_t q[DNS_MAX_QUERY];
    static const uint8_t want[] = {
        0x4a, 0x2f, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0,
        3, 'p', 's', '2', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0,
        0, 1, 0, 1,
    };
    char longest[DNS_MAX_NAME + 1];
    int i;

    CHECK_EQ(dns_build_query(q, sizeof(q), ID, "ps2.example.com"), sizeof(want));
    CHECK(memcmp(q, want, sizeof(want)) == 0);
    CHECK_EQ(dns_build_query(q, sizeof(q), ID, "10.0.0.1"), -1);
    CHECK_EQ(dns_build_query(q, sizeof(q) - 1, ID, "ps2.example.com"), -1);

    /* the longest name fits exactly */
    for (i = 0; i < DNS_MAX_NAME; i++)
        longest[i] = (i % 2) ? '.' : 'a';
    longest[DNS_MAX_NAME] = 0;
    CHECK_EQ(dns_build_query(q, sizeof(q), ID, longest), DNS_MAX_QUERY);
}

static void test_simple_answer(void)
{
    msg_t m;
    uint32_t ip = 0;

    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    a_rec(&m, 0x683BE69Du);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_OK);
    CHECK_EQ(ip, 0x683BE69Du);

    /* names compare without case, both ways */
    ip = 0;
    CHECK_EQ(dns_parse(m.b, m.n, ID, "PS2.Example.COM", &ip), DNS_OK);
    CHECK_EQ(ip, 0x683BE69Du);

    /* an uncompressed owner name works too */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_name(&m, "ps2.EXAMPLE.com");
    a_rec(&m, 0x0A000001u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_OK);
    CHECK_EQ(ip, 0x0A000001u);
}

static void test_cname_chain(void)
{
    msg_t m;
    uint32_t ip = 0;
    size_t alias;

    /* ps2.example.com -> home.dyn.example.net -> 203.0.113.7 */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    rr(&m, 5, 22);
    alias = m.n;
    put_name(&m, "home.dyn.example.net"); /* 22 bytes */
    put_ptr(&m, (uint16_t)alias);
    a_rec(&m, 0xCB007107u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_OK);
    CHECK_EQ(ip, 0xCB007107u);

    /* listed out of order: the A record first */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_name(&m, "home.dyn.example.net");
    a_rec(&m, 0xCB007108u);
    put_ptr(&m, 12);
    rr(&m, 5, 22);
    put_name(&m, "home.dyn.example.net");
    ip = 0;
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_OK);
    CHECK_EQ(ip, 0xCB007108u);

    /* an address for some other name is not ours */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_name(&m, "evil.example.org");
    a_rec(&m, 0x01020304u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NO_ADDR);

    /* a CNAME loop ends */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    rr(&m, 5, 2);
    put_ptr(&m, 12);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NO_ADDR);
}

static void test_no_address(void)
{
    msg_t m;
    uint32_t ip = 7;

    reply(&m, ID, 0x8183, "nope.example.com"); /* NXDOMAIN */
    CHECK_EQ(dns_parse(m.b, m.n, ID, "nope.example.com", &ip), DNS_NO_ADDR);
    reply(&m, ID, OK_FLAGS, "v6only.example.com"); /* NOERROR, no answer */
    CHECK_EQ(dns_parse(m.b, m.n, ID, "v6only.example.com", &ip), DNS_NO_ADDR);
    reply(&m, ID, 0x8182, "ps2.example.com"); /* SERVFAIL */
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_FAILED);
    reply(&m, ID, 0x8185, "ps2.example.com"); /* REFUSED */
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_FAILED);
    reply(&m, ID, 0x8380, "ps2.example.com"); /* truncated, no answer kept */
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_FAILED);

    /* an AAAA record is skipped, not mistaken for an address */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    rr(&m, 28, 16);
    memset(&m.b[m.n], 0x20, 16);
    m.n += 16;
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NO_ADDR);

    /* 0.0.0.0 (a blocking resolver's answer) is no address */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    a_rec(&m, 0);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NO_ADDR);
    CHECK_EQ(ip, 7); /* untouched on failure */
}

static void test_not_ours(void)
{
    msg_t m;
    uint32_t ip = 7;

    reply(&m, ID + 1, OK_FLAGS, "ps2.example.com"); /* other id */
    put_ptr(&m, 12);
    a_rec(&m, 0x01020304u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);

    reply(&m, ID, OK_FLAGS, "other.example.com"); /* other question */
    put_ptr(&m, 12);
    a_rec(&m, 0x01020304u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);
    /* a question that only starts with ours */
    CHECK_EQ(dns_parse(m.b, m.n, ID, "other.example", &ip), DNS_NOT_OURS);

    reply(&m, ID, 0x0100, "ps2.example.com"); /* a query, not a reply */
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);

    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    a_rec(&m, 0x01020304u);
    CHECK_EQ(dns_parse(m.b, 11, ID, "ps2.example.com", &ip), DNS_NOT_OURS);
    CHECK_EQ(dns_parse(m.b, m.n - 1, ID, "ps2.example.com", &ip), DNS_NOT_OURS); /* rdata cut */
    CHECK_EQ(ip, 7);
}

static void test_hostile(void)
{
    msg_t m;
    uint32_t ip = 7;
    size_t i;

    /* owner name is a pointer to itself */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, (uint16_t)m.n);
    a_rec(&m, 0x01020304u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);

    /* pointer past the end */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 0x3FFF);
    a_rec(&m, 0x01020304u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);

    /* reserved label type */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    m.b[m.n++] = 0x40;
    a_rec(&m, 0x01020304u);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);

    /* an A record of the wrong length */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    rr(&m, 1, 5);
    memset(&m.b[m.n], 1, 5);
    m.n += 5;
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);

    /* more answers claimed than there are */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    m.b[7] = 200;
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_NOT_OURS);
    CHECK_EQ(ip, 7);

    /* every truncation of a good reply is handled without reading past it */
    reply(&m, ID, OK_FLAGS, "ps2.example.com");
    put_ptr(&m, 12);
    rr(&m, 5, 22);
    put_name(&m, "home.dyn.example.net");
    put_ptr(&m, 45);
    a_rec(&m, 0xCB007107u);
    for (i = 0; i < m.n; i++)
        CHECK(dns_parse(m.b, i, ID, "ps2.example.com", &ip) != DNS_OK);
    CHECK_EQ(dns_parse(m.b, m.n, ID, "ps2.example.com", &ip), DNS_OK);
}

int main(void)
{
    RUN(test_name_ok);
    RUN(test_build_query);
    RUN(test_simple_answer);
    RUN(test_cname_chain);
    RUN(test_no_address);
    RUN(test_not_ours);
    RUN(test_hostile);
    return DONE("test_dns");
}
