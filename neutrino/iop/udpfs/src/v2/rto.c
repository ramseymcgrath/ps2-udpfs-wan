/* RTO estimator; see rto.h. Mirrors udpfsd/udprdma2/rto.go. */
#include "rto.h"

static uint32_t clamp(uint32_t v)
{
    if (v < RTO_MIN_US)
        return RTO_MIN_US;
    if (v > RTO_MAX_US)
        return RTO_MAX_US;
    return v;
}

void rto_init(rto_t *r)
{
    r->srtt_us = 0;
    r->rttvar_us = 0;
    r->rto_us = RTO_INITIAL_US;
    r->have_sample = 0;
}

void rto_sample(rto_t *r, uint32_t rtt_us)
{
    if (rtt_us > RTO_SAMPLE_MAX_US)
        rtt_us = RTO_SAMPLE_MAX_US;
    if (!r->have_sample) {
        r->srtt_us = rtt_us;
        r->rttvar_us = rtt_us >> 1;
        r->have_sample = 1;
    } else {
        uint32_t d = r->srtt_us > rtt_us ? r->srtt_us - rtt_us : rtt_us - r->srtt_us;
        /* All terms <= 8 * 60 s in us < 2^32. */
        r->rttvar_us = (3 * r->rttvar_us + d) >> 2;
        r->srtt_us = (7 * r->srtt_us + rtt_us) >> 3;
    }
    /* A fresh sample clears the backoff. */
    r->rto_us = clamp(r->srtt_us + 4 * r->rttvar_us);
}

uint32_t rto_get_us(const rto_t *r)
{
    return r->rto_us;
}

void rto_backoff(rto_t *r)
{
    r->rto_us = clamp(r->rto_us << 1);
}

void rto_clear_backoff(rto_t *r)
{
    r->rto_us = r->have_sample ? clamp(r->srtt_us + 4 * r->rttvar_us) : RTO_INITIAL_US;
}
