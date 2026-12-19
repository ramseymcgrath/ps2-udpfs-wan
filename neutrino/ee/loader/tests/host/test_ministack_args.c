/* Host tests for ministack_args.c (loader: hand a lease to ministack). */
#include <string.h>

#include "check.h"
#include "ministack_args.h"

/* Build a NUL-separated argument block from a NULL-terminated list. */
static int mk(char *buf, const char **list)
{
    int n = 0;
    for (; *list; list++) {
        strcpy(&buf[n], *list);
        n += strlen(*list) + 1;
    }
    return n;
}

static int same(const char *got, int got_len, const char **want)
{
    char buf[256];
    int n = mk(buf, want);
    return got_len == n && memcmp(got, buf, n) == 0;
}

static void test_replaces_dhcp(void)
{
    char in[256], out[256];
    const char *a[] = {"ip=dhcp", NULL};
    const char *w[] = {"ip=192.168.3.50", NULL};
    int n = ministack_args_set_ip(in, mk(in, a), "192.168.3.50", out, sizeof(out));
    CHECK(same(out, n, w));
}

static void test_keeps_other_args_drops_prev(void)
{
    char in[256], out[256];
    const char *a[] = {"foo=1", "ip=dhcp", "dhcp_prev=10.0.0.9", "bar=2", NULL};
    const char *w[] = {"ip=10.0.0.5", "foo=1", "bar=2", NULL};
    int n = ministack_args_set_ip(in, mk(in, a), "10.0.0.5", out, sizeof(out));
    CHECK(same(out, n, w));
}

static void test_no_ip_left_alone(void)
{
    char in[256], out[256];
    const char *a[] = {"foo=1", NULL};
    /* no ip= means ministack's default address, not DHCP */
    CHECK_EQ(ministack_args_set_ip(NULL, 0, "10.0.0.5", out, sizeof(out)), 0);
    CHECK_EQ(ministack_args_set_ip(in, mk(in, a), "10.0.0.5", out, sizeof(out)), 0);
}

static void test_last_ip_wins(void)
{
    char in[256], out[256];
    const char *a[] = {"ip=dhcp", "ip=10.1.1.1", NULL};
    const char *b[] = {"ip=10.1.1.1", "ip=dhcp", NULL};
    const char *w[] = {"ip=10.0.0.5", NULL};
    CHECK_EQ(ministack_args_set_ip(in, mk(in, a), "10.0.0.5", out, sizeof(out)), 0);
    CHECK(same(out, ministack_args_set_ip(in, mk(in, b), "10.0.0.5", out, sizeof(out)), w));
}

static void test_static_left_alone(void)
{
    char in[256], out[256];
    const char *a[] = {"ip=192.168.1.10", NULL};
    memset(out, 0x5a, sizeof(out));
    CHECK_EQ(ministack_args_set_ip(in, mk(in, a), "10.0.0.5", out, sizeof(out)), 0);
    CHECK_EQ((unsigned char)out[0], 0x5a); /* untouched */
}

static void test_bad_addr_and_overflow(void)
{
    char in[256], out[256], small[24];
    const char *a[] = {"ip=dhcp", "x=0123456789", NULL};
    int len = mk(in, a);

    CHECK_EQ(ministack_args_set_ip(in, len, "", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "1234567890.1234567", out, sizeof(out)), -1);
    /* "ip=10.0.0.5\0" fits in 24, plus "x=0123456789\0" (13) does not */
    CHECK_EQ(ministack_args_set_ip(in, len, "10.0.0.5", small, sizeof(small)), -1);
    CHECK(ministack_args_set_ip(in, len, "255.255.255.255", out, sizeof(out)) > 0);
}

