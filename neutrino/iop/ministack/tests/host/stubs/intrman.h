/* Host stand-in for the IOP intrman API: single-threaded tests, so no-ops. */
#ifndef STUB_INTRMAN_H
#define STUB_INTRMAN_H
static inline int CpuSuspendIntr(int *state)
{
    *state = 0;
    return 0;
}
static inline int CpuResumeIntr(int state)
{
    (void)state;
    return 0;
}
#endif
