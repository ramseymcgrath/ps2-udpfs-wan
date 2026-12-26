/* Host stand-in for the smap driver API. Each test has its own fakes. */
#ifndef STUB_SMAP_H
#define STUB_SMAP_H
#include <stdint.h>
void smap_fifo_read(uint16_t offset, void *dst, uint32_t bytes);
int SMAPGetMACAddress(uint8_t *buffer);
#endif
