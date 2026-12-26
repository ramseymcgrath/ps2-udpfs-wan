#ifndef HOST_IOMAN_H
#define HOST_IOMAN_H

#include <stddef.h>

#define FIO_O_RDONLY 0x0001

int open(const char *name, int mode);
int close(int fd);
int read(int fd, void *ptr, size_t size);

#endif
