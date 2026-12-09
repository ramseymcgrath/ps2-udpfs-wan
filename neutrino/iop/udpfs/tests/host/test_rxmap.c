/* rxmap: receive window, duplicates, SACK, 12-bit wrap. */
#include <string.h>
#include "check.h"
#include "rxmap.h"

static uint32_t rng = 12345;
static uint32_t rnd(void)
{
    rng = rng * 1103515245u + 12345u;
    return rng >> 8;
}

static void ack(const rxmap_t *m, uint16_t *cum, uint32_t *lo, uint32_t *hi)
{
    *cum = 0xFFFF;
    *lo = *hi = 0xFFFFFFFF;
    rxmap_ack(m, cum, lo, hi);
}

/* After HELLO: first DATA seq 1, cum 0 (R7). */
static void test_rxmap_in_order(void)
{
    rxmap_t m;
    uint16_t cum;
    uint32_t lo, hi, s;
    rxmap_init(&m, 1, 1024);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 0);
    CHECK_EQ(lo, 0);
    CHECK_EQ(hi, 0);
    for (s = 1; s <= 100; s++)
        CHECK_EQ(rxmap_mark(&m, (uint16_t)s), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 100);
    CHECK_EQ(lo, 0);
    CHECK_EQ(hi, 0);
    CHECK_EQ(m.received, 0);
}

static void test_rxmap_gap_sack(void)
{
    rxmap_t m;
    uint16_t cum;
    uint32_t lo, hi;
    rxmap_init(&m, 1, 1024);
    CHECK_EQ(rxmap_mark(&m, 1), 1);
    CHECK_EQ(rxmap_mark(&m, 2), 1);
    CHECK_EQ(rxmap_mark(&m, 3), 1);
    CHECK_EQ(rxmap_mark(&m, 5), 1);
    CHECK_EQ(rxmap_mark(&m, 7), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 3);
    CHECK_EQ(lo, 0xA); /* seq 5 = cum+1+1, seq 7 = cum+1+3 */
    CHECK_EQ(hi, 0);
    CHECK_EQ(m.received, 2);

    /* bit 32 = cum+33, bit 63 = cum+64; cum+65 not reported */
    CHECK_EQ(rxmap_mark(&m, 3 + 33), 1);
    CHECK_EQ(rxmap_mark(&m, 3 + 64), 1);
    CHECK_EQ(rxmap_mark(&m, 3 + 65), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(lo, 0xA);
    CHECK_EQ(hi, 0x80000001u);

    CHECK_EQ(rxmap_mark(&m, 4), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 5);
    CHECK_EQ(lo, 0x40000002u); /* seq 7 = cum+1+1, seq 36 = cum+1+30 */
    CHECK_EQ(hi, 0x60000000u); /* seq 67, 68 = cum+1+61, cum+1+62 */
    CHECK_EQ(rxmap_mark(&m, 6), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 7);
    CHECK_EQ(lo, 0x10000000u); /* seq 36 = cum+1+28 */
}

static void test_rxmap_duplicate(void)
{
    rxmap_t m;
    uint16_t cum;
    uint32_t lo, hi;
    rxmap_init(&m, 1, 1024);
    CHECK_EQ(rxmap_mark(&m, 1), 1);
    CHECK_EQ(rxmap_mark(&m, 1), 0);  /* == cum */
    CHECK_EQ(rxmap_mark(&m, 0), 0);  /* below cum */
    CHECK_EQ(rxmap_mark(&m, 4), 1);
    CHECK_EQ(rxmap_mark(&m, 4), 0);  /* already received above cum */
    CHECK_EQ(rxmap_mark(&m, 4095), 0);
    CHECK_EQ(rxmap_mark(&m, (uint16_t)(1 + 2048)), 0); /* 2048 ahead = behind */
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 1);
    CHECK_EQ(lo, 0x4);
    CHECK_EQ(m.received, 1);
}

/* Review Focus 1: wrap across 4095 -> 0. */
static void test_rxmap_wrap(void)
{
    rxmap_t m;
    uint16_t cum;
    uint32_t lo, hi, s;
    rxmap_init(&m, 4090, 1024);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 4089);
    for (s = 4090; s <= 4094; s++)
        CHECK_EQ(rxmap_mark(&m, (uint16_t)s), 1);
    CHECK_EQ(rxmap_mark(&m, 0), 1);  /* 4095 missing */
    CHECK_EQ(rxmap_mark(&m, 2), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 4094);
    CHECK_EQ(lo, 0xA); /* 0 = cum+2, 2 = cum+4 */
    CHECK_EQ(rxmap_mark(&m, 4095), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 0);
    CHECK_EQ(lo, 0x2);
    CHECK_EQ(rxmap_mark(&m, 1), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 2);
    CHECK_EQ(lo, 0);
    CHECK_EQ(rxmap_mark(&m, 4095), 0); /* now behind */
    CHECK_EQ(rxmap_mark(&m, 4000), 0);

    /* first_seq 0 after a wrap: cum = 4095 */
    rxmap_init(&m, 0, 1024);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 4095);
    CHECK_EQ(rxmap_mark(&m, 0), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 0);
}

