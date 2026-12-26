/* NSTAT formatter: exact line for a known struct, truncation safety. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "stats.h"

static const char EXPECT[] =
    "NSTAT up=5 rd=10 rdkb=640 hit=6 miss=3 pf=12 retx=4 sack=2 to=1 reconn=0 srtt=38 "
    "stallmax=250 ring=512 ringsz=768 mem=812 pl=1408 sum=90 sumbad=2 raoff=1 rxovr=3 rxerr=4 rxq=19 "
    "whit=1 rthru=2 phit=1 stall=2 stallfill=75 rawin=8 ddepth=6\n";

static nstat_t known(void)
{
    nstat_t s;
    memset(&s, 0, sizeof s);
    s.up_s = 5; s.rd = 10; s.rd_kb = 640; s.hit = 6; s.miss = 3; s.pf = 12; s.retx = 4;
    s.sack = 2; s.to = 1; s.reconn = 0; s.srtt_ms = 38; s.stallmax_ms = 250;
    s.ring_kb = 512; s.ringsz_kb = 768; s.mem_kb = 812; s.pl = 1408;
    s.sum = 90; s.sumbad = 2; s.raoff = 1; s.rxovr = 3; s.rxerr = 4; s.rxq = 19;
    s.whit = 1; s.rthru = 2; s.phit = 1; s.stall = 2; s.stallfill = 75;
    s.rawin = 8; s.ddepth = 6;
    return s;
}

int main(void)
{
    nstat_t s = known();
    char buf[1024], g[64];
    int n;
    uint32_t len, i;

    /* exact format */
    memset(buf, 'x', sizeof buf);
    n = stats_format(buf, sizeof buf, &s);
    CHECK_EQ(n, sizeof EXPECT - 1);
    CHECK(strcmp(buf, EXPECT) == 0);
    CHECK(buf[n - 1] == '\n');

    /* max values and zeros stay one valid short line */
    memset(&s, 0xFF, sizeof s);
    n = stats_format(buf, sizeof buf, &s);
    CHECK(n > 0 && n <= (int)NSTAT_MAX_LINE && buf[n - 1] == '\n');
    CHECK(strstr(buf, "up=4294967295 ") != NULL);
    memset(&s, 0, sizeof s);
    n = stats_format(buf, sizeof buf, &s);
    CHECK(n > 0 && strstr(buf, "up=0 rd=0 ") != NULL && strstr(buf, "mem=0 pl=0 sum=0 ") != NULL && strstr(buf, " rxq=0 whit=0 rthru=0 phit=0 stall=0 stallfill=0 rawin=0 ddepth=0\n") != NULL);
    s = known();

    /* every buffer size: either the full line (exactly when it fits) or
     * nothing, never a partial line and never a write past len. */
    for (len = 0; len <= sizeof EXPECT + 8; len++) {
        char *g2 = malloc(len + 16);
        memset(g2, 0xA5, len + 16);
        n = stats_format(g2, len, &s);
        if (len >= sizeof EXPECT - 1) {
            CHECK_EQ(n, sizeof EXPECT - 1);
            CHECK(memcmp(g2, EXPECT, sizeof EXPECT - 1) == 0);
        } else {
            CHECK_EQ(n, 0);
            CHECK(len == 0 || g2[0] == '\0'); /* empty string, no stray '\n' */
            for (i = 0; i < len; i++)
                CHECK(g2[i] != '\n');
        }
        for (i = len; i < len + 16; i++)
            CHECK((unsigned char)g2[i] == 0xA5); /* guard bytes intact */
        free(g2);
    }
    (void)g;

    /* event line */
    n = stats_format_event(buf, sizeof buf, "stall", 3, 1);
    CHECK_EQ(n, strlen("udprdma: stall n=3 lost=1\n"));
    CHECK(strcmp(buf, "udprdma: stall n=3 lost=1\n") == 0);
    for (len = 0; len < 26; len++) {
        char *g2 = malloc(len + 8);
        memset(g2, 0xA5, len + 8);
        n = stats_format_event(g2, len, "stall", 3, 1);
        CHECK_EQ(n, 0);
        for (i = 0; i < len; i++)
            CHECK(g2[i] != '\n');
        for (i = len; i < len + 8; i++)
            CHECK((unsigned char)g2[i] == 0xA5);
        free(g2);
    }
    n = stats_format_event(buf, sizeof buf, "stall", 3, 1);
    CHECK(n == 26);

    /* uptime across the 32-bit microsecond wrap (71.6 min) */
    {
        stats_up_t u;
        uint32_t now = 0xFFFFFFFFu - 2500000u, secs = 0, k;
        memset(&u, 0, sizeof u);
        CHECK_EQ(stats_up_tick(&u, now), 0); /* not started */
        stats_up_start(&u, now);               /* now is near the wrap, 0 is not special */
        stats_up_start(&u, now + 123456u);     /* second start ignored */
        for (k = 1; k <= 50; k++) {            /* 50 ticks x 5 s = 250 s across the wrap */
            now += 5000000u;
            secs = stats_up_tick(&u, now);
        }
        CHECK_EQ(secs, 250);
        /* sub-second remainders accumulate */
        for (k = 0; k < 10; k++) {
            now += 600000u;
            secs = stats_up_tick(&u, now);
        }
        CHECK_EQ(secs, 256);
        /* long run: 3 hours of 5 s ticks, wrapping 2+ times */
        for (k = 0; k < 2160; k++) {
            now += 5000000u;
            secs = stats_up_tick(&u, now);
        }
        CHECK_EQ(secs, 256 + 10800);
    }

    printf("test_stats: %d checks, %d failed\n", check_total, check_failed);
    return check_failed ? 1 : 0;
}
