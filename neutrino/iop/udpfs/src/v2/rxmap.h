/*
 * Receive map for the peer's DATA sequence space (12-bit seq).
 *
 * cum is the highest seq received in order. Seqs cum+1..cum+npkts are
 * inside the window; bits[] holds those received out of order, indexed by
 * seq mod 1024 (a seq and seq+1024 can never both be pending, because the
 * window is at most 1024). Mirrors udpfsd/udprdma2/rxmap.go.
 *
 * After HELLO: rxmap_init(m, 1, W2_MAX_WINDOW) -> cum = 0 (spec R7).
 */
#ifndef UDPFS_V2_RXMAP_H
#define UDPFS_V2_RXMAP_H

#include <stdint.h>

typedef struct
{
    uint16_t base_seq; /* first_seq given to rxmap_init (informational) */
    uint16_t cum;      /* highest seq received in order */
    uint32_t bits[32]; /* 1024-bit window, bit (seq & 1023) */
    uint16_t npkts;    /* window: accept cum+1..cum+npkts (1..1024) */
    uint16_t received; /* seqs held above cum (bits set) */
} rxmap_t;

/* cum = first_seq - 1. npkts_max is clamped to 1..1024 (0 -> 1024). */
void rxmap_init(rxmap_t *m, uint16_t first_seq, uint16_t npkts_max);

/*
 * Record seq. Returns 1 if new (marked, cum advanced as far as possible),
 * 0 if duplicate (at/below cum, i.e. distance seq-cum mod 4096 is 0 or
 * >= 2048, or already received): re-ACK it, and -1 if outside the
 * window (1+npkts..2047 ahead of cum): drop it without ACK. Only a return
 * of 1 changes the map.
 */
int rxmap_mark(rxmap_t *m, uint16_t seq);

/*
 * Classify seq without changing the map: 1 new, 0 duplicate, -1 outside
 * the window (same meaning as rxmap_mark's return).
 */
int rxmap_check(const rxmap_t *m, uint16_t seq);

/* cum and the SACK bitmap: bit i of (hi:lo) = seq cum+1+i received. */
void rxmap_ack(const rxmap_t *m, uint16_t *cum, uint32_t *sack_lo, uint32_t *sack_hi);

#endif
