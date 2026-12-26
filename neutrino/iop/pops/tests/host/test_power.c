#include <intrman.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>
#include <thbase.h>
#include <thsemap.h>

#include "check.h"
#include "mass.h"
#include "power.h"

#define IRQ_CDVD 2
#define TYPE_C   1

struct intr_entry test_handlers[4];

static unsigned char poff, busy;
static char calls[64]; /* what the driver did, in order, one letter each */
static int fail;
static int tapped, chained, chain_param, delays_left;
static void (*thread)(void *);
static jmp_buf stop;

static int call(char c)
{
    size_t n = strlen(calls);
    CHECK(n < sizeof(calls) - 1);
    calls[n] = c;
    return fail == c;
}

unsigned char test_cdvd_read(int reg)
{
    CHECK(reg == 0x08 || reg == 0x17);
    return reg == 0x08 ? poff : busy;
}

void test_cdvd_write(int reg, unsigned char value)
{
    if (reg == 0x08) {
        poff &= ~value; /* writing a bit clears it */
        call('c');
    } else if (reg == 0x17) {
        CHECK_EQ(value, 0);
        call('p');
    } else {
        CHECK_EQ(reg, 0x16);
        CHECK_EQ(value, 0x0F);
        call('O');
    }
}

int CpuSuspendIntr(int *state)
{
    *state = 42;
    return 0;
}

int CpuResumeIntr(int state)
{
    CHECK_EQ(state, 42);
    return 0;
}

int CreateSema(iop_sema_t *sem)
{
    CHECK_EQ(sem->initial, 0);
    CHECK_EQ(sem->max, 1);
    return call('s') ? -1 : 5;
}

int iSignalSema(int sem)
{
    CHECK_EQ(sem, 5);
    tapped = 1;
    return 0;
}

int WaitSema(int sem)
{
    CHECK_EQ(sem, 5);
    if (!tapped)
        longjmp(stop, 1); /* it would wait forever */
    tapped = 0;
    return 0;
}

int CreateThread(iop_thread_t *t)
{
    thread = t->thread;
    return call('t') ? -1 : 7;
}

int StartThread(int thid, void *arg)
{
    (void)arg;
    CHECK_EQ(thid, 7);
    return call('T') ? -1 : 0;
}

int DelayThread(int usec)
{
    CHECK(usec > 0);
    if (delays_left-- == 0)
        longjmp(stop, 1);
    return 0;
}

void mass_wait_writes(void)
{
    call('w');
}

static int old_handler(void *param)
{
    chained++;
    CHECK(param == &chain_param);
    CHECK((poff & 4) == 0 || (poff & 1)); /* the request is ours */
    return 1;
}

static int load(int failing)
{
    memset(calls, 0, sizeof(calls));
    memset(test_handlers, 0, sizeof(test_handlers));
    test_handlers[IRQ_CDVD].handler = (uintptr_t)old_handler | TYPE_C;
    test_handlers[IRQ_CDVD].param = &chain_param;
    poff = busy = 0;
    tapped = chained = 0;
    fail = failing;
    return power_init();
}

static int interrupt(unsigned char reason)
{
    struct intr_entry *e = &test_handlers[IRQ_CDVD];
    poff = reason;
    return ((int (*)(void *))(e->handler & ~(uintptr_t)3))(e->param);
}

static void run_thread(int delays)
{
    memset(calls, 0, sizeof(calls));
    delays_left = delays;
    if (!setjmp(stop))
        thread(NULL);
}

static void test_tap(void)
{
    CHECK_EQ(load(0), 0);
    CHECK(strcmp(calls, "stT") == 0);
    CHECK_EQ(test_handlers[IRQ_CDVD].handler & 3, TYPE_C);
    run_thread(0);
    CHECK(strcmp(calls, "") == 0); /* nothing without a tap */

    CHECK_EQ(interrupt(4), 1);
    CHECK_EQ(chained, 1);
    CHECK_EQ(poff, 0);
    /* The save first, then off, and again if that did nothing */
    run_thread(1);
    CHECK(strcmp(calls, "wpOpO") == 0);
}

/* What the disc driver has to see still gets there */
static void test_disc_interrupts(void)
{
    load(0);
    CHECK_EQ(interrupt(1), 1);
    CHECK_EQ(poff, 1);
    CHECK_EQ(interrupt(5), 1); /* the disc interrupt comes first, as in poweroff.irx */
    CHECK_EQ(poff, 5);
    CHECK_EQ(chained, 2);
    CHECK_EQ(tapped, 0);
}

static void test_busy(void)
{
    load(0);
    interrupt(4);
    busy = 0x80;
    run_thread(3);
    CHECK(strcmp(calls, "w") == 0);
    /* A controller that stays busy still gets the command */
    tapped = 1;
    run_thread(5000);
    CHECK(strncmp(calls, "wpO", 3) == 0);
}

static void test_failures(void)
{
    struct intr_entry old = {0};
    const char *p;

    for (p = "stT"; *p != 0; p++) {
        CHECK(load(*p) < 0);
        CHECK_EQ(test_handlers[IRQ_CDVD].handler, (uintptr_t)old_handler | TYPE_C);
    }
    /* No disc driver, or a handler that isn't called like a function */
    load(0);
    test_handlers[IRQ_CDVD] = old;
    CHECK(power_init() < 0);
    CHECK_EQ(test_handlers[IRQ_CDVD].handler, 0);
    test_handlers[IRQ_CDVD].handler = (uintptr_t)old_handler;
    CHECK(power_init() < 0);
    CHECK_EQ(test_handlers[IRQ_CDVD].handler, (uintptr_t)old_handler);
}

int main(void)
{
    RUN(test_tap);
    RUN(test_disc_interrupts);
    RUN(test_busy);
    RUN(test_failures);
    return DONE("power");
}
