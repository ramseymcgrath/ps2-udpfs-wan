#pragma once
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static inline int fileXioOpen(const char *path, int flags, ...) {
  int fd = open(path, flags, 0666);
  return fd < 0 ? -errno : fd;
}
#define fileXioClose close
int fileXioRead(int fd, void *buf, int size);
#define fileXioWrite write
off_t fileXioLseek64(int fd, off_t offset, int whence);
#define fileXioMkdir mkdir
#define fileXioRename rename
#define fileXioRemove unlink