static void test_lease_route_passed_on(void)
{
    char in[256], out[256];
    const char *a[] = {"ip=dhcp", "dhcp_fallback=10.0.0.9", "mask=255.0.0.0", "gw=10.9.9.9", NULL};
    const char *w[] = {"ip=192.168.3.50", "mask=255.255.255.0", "gw=192.168.3.1", "dhcp_fallback=10.0.0.9", NULL};
    const char *w2[] = {"ip=192.168.3.50", "gw=192.168.3.1", "dhcp_fallback=10.0.0.9", NULL};
    const char *w3[] = {"ip=192.168.3.50", "dhcp_fallback=10.0.0.9", NULL};
    int len = mk(in, a);

    CHECK(same(out, ministack_args_set_ip(in, len, "192.168.3.50,mask=255.255.255.0,gw=192.168.3.1", out, sizeof(out)), w));
    CHECK(same(out, ministack_args_set_ip(in, len, "192.168.3.50,gw=192.168.3.1", out, sizeof(out)), w2));
    /* the config's own mask=/gw= never survive: they belonged to no lease */
    CHECK(same(out, ministack_args_set_ip(in, len, "192.168.3.50", out, sizeof(out)), w3));
    /* longest possible spec fits */
    CHECK(ministack_args_set_ip(in, len, "255.255.255.255,mask=255.255.255.255,gw=255.255.255.255", out, sizeof(out)) > 0);
}

static void test_lease_dns_passed_on(void)
{
    char in[256], out[256];
    const char *a[] = {"ip=dhcp", "dns=9.9.9.9", "foo=1", NULL};
    const char *w[] = {"ip=192.168.3.50", "mask=255.255.255.0", "gw=192.168.3.1", "dns=192.168.3.1", "foo=1", NULL};
    const char *w2[] = {"ip=192.168.3.50", "foo=1", NULL};
    int len = mk(in, a);

    CHECK(same(out, ministack_args_set_ip(in, len, "192.168.3.50,mask=255.255.255.0,gw=192.168.3.1,dns=192.168.3.1", out, sizeof(out)), w));
    /* the config's dns= goes with the lease it was for: a lease without one
     * leaves none (ministack's own dns= already reached the lease's value) */
    CHECK(same(out, ministack_args_set_ip(in, len, "192.168.3.50", out, sizeof(out)), w2));
    CHECK(ministack_args_set_ip(in, len, "255.255.255.255,mask=255.255.255.255,gw=255.255.255.255,dns=255.255.255.255", out, sizeof(out)) > 0);
    CHECK_EQ(ministack_args_set_ip(in, len, "192.168.3.50,dns=", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "192.168.3.50,dns=dns.example", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "255.255.255.255,mask=255.255.255.255,gw=255.255.255.255,dns=255.255.255.255,", out, sizeof(out)), -1);
}

static void test_bad_spec(void)
{
    char in[256], out[256];
    const char *a[] = {"ip=dhcp", NULL};
    int len = mk(in, a);

    CHECK_EQ(ministack_args_set_ip(in, len, ",gw=10.0.0.1", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "10.0.0.5,ip=dhcp", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "10.0.0.5,dhcp_fallback=1.2.3.4", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "10.0.0.5,", out, sizeof(out)), -1);
    /* accepted before, then misread by ministack: an empty mask became a
     * guessed /24, "192.168..1" became 192.168.0.1 */
    CHECK_EQ(ministack_args_set_ip(in, len, "192.168.1.10,mask=,gw=192.168.1.1", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "192.168.1.10,gw=192.168..1", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "192.168.1.10,gw=192.168.1", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "192.168.1.10,gw=192.168.1.256", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "192.168.1.10,gw=192.168.1.1x", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "dhcp", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "10.0.0", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "10.0.0.5.6", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "1234567890.1234567,gw=10.0.0.1", out, sizeof(out)), -1);
    CHECK_EQ(ministack_args_set_ip(in, len, "255.255.255.255,mask=255.255.255.255,gw=255.255.255.2550", out, sizeof(out)), -1);
}

static void test_modargs_set(void)
{
    char in[256], out[256], small[20];
    const char *a[] = {"ra=768", "server=10.0.0.1:1", "rlim=600", "server=10.0.0.2", NULL};
    const char *w[] = {"ra=768", "rlim=600", "server=203.0.113.7:62977", NULL};
    const char *w1[] = {"key=00ff", NULL};
    const char *w2[] = {"ra=768", "server=10.0.0.1:1", "rlim=600", "server=10.0.0.2", "key=00ff", NULL};
    int len = mk(in, a);

    /* replaces every earlier server=, keeps the rest in order */
    CHECK(same(out, modargs_set(in, len, "server=", "203.0.113.7:62977", out, sizeof(out)), w));
    /* a module without arguments */
    CHECK(same(out, modargs_set(NULL, 0, "key=", "00ff", out, sizeof(out)), w1));
    /* a prefix is a whole name: "key=" leaves "server=" alone */
    CHECK(same(out, modargs_set(in, len, "key=", "00ff", out, sizeof(out)), w2));
    CHECK_EQ(modargs_set(in, len, "key=", "", out, sizeof(out)), -1);
    CHECK_EQ(modargs_set(in, len, "key=", "00ff", small, sizeof(small)), -1);
    /* exact fit: "ra=768\0" (7) + "k=v\0" (4) */
    CHECK_EQ(modargs_set("ra=768", 7, "k=", "v", small, 11), 11);
    CHECK_EQ(modargs_set("ra=768", 7, "k=", "v", small, 10), -1);
}

