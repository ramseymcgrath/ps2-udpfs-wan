/*
 * Payload placement from the adapter's RX FIFO into a posted buffer of any
 * alignment, without a packet-sized bounce buffer. Pure C, no IOP headers:
 * udprdma.c (op_copy) passes smap_fifo_read; the host tests pass a fake.
 *
 * The FIFO reader takes a 4-aligned destination and a multiple of 4 bytes
 * (DMA for >= 64 bytes, PIO words for the rest) and is read forwards only.
 *
 * For an unaligned d the words are read to the first word boundary inside
 * the buffer, d + k, and moved down by k bytes in place; the last few
 * bytes (at most 6) go through an 8-byte bounce. Every write stays inside
 * d[0..len), and the FIFO is read exactly as by a single read of len bytes
 * rounded up to a word (same offsets, same order, same total).
 */
#ifndef UDPFS_V2_RXCOPY_H
#define UDPFS_V2_RXCOPY_H

#include <stdint.h>

#define RXC_BOUNCE_LEN 8 /* bytes; 4-aligned */

typedef void (*rxc_read_t)(uint16_t fifo_off, void *dst, uint32_t bytes);

/* Unaligned 32-bit store (swl/swr on MIPS). */
typedef struct
{
    uint32_t v;
} __attribute__((packed, may_alias)) rxc_u32_t;
typedef uint32_t __attribute__((may_alias)) rxc_a32_t;

/* fo: FIFO offset of the first byte; bounce: RXC_BOUNCE_LEN bytes, 4-aligned. */
static inline void rxc_copy(rxc_read_t rd, uint16_t fo, uint8_t *d, uint32_t len, uint8_t *bounce)
{
    uint32_t k = (0u - (uint32_t)(uintptr_t)d) & 3u; /* bytes to the next word boundary */
    uint32_t m = len > k ? (len - k) & ~3u : 0;      /* whole words read in place */
    uint32_t i, t;

    if (m) {
        rd(fo, d + k, m);
        if (k) {
            /* Move down by k, word by word: the store to d + i only touches
             * bytes below the next source word (d + k + i + 4). */
            for (i = 0; i < m; i += 4)
                ((rxc_u32_t *)(d + i))->v = *(const rxc_a32_t *)(d + k + i);
        }
    }
    t = len - m; /* < k + 4 <= 7 bytes, or len < 4 when m == 0 */
    if (t) {
        rd((uint16_t)(fo + m), bounce, (t + 3) & ~3u);
        for (i = 0; i < t; i++)
            d[m + i] = bounce[i];
    }
}

#endif
