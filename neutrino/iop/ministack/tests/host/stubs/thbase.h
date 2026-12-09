/* Host stand-in for the IOP thbase API: a fake clock (see fake_iop.c). */
#ifndef STUB_THBASE_H
#define STUB_THBASE_H
#include <stdint.h>
typedef uint32_t u32;
typedef struct
{
    u32 lo, hi;
} iop_sys_clock_t;
void GetSystemTime(iop_sys_clock_t *clk);
void SysClock2USec(iop_sys_clock_t *clk, u32 *sec, u32 *usec);
int DelayThread(int usec);
#endif
