/*
 * Retransmission timeout (RFC 6298 gains, integer microseconds).
 * RTO = SRTT + 4*RTTVAR clamped to [150 ms, 3 s], doubled per
 * consecutive timeout (still clamped). A sample clears the backoff.
 * Karn's rule is the caller's job: never sample a retransmitted packet.
 * Mirrors udpfsd/udprdma2/rto.go. No division, no 64-bit math.
 */
#ifndef UDPFS_V2_RTO_H
#define UDPFS_V2_RTO_H

#include <stdint.h>

#define RTO_MIN_US     150000u
#define RTO_MAX_US     3000000u
#define RTO_INITIAL_US 1000000u  /* before the first sample */
#define RTO_SAMPLE_MAX_US 60000000u /* larger samples are clamped (overflow guard) */

typedef struct
{
    uint32_t srtt_us, rttvar_us, rto_us;
    uint8_t have_sample;
} rto_t;

void rto_init(rto_t *r);
void rto_sample(rto_t *r, uint32_t rtt_us);
uint32_t rto_get_us(const rto_t *r);
void rto_backoff(rto_t *r);
/* Drop the backoff (as after a HELLO reset), keeping SRTT/RTTVAR. */
void rto_clear_backoff(rto_t *r);

#endif