/* Mirrors ministack's _start: the full build is needed for DHCP */
static void test_args_dhcp(void)
{
    char in[256];
    const char *none[] = {"foo=1", NULL};
    const char *dhcp[] = {"ip=dhcp", NULL};
    const char *stat[] = {"ip=10.0.0.5", "mask=255.255.255.0", NULL};
    const char *last_dhcp[] = {"ip=10.0.0.5", "ip=dhcp", NULL};
    const char *last_stat[] = {"ip=dhcp", "dhcp_fallback=1.2.3.4", "ip=10.0.0.5", NULL};
    const char *bad[] = {"ip=10.0.0", NULL};
    const char *zero[] = {"ip=0.0.0.0", NULL};
    const char *zero2[] = {"ip=00.0.0.0", NULL};
    const char *odd[] = {"ip=0010.0.0.5", NULL}; /* ministack takes it; we err to DHCP */

    CHECK_EQ(ministack_args_dhcp(NULL, 0), 0); /* default address */
    CHECK_EQ(ministack_args_dhcp(in, mk(in, none)), 0);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, dhcp)), 1);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, stat)), 0);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, last_dhcp)), 1);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, last_stat)), 0);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, bad)), 1);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, zero)), 1);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, zero2)), 1);
    CHECK_EQ(ministack_args_dhcp(in, mk(in, odd)), 1);
}

/* The loader's own rewrite gives the lite build what it needs */
static void test_lease_handover_is_static(void)
{
    char in[256], out[256];
    const char *a[] = {"ip=dhcp", "dhcp_fallback=10.0.0.9", NULL};
    int n = ministack_args_set_ip(in, mk(in, a), "10.0.0.5,mask=255.255.255.0,gw=10.0.0.1,dns=10.0.0.1", out, sizeof(out));
    CHECK(n > 0);
    CHECK_EQ(ministack_args_dhcp(out, n), 0);
}

static void test_modargs_get(void)
{
    char in[256];
    const char *a[] = {"ra=768", "server=a.example", "key=00", "server=b.example:6000", NULL};
    int n = mk(in, a);

    CHECK(modargs_get(NULL, 0, "server=") == NULL);
    CHECK(!strcmp(modargs_get(in, n, "server="), "b.example:6000"));
    CHECK(!strcmp(modargs_get(in, n, "ra="), "768"));
    CHECK(modargs_get(in, n, "mtu=") == NULL);
    CHECK(modargs_get(in, n, "serverx=") == NULL);
}

static void test_server_first(void)
{
    char out[64] = "untouched";

    CHECK_EQ(udpfs_server_first("ps2.example.com", out, sizeof(out)), 0);
    CHECK_EQ(udpfs_server_first("192.168.1.10:1", out, sizeof(out)), 0);
    CHECK_EQ(udpfs_server_first(" host ", out, sizeof(out)), 0);
    CHECK(!strcmp(out, "untouched"));
    CHECK_EQ(udpfs_server_first(", \t,, \thost:1 \t,other", out, sizeof(out)), 6);
    CHECK(!strcmp(out, "host:1"));
    CHECK_EQ(udpfs_server_first(" host , ", out, 5), 4);
    CHECK(!strcmp(out, "host"));
    CHECK_EQ(udpfs_server_first("", out, sizeof(out)), -1);
    CHECK_EQ(udpfs_server_first(" \t", out, sizeof(out)), -1);
    CHECK_EQ(udpfs_server_first(" ,\t,, ", out, sizeof(out)), -1);
    CHECK_EQ(udpfs_server_first("host,other", out, 4), -1);
}

