/* rxc_copy (op_copy's FIFO placement): every destination alignment, with
 * lengths up to a full frame. The fake FIFO enforces the smap_fifo_read
 * contract (4-aligned destination, whole words, forwards only) and the
 * test checks the bytes, the buffer bounds and the FIFO read pattern
 * (same bytes as one read of len rounded up to a word). */
#include <string.h>
#include "check.h"
#include "rxcopy.h"

#define FRAME 1600
static uint8_t fifo[FRAME + 16];
static uint32_t rd_next, rd_total;
static int rd_bad;

static void fake_read(uint16_t off, void *dst, uint32_t bytes)
{
    if (((uintptr_t)dst & 3) || (bytes & 3) || off != rd_next || off + bytes > sizeof(fifo))
        rd_bad++;
    else
        memcpy(dst, fifo + off, bytes);
    rd_next = off + bytes;
    rd_total += bytes;
}

static void test_all(void)
{
    static uint8_t buf[FRAME + 64] __attribute__((aligned(4)));
    uint8_t bounce[RXC_BOUNCE_LEN] __attribute__((aligned(4)));
    uint32_t i, a, len, fo;

    for (i = 0; i < sizeof(fifo); i++)
        fifo[i] = (uint8_t)(i * 131 + 7);
    for (fo = 40; fo <= 44; fo++) {
        for (a = 0; a < 4; a++) {
            for (len = 1; len <= 1420; len += (len < 200 ? 1 : 37)) {
                uint8_t *d = buf + 16 + a;
                memset(buf, 0xEE, sizeof(buf));
                rd_next = fo;
                rd_total = 0;
                rd_bad = 0;
                rxc_copy(fake_read, (uint16_t)fo, d, len, bounce);
                CHECK_EQ(rd_bad, 0);
                CHECK_EQ(rd_total, (len + 3) & ~3u);
                CHECK(memcmp(d, fifo + fo, len) == 0);
                for (i = 0; i < 16 + a; i++)
                    CHECK(buf[i] == 0xEE);
                for (i = 16 + a + len; i < sizeof(buf); i++)
                    CHECK(buf[i] == 0xEE);
            }
        }
    }
}

int main(void)
{
    RUN(test_all);
    return DONE("test_rxcopy");
}
