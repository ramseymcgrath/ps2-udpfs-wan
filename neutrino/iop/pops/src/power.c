/*
 * The RESET button. While DEV9 has power, a tap on a fat PS2 only raises a
 * power-off request in the disc controller, for the software to act on. A
 * restart needs the EE, where POPS runs, but the IOP can turn the console off.
 *
 * The way to get the request (ahead of the disc driver, in its interrupt) and
 * the power-off command are from ps2sdk's poweroff.irx, Copyright 2001-2004,
 * ps2dev, licensed under the Academic Free License version 2.0.
 */
#include <intrman.h>
#include <stddef.h>
#include <thbase.h>
#include <thsemap.h>

#include "mass.h"
#include "power.h"

#define POWER_THREAD_PRIO  0x26
#define POWER_THREAD_STACK 0x400

#define INTR_CDVD   2
#define INTR_TYPE   3 /* mask */
#define INTR_TYPE_C 1
#ifndef INTR_TABLE
#define INTR_TABLE ((struct intr_entry *)0x480)
#endif

#ifndef CDVD_READ
#define CDVD_READ(reg)         (*(volatile unsigned char *)(0xBF402000 + (reg)))
#define CDVD_WRITE(reg, value) (*(volatile unsigned char *)(0xBF402000 + (reg)) = (value))
#endif
#define CDVD_R_INTR       0x08
#define CDVD_INTR_DISC    0x01
#define CDVD_INTR_POFF    0x04
#define CDVD_R_SCMD       0x16
#define CDVD_R_SDATAIN    0x17
#define CDVD_SDATAIN_BUSY 0x80
#define CDVD_SCMD_POFF    0x0F

static int g_tapped; /* semaphore */
static int (*g_disc_handler)(void *param);

static int intr_handler(void *param)
{
    if ((CDVD_READ(CDVD_R_INTR) & (CDVD_INTR_DISC | CDVD_INTR_POFF)) == CDVD_INTR_POFF) {
        CDVD_WRITE(CDVD_R_INTR, CDVD_INTR_POFF);
        iSignalSema(g_tapped);
    }
    return g_disc_handler(param);
}

static void power_thread(void *arg)
{
    int i, state;
    (void)arg;

    WaitSema(g_tapped);
    mass_wait_writes();
    while (1) {
        /* The disc driver may be in the middle of its own command */
        for (i = 0; i < 1000 && (CDVD_READ(CDVD_R_SDATAIN) & CDVD_SDATAIN_BUSY); i++)
            DelayThread(1000);
        CpuSuspendIntr(&state);
        CDVD_WRITE(CDVD_R_SDATAIN, 0);
        CDVD_WRITE(CDVD_R_SCMD, CDVD_SCMD_POFF);
        CpuResumeIntr(state);
        DelayThread(1000000);
    }
}

int power_init(void)
{
    struct intr_entry *entry = &INTR_TABLE[INTR_CDVD];
    uintptr_t handler = entry->handler;
    iop_thread_t thread;
    iop_sema_t sem;
    int tid;

    if ((handler & ~(uintptr_t)INTR_TYPE) == 0 || (handler & INTR_TYPE) != INTR_TYPE_C)
        return -1;

    sem.attr = 0;
    sem.option = 0;
    sem.initial = 0;
    sem.max = 1;
    g_tapped = CreateSema(&sem);
    if (g_tapped < 0)
        return g_tapped;
    thread.attr = TH_C;
    thread.option = 0;
    thread.thread = power_thread;
    thread.stacksize = POWER_THREAD_STACK;
    thread.priority = POWER_THREAD_PRIO;
    tid = CreateThread(&thread);
    if (tid < 0 || StartThread(tid, NULL) < 0)
        return -1;

    g_disc_handler = (int (*)(void *))(handler & ~(uintptr_t)INTR_TYPE);
    entry->handler = (uintptr_t)intr_handler | INTR_TYPE_C;
    return 0;
}
