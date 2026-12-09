/* Host tests for ip_route.h: which address to ARP for. */
#include <stdint.h>

#include "check.h"
#include "ip_route.h"

#define IP(a, b, c, d) (((uint32_t)(a) << 24) | ((b) << 16) | ((c) << 8) | (d))

static const uint32_t ME = IP(192, 168, 3, 50), MASK = IP(255, 255, 255, 0), GW = IP(192, 168, 3, 1);

static void test_on_link(void)
{
    CHECK_EQ(ip_next_hop(IP(192, 168, 3, 252), ME, MASK, GW), IP(192, 168, 3, 252));
    CHECK_EQ(ip_next_hop(GW, ME, MASK, GW), GW);
}

static void test_off_link_uses_router(void)
{
    CHECK_EQ(ip_next_hop(IP(203, 0, 113, 7), ME, MASK, GW), GW);
    CHECK_EQ(ip_next_hop(IP(192, 168, 4, 252), ME, MASK, GW), GW);
    /* a /16: 192.168.4.x is on-link */
    CHECK_EQ(ip_next_hop(IP(192, 168, 4, 252), ME, IP(255, 255, 0, 0), GW), IP(192, 168, 4, 252));
}

static void test_broadcast_never_routed(void)
{
    CHECK_EQ(ip_next_hop(0xFFFFFFFF, ME, MASK, GW), 0xFFFFFFFF);
    CHECK_EQ(ip_next_hop(0xFFFFFFFF, 0, MASK, GW), 0xFFFFFFFF); /* DHCP: no address yet */
}

static void test_no_route_configured(void)
{
    /* as before routing existed: everything is on-link */
    CHECK_EQ(ip_next_hop(IP(203, 0, 113, 7), ME, 0, 0), IP(203, 0, 113, 7));
    CHECK_EQ(ip_next_hop(IP(203, 0, 113, 7), ME, MASK, 0), IP(203, 0, 113, 7));
    CHECK_EQ(ip_next_hop(IP(203, 0, 113, 7), ME, 0, GW), IP(203, 0, 113, 7));
}

static void test_route_ok(void)
{
    CHECK(ip_route_ok(ME, MASK, GW));
    CHECK(ip_route_ok(IP(10, 1, 1, 20), IP(255, 255, 0, 0), IP(10, 1, 0, 1)));
    CHECK(ip_route_ok(ME, IP(255, 255, 255, 252), IP(192, 168, 3, 49)));
    /* a router ARP could never find: outside our subnet, or ourselves */
    CHECK(!ip_route_ok(ME, MASK, IP(192, 168, 4, 1)));
    CHECK(!ip_route_ok(ME, MASK, ME));
    CHECK(!ip_route_ok(ME, MASK, 0));
    /* not a mask */
    CHECK(!ip_route_ok(ME, 0, GW));
    CHECK(!ip_route_ok(ME, 0xFFFFFFFF, GW));
    CHECK(!ip_route_ok(ME, IP(255, 0, 255, 0), GW));
    CHECK(!ip_route_ok(ME, IP(0, 0, 0, 255), GW));
}

int main(void)
{
    RUN(test_on_link);
    RUN(test_off_link_uses_router);
    RUN(test_broadcast_never_routed);
    RUN(test_no_route_configured);
    RUN(test_route_ok);
    return DONE("test_ip_route");
}
