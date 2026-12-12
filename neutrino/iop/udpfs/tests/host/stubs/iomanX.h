#ifndef HOST_IOMANX_H
#define HOST_IOMANX_H

#include <stdint.h>

typedef struct {
    uint32_t mode, attr, size;
    uint8_t ctime[8], atime[8], mtime[8];
    uint32_t hisize;
    uint32_t private[6];
} iox_stat_t;

#endif
