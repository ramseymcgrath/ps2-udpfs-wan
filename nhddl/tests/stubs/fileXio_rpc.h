#pragma once
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int fileXioOpen(const char *path, int flags, ...);
int fileXioClose(int fd);
int fileXioRead(int fd, void *buf, int size);
#define fileXioWrite write
off_t fileXioLseek64(int fd, off_t offset, int whence);
#define fileXioMkdir mkdir
#define fileXioRmdir rmdir
int renameNew(const char *from, const char *to);
#define fileXioRename renameNew
#define fileXioRemove unlink
#define FXIO_WAIT 0
#define FIO_MT_RDWR 0
#define FIO_MT_RDONLY 1
int fileXioMount(const char *mountpoint, const char *device, int flags);
int fileXioUmount(const char *mountpoint);
int fileXioSync(const char *mountpoint, int flags);
int fileXioDevctl(const char *name, int cmd, void *arg, unsigned int arglen, void *buf, unsigned int buflen);
int fileXioSetRWBufferSize(int size);