static void test_server_first_dns(void)
{
    char first[64] = "", out[64] = "";
    const char *looked_up = "ps2.example.com:62977";
    const uint32_t ip = 0xCB007107u; /* 203.0.113.7 */

    CHECK_EQ(udpfs_server_first("ps2.example.com:62977, 192.168.1.10", first, sizeof(first)), 21);
    CHECK(!strcmp(first, looked_up));
    CHECK_EQ(udpfs_server_is_name(first), 1);
    CHECK_EQ(udpfs_server_pin(first, looked_up, ip, out, sizeof(out)), 17);
    CHECK(!strcmp(out, "203.0.113.7:62977"));

    CHECK_EQ(udpfs_server_first("192.168.1.10:1,ps2.example.com", first, sizeof(first)), 14);
    CHECK(!strcmp(first, "192.168.1.10:1"));
    CHECK_EQ(udpfs_server_is_name(first), 0);
    CHECK_EQ(udpfs_server_pin(first, looked_up, ip, out, sizeof(out)), 0);
}

static void test_server_is_name(void)
{
    CHECK_EQ(udpfs_server_is_name("203.0.113.7"), 0);
    CHECK_EQ(udpfs_server_is_name("203.0.113.7:62977"), 0);
    CHECK_EQ(udpfs_server_is_name("192.168.1"), 0); /* udpfs: broadcast, no lookup */
    CHECK_EQ(udpfs_server_is_name(""), 0);
    CHECK_EQ(udpfs_server_is_name("ps2.example.com"), 1);
    CHECK_EQ(udpfs_server_is_name("ps2.example.com:6000"), 1);
    CHECK_EQ(udpfs_server_is_name("NAS"), 1);
    CHECK_EQ(udpfs_server_is_name("10.0.0.5:abc"), 0); /* a bad port, not a name */
}

static void test_server_pin(void)
{
    char out[64];
    const uint32_t ip = 0xCB007107u; /* 203.0.113.7 */

    CHECK_EQ(udpfs_server_pin("ps2.example.com", "ps2.example.com", ip, out, sizeof(out)), 11);
    CHECK(!strcmp(out, "203.0.113.7"));
    /* value's own port is kept; case and the reference's port do not matter */
    CHECK_EQ(udpfs_server_pin("PS2.Example.com:6000", "ps2.example.COM:7000", ip, out, sizeof(out)), 16);
    CHECK(!strcmp(out, "203.0.113.7:6000"));
    strcpy(out, "untouched");
    CHECK_EQ(udpfs_server_pin("other.example.com", "ps2.example.com", ip, out, sizeof(out)), 0);
    CHECK_EQ(udpfs_server_pin("ps2.example.co", "ps2.example.com", ip, out, sizeof(out)), 0);
    CHECK_EQ(udpfs_server_pin("ps2.example.com", "ps2.example.co", ip, out, sizeof(out)), 0);
    CHECK_EQ(udpfs_server_pin("10.0.0.1", "10.0.0.1", ip, out, sizeof(out)), 0);
    CHECK_EQ(udpfs_server_pin("ps2.example.com", "ps2.example.com", 0, out, sizeof(out)), 0);
    CHECK_EQ(udpfs_server_pin("ps2.example.com", "ps2.example.com", 0xFFFFFFFFu, out, sizeof(out)), 0);
    CHECK(!strcmp(out, "untouched"));
    /* "203.0.113.7:6000" + NUL = 17 */
    CHECK_EQ(udpfs_server_pin("h.example:6000", "h.example", ip, out, 16), -1);
    CHECK_EQ(udpfs_server_pin("h.example:6000", "h.example", ip, out, 17), 16);
}

int main(void)
{
    RUN(test_replaces_dhcp);
    RUN(test_keeps_other_args_drops_prev);
    RUN(test_no_ip_left_alone);
    RUN(test_last_ip_wins);
    RUN(test_static_left_alone);
    RUN(test_bad_addr_and_overflow);
    RUN(test_lease_route_passed_on);
    RUN(test_lease_dns_passed_on);
    RUN(test_bad_spec);
    RUN(test_modargs_set);
    RUN(test_args_dhcp);
    RUN(test_lease_handover_is_static);
    RUN(test_modargs_get);
    RUN(test_server_first);
    RUN(test_server_first_dns);
    RUN(test_server_is_name);
    RUN(test_server_pin);
    return DONE("test_ministack_args");
}
