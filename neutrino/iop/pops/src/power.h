#ifndef POWER_H
#define POWER_H

#include <stdint.h>

/* An entry of the IOP kernel's table of interrupt handlers */
struct intr_entry
{
    uintptr_t handler; /* the low two bits are its type */
    void *param;
};

/* Makes a tap on RESET turn the console off. With DEV9 powered, a fat PS2
 * leaves that to the software, and POPS does nothing.
 * Returns 0, or a negative number if RESET will still do nothing. */
int power_init(void);

#endif
