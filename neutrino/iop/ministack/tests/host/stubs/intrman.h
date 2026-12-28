/* Host stand-in for the IOP intrman API. Tests are single-threaded, so this
 * only tracks whether interrupts are suspended. Each test using it defines
 * stub_intr_off. */
#ifndef STUB_INTRMAN_H
#define STUB_INTRMAN_H
extern int stub_intr_off;
static inline int CpuSuspendIntr(int *state)
{
    *state = stub_intr_off;
    stub_intr_off = 1;
    return 0;
}
static inline int CpuResumeIntr(int state)
{
    stub_intr_off = state;
    return 0;
}
#endif
