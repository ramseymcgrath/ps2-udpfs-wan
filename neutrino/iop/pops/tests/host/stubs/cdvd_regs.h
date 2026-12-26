/* Stands in for the disc controller and the IOP kernel's interrupt handlers */
#include "power.h"

extern struct intr_entry test_handlers[];
unsigned char test_cdvd_read(int reg);
void test_cdvd_write(int reg, unsigned char value);
