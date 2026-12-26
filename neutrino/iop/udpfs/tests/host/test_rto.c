/* rto: RFC 6298 estimator, clamps, backoff. Values cross-checked with rto.go. */
#include "check.h"
#include "rto.h"

static void test_rto_initial(void)
{
    rto_t r;
    rto_init(&r);
    CHECK_EQ(r.have_sample, 0);
    CHECK_EQ(rto_get_us(&r), RTO_INITIAL_US);
    rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), 2000000);
    rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), RTO_MAX_US);
}

/* First sample: srtt = R, rttvar = R/2, RTO = R + 4*R/2 = 3R. */
static void test_rto_first_sample(void)
{
    rto_t r;
    rto_init(&r);
    rto_sample(&r, 100000);
    CHECK_EQ(r.have_sample, 1);
    CHECK_EQ(r.srtt_us, 100000);
    CHECK_EQ(r.rttvar_us, 50000);
    CHECK_EQ(rto_get_us(&r), 300000);
}

static void test_rto_second_sample(void)
{
    rto_t r;
    rto_init(&r);
    rto_sample(&r, 100000);
    rto_sample(&r, 200000);
    /* rttvar = (3*50000 + |100000-200000|)/4 = 62500
     * srtt   = (7*100000 + 200000)/8       = 112500
     * rto    = 112500 + 4*62500            = 362500 */
    CHECK_EQ(r.rttvar_us, 62500);
    CHECK_EQ(r.srtt_us, 112500);
    CHECK_EQ(rto_get_us(&r), 362500);
    rto_sample(&r, 50000);
    /* rttvar = (3*62500 + 62500)/4 = 62500
     * srtt   = (7*112500 + 50000)/8 = 104687 */
    CHECK_EQ(r.rttvar_us, 62500);
    CHECK_EQ(r.srtt_us, 104687);
    CHECK_EQ(rto_get_us(&r), 104687 + 250000);
}

static void test_rto_clamps(void)
{
    rto_t r;
    int i;
    rto_init(&r);
    rto_sample(&r, 1000); /* LAN: 3 ms -> 150 ms floor */
    CHECK_EQ(rto_get_us(&r), RTO_MIN_US);
    for (i = 0; i < 50; i++)
        rto_sample(&r, 0);
    CHECK_EQ(rto_get_us(&r), RTO_MIN_US);

    rto_init(&r);
    rto_sample(&r, 2000000); /* 6 s -> 3 s cap */
    CHECK_EQ(rto_get_us(&r), RTO_MAX_US);

    rto_init(&r);
    rto_sample(&r, 0xFFFFFFFFu); /* no overflow on absurd samples */
    CHECK_EQ(rto_get_us(&r), RTO_MAX_US);
    for (i = 0; i < 100; i++)
        rto_sample(&r, 0xFFFFFFFFu);
    CHECK_EQ(rto_get_us(&r), RTO_MAX_US);
    for (i = 0; i < 200; i++)
        rto_sample(&r, 10000);
    CHECK(rto_get_us(&r) < 200000);
}

static void test_rto_backoff_cap(void)
{
    rto_t r;
    int i;
    rto_init(&r);
    rto_sample(&r, 1000); /* 150 ms */
    rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), 300000);
    rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), 600000);
    rto_backoff(&r);
    rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), 2400000);
    rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), RTO_MAX_US);
    for (i = 0; i < 100; i++)
        rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), RTO_MAX_US);

    /* A fresh sample clears the backoff. */
    rto_sample(&r, 1000);
    CHECK_EQ(rto_get_us(&r), RTO_MIN_US);
}

static void test_rto_clear_backoff(void)
{
    rto_t r;
    rto_init(&r);
    rto_backoff(&r);
    rto_clear_backoff(&r);
    CHECK_EQ(rto_get_us(&r), RTO_INITIAL_US);
    rto_sample(&r, 100000); /* srtt 100 ms, rttvar 50 ms -> 300 ms */
    CHECK_EQ(rto_get_us(&r), 300000);
    rto_backoff(&r);
    rto_backoff(&r);
    CHECK_EQ(rto_get_us(&r), 1200000);
    rto_clear_backoff(&r);
    CHECK_EQ(rto_get_us(&r), 300000);
    CHECK_EQ(r.srtt_us, 100000);
}

int main(void)
{
    RUN(test_rto_initial);
    RUN(test_rto_first_sample);
    RUN(test_rto_second_sample);
    RUN(test_rto_clamps);
    RUN(test_rto_backoff_cap);
    RUN(test_rto_clear_backoff);
    return DONE("test_rto");
}