static void test_rxmap_window(void)
{
    rxmap_t m;
    uint16_t cum;
    uint32_t lo, hi;
    rxmap_init(&m, 1, 1024);
    CHECK_EQ(rxmap_mark(&m, 1025), -1); /* 1025 ahead of cum 0 */
    CHECK_EQ(rxmap_mark(&m, 2047), -1);
    CHECK_EQ(rxmap_mark(&m, 1024), 1);  /* 1024 ahead: last in window */
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 0);
    CHECK_EQ(lo, 0);
    CHECK_EQ(hi, 0);
    CHECK_EQ(m.received, 1);

    /* wrap of the window end across 4095 */
    rxmap_init(&m, 4000, 1024);         /* cum 3999 */
    CHECK_EQ(rxmap_mark(&m, (uint16_t)((3999 + 1024) & 0xFFF)), 1);
    CHECK_EQ(rxmap_mark(&m, (uint16_t)((3999 + 1025) & 0xFFF)), -1);

    /* smaller window, and clamps */
    rxmap_init(&m, 1, 16);
    CHECK_EQ(rxmap_mark(&m, 17), -1);
    CHECK_EQ(rxmap_mark(&m, 16), 1);
    rxmap_init(&m, 1, 0);
    CHECK_EQ(m.npkts, 1024);
    rxmap_init(&m, 1, 5000);
    CHECK_EQ(m.npkts, 1024);
}

/* Fill the full 1024 window in reverse; cum jumps once the hole closes. */
static void test_rxmap_full_window(void)
{
    rxmap_t m;
    uint16_t cum;
    uint32_t lo, hi;
    int s;
    rxmap_init(&m, 3000, 1024);   /* cum 2999, window 3000..4023 */
    for (s = 1023; s >= 1; s--)
        CHECK_EQ(rxmap_mark(&m, (uint16_t)((2999 + 1 + s) & 0xFFF)), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, 2999);
    CHECK_EQ(lo, 0xFFFFFFFEu);
    CHECK_EQ(hi, 0xFFFFFFFFu);
    CHECK_EQ(m.received, 1023);
    CHECK_EQ(rxmap_mark(&m, 3000), 1);
    ack(&m, &cum, &lo, &hi);
    CHECK_EQ(cum, (2999 + 1024) & 0xFFF);
    CHECK_EQ(lo, 0);
    CHECK_EQ(hi, 0);
    CHECK_EQ(m.received, 0);
}

/* Closing a 1023-packet hole at every alignment (word-skip path). */
static void test_rxmap_close_big_hole(void)
{
    rxmap_t m;
    uint16_t cum;
    uint32_t lo, hi, first, s;
    for (first = 0; first < 4096; first += 37) {
        uint16_t f = (uint16_t)first;
        rxmap_init(&m, f, 1024);
        for (s = 1; s < 1024; s++)
            CHECK_EQ(rxmap_mark(&m, (uint16_t)((f + s) & 0xFFF)), 1);
        CHECK_EQ(m.received, 1023);
        CHECK_EQ(rxmap_mark(&m, f), 1);
        rxmap_ack(&m, &cum, &lo, &hi);
        CHECK_EQ(cum, (f + 1023) & 0xFFF);
        CHECK_EQ(lo | hi, 0);
        CHECK_EQ(m.received, 0);
        for (s = 0; s < 32; s++)
            CHECK_EQ(m.bits[s], 0);
        /* next lap still works */
        CHECK_EQ(rxmap_mark(&m, (uint16_t)((f + 1025) & 0xFFF)), 1);
        CHECK_EQ(rxmap_mark(&m, (uint16_t)((f + 1024) & 0xFFF)), 1);
        rxmap_ack(&m, &cum, &lo, &hi);
        CHECK_EQ(cum, (f + 1025) & 0xFFF);
    }
}

/* Randomized check against a direct model of rxmap.go (bool per seq). */
static void test_rxmap_model(void)
{
    static uint8_t got[4096];
    rxmap_t m;
    uint16_t mcum = 0, cum;
    uint32_t lo, hi, i, wlo, whi;
    int iter, ooo = 0;
    memset(got, 0, sizeof(got));
    rxmap_init(&m, 1, 1024);
    for (iter = 0; iter < 200000; iter++) {
        /* mostly near cum, sometimes anywhere */
        uint16_t s = (rnd() % 8) ? (uint16_t)((mcum + 1 + rnd() % 80) & 0xFFF)
                                 : (uint16_t)(rnd() & 0xFFF);
        uint16_t d = (uint16_t)((s - mcum) & 0xFFF);
        int want, r;
        if (d == 0 || d >= 2048)
            want = 0;
        else if (d > 1024)
            want = -1;
        else if (got[s])
            want = 0;
        else
            want = 1;
        if (want == 1) {
            got[s] = 1;
            ooo++;
            while (got[(mcum + 1) & 0xFFF]) {
                mcum = (uint16_t)((mcum + 1) & 0xFFF);
                got[mcum] = 0;
                ooo--;
            }
        }
        CHECK_EQ(rxmap_check(&m, s), want); /* non-mutating classifier */
        r = rxmap_mark(&m, s);
        CHECK_EQ(r, want);
        if (r != want)
            break;
        rxmap_ack(&m, &cum, &lo, &hi);
        wlo = whi = 0;
        for (i = 0; i < 64; i++)
            if (got[(mcum + 1 + i) & 0xFFF]) {
                if (i < 32)
                    wlo |= 1u << i;
                else
                    whi |= 1u << (i - 32);
            }
        CHECK_EQ(cum, mcum);
        CHECK_EQ(lo, wlo);
        CHECK_EQ(hi, whi);
        CHECK_EQ(m.received, ooo);
        if (cum != mcum || lo != wlo || hi != whi)
            break;
    }
}

int main(void)
{
    RUN(test_rxmap_in_order);
    RUN(test_rxmap_gap_sack);
    RUN(test_rxmap_duplicate);
    RUN(test_rxmap_wrap);
    RUN(test_rxmap_window);
    RUN(test_rxmap_full_window);
    RUN(test_rxmap_close_big_hole);
    RUN(test_rxmap_model);
    return DONE("test_rxmap");
}
