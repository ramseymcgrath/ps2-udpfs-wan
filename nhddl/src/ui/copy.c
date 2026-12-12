#define NEWLIB_PORT_AWARE
#include "ui/copy.h"
#include "dprintf.h"
#include "sha256.h"
#include "vmc.h"
#include <fileXio_rpc.h>
#include <io_common.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <timer.h>

// fileXio RPC packets hold 512 bytes per path including the terminator.
#define COPY_PATH_SIZE 512
#define CHUNK (1024 * 1024)
#define CHECKPOINT (16 * CHUNK)
#define CREATE_FILE (FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC)

typedef struct {
  Target *target;
  unsigned char *buffer;
  char local[COPY_PATH_SIZE];
  char part[COPY_PATH_SIZE];
  char pos[COPY_PATH_SIZE];
  char checksum[COPY_PATH_SIZE];
} Copy;

static uint64_t nowMs(void) {
  return GetTimerSystemTime() / (kBUSCLK / 1000);
}

static int readAll(int fd, unsigned char *buf, int size) {
  while (size > 0) {
    int n = fileXioRead(fd, buf, size);
    if (n <= 0 || n > size)
      return -1;
    buf += n;
    size -= n;
  }
  return 0;
}

static int writeAll(int fd, unsigned char *buf, int size) {
  while (size > 0) {
    int n = fileXioWrite(fd, buf, size);
    if (n <= 0 || n > size)
      return -1;
    buf += n;
    size -= n;
  }
  return 0;
}

static int exists(const char *path) {
  int fd = fileXioOpen(path, FIO_O_RDONLY);
  if (fd < 0)
    return 0;
  fileXioClose(fd);
  return 1;
}

static void makeFolder(char *path) {
  char *slash = strrchr(path, '/');
  char *backslash = strrchr(path, '\\');
  if (backslash && (!slash || backslash > slash))
    slash = backslash;
  if (!slash || slash == path || slash[-1] == ':')
    return;
  char separator = *slash;
  *slash = '\0';
  fileXioMkdir(path, 0777);
  *slash = separator;
}

static int savePosition(const char *path, int64_t done) {
  char text[32];
  int n = snprintf(text, sizeof(text), "%lld\n", (long long)done);
  int fd = fileXioOpen(path, CREATE_FILE, 0666);
  if (fd < 0)
    return -1;
  int res = writeAll(fd, (unsigned char *)text, n);
  return fileXioClose(fd) < 0 ? -1 : res;
}

static int64_t loadPosition(Copy *copy, int64_t size, int64_t total) {
  int fd = fileXioOpen(copy->pos, FIO_O_RDONLY);
  if (fd < 0)
    return 0;
  char text[32] = {0};
  int64_t n = fileXioLseek64(fd, 0, FIO_SEEK_END);
  if (n <= 0 || n >= (int64_t)sizeof(text) || fileXioLseek64(fd, 0, FIO_SEEK_SET) != 0 ||
      readAll(fd, (unsigned char *)text, n) || memchr(text, 0, n))
    text[0] = '\0';
  fileXioClose(fd);
  return resumeOffset(size, text, total, CHUNK);
}

// A full-sized part only reserves space. Its sidecar says how much was copied.
static int reserveImage(Copy *copy, int64_t total, int64_t *start) {
  int fd = fileXioOpen(copy->part, FIO_O_WRONLY | FIO_O_CREAT, 0666);
  if (fd < 0)
    return -1;
  int64_t size = fileXioLseek64(fd, 0, FIO_SEEK_END);
  if (size == total) {
    *start = loadPosition(copy, size, total);
    return fd;
  }
  fileXioClose(fd);
  *start = 0;
  fileXioRemove(copy->pos);
  fd = fileXioOpen(copy->part, CREATE_FILE, 0666);
  if (fd < 0)
    return -1;
  copy->buffer[0] = 0;
  int reserved = fileXioLseek64(fd, total - 1, FIO_SEEK_SET) == total - 1 && fileXioWrite(fd, copy->buffer, 1) == 1 &&
                 fileXioLseek64(fd, 0, FIO_SEEK_END) == total;
  // Close the file so the directory records its size before the first checkpoint.
  if (fileXioClose(fd) < 0 || !reserved || savePosition(copy->pos, 0)) {
    fileXioRemove(copy->part);
    fileXioRemove(copy->pos);
    return -1;
  }
  return fileXioOpen(copy->part, FIO_O_WRONLY);
}

// Return 1 on cancel and -1 on an I/O error. Only image writes have checkpoints.
static int transfer(Copy *copy, int src, int dst, int64_t start, int64_t total, sha256_ctx *hash, const char *pos) {
  const char *phase = hash ? "Checking" : pos ? "Copying" : "Copying memory card";
  uint64_t began = nowMs();
  int64_t done = start;
  int res = 0;
  if (fileXioLseek64(src, start, FIO_SEEK_SET) != start || (dst >= 0 && fileXioLseek64(dst, start, FIO_SEEK_SET) != start))
    return -1;
  while (1) {
    char rate[64];
    formatCopyRate(rate, sizeof(rate), done - start, total - done, nowMs() - began);
    if (copyProgress(copy->target, phase, done, total, rate)) {
      res = 1;
      break;
    }
    if (done == total)
      break;
    int n = total - done > CHUNK ? CHUNK : (int)(total - done);
    if (readAll(src, copy->buffer, n) || (dst >= 0 && writeAll(dst, copy->buffer, n))) {
      res = -1;
      break;
    }
    if (hash)
      sha256_update(hash, copy->buffer, n);
    done += n;
    if (pos && done % CHECKPOINT == 0 && savePosition(pos, done))
      return -1;
  }
  if (pos && savePosition(pos, done))
    return -1;
  return res;
}

static int waitForChecksum(Copy *copy, char line[66]) {
  uint64_t deadline = nowMs() + 600000, next = 0;
  while (nowMs() < deadline) {
    if (copyProgress(copy->target, "Waiting for the server's checksum", 0, 0, ""))
      return 1;
    if (nowMs() < next)
      continue;
    int fd = fileXioOpen(copy->checksum, FIO_O_RDONLY);
    if (fd >= 0) {
      int res = readAll(fd, (unsigned char *)line, 65);
      fileXioClose(fd);
      line[65] = '\0';
      return res;
    }
    next = nowMs() + 2000;
  }
  return -1;
}

static int checkImage(Copy *copy, int64_t total) {
  char line[66];
  int res = waitForChecksum(copy, line);
  if (res)
    return res;
  int fd = fileXioOpen(copy->part, FIO_O_RDONLY);
  if (fd < 0)
    return -1;
  sha256_ctx hash;
  uint8_t digest[32];
  sha256_init(&hash);
  res = fileXioLseek64(fd, 0, FIO_SEEK_END) == total ? transfer(copy, fd, -1, 0, total, &hash, NULL) : -1;
  fileXioClose(fd);
  if (res)
    return res;
  sha256_final(&hash, digest);
  if (!checksumMatches(digest, line)) {
    fileXioRemove(copy->part);
    fileXioRemove(copy->pos);
    copyPrompt(copy->target, "The copy didn't match the server. Try again.", 0);
    return 1;
  }
  return 0;
}

static int copyCard(Copy *copy, struct DeviceMapEntry *drive) {
  Target *target = copy->target;
  char remote[COPY_PATH_SIZE], local[COPY_PATH_SIZE], part[COPY_PATH_SIZE];
  if (vmcDevicePath(target->device, target->id, remote, sizeof(remote)) ||
      vmcDevicePath(drive, target->id, local, sizeof(local)) || strlen(local) + sizeof(".part") > sizeof(part)) {
    DPRINTF("Skipping memory card for %s. No card path available.\n", target->id);
    return 0;
  }
  if (exists(local)) {
    DPRINTF("Keeping existing memory card %s\n", local);
    return 0;
  }
  int src = fileXioOpen(remote, FIO_O_RDWR);
  if (src < 0) {
    DPRINTF("Skipping memory card %s. Open failed (%d).\n", remote, src);
    return 0;
  }
  int64_t size = fileXioLseek64(src, 0, FIO_SEEK_END);
  makeFolder(local);
  strcpy(part, local);
  strcat(part, ".part");
  int dst = fileXioOpen(part, CREATE_FILE, 0666);
  int res = dst >= 0 && size > 0 ? transfer(copy, src, dst, 0, size, NULL, NULL) : -1;
  int closed = fileXioClose(src) >= 0;
  if (dst >= 0 && fileXioClose(dst) < 0)
    closed = 0;
  if (!res && closed && !exists(local) && fileXioRename(part, local) >= 0)
    return 0;
  fileXioRemove(part);
  // Only an explicit cancel stops the game copy.
  if (res > 0)
    return 1;
  DPRINTF("Skipping memory card %s. Copy failed.\n", remote);
  return 0;
}

static int copyImage(Copy *copy, struct DeviceMapEntry *drive) {
  Target *target = copy->target;
  if (exists(copy->local)) {
    copyPrompt(target, "A game with this file name already exists.", 0);
    return 1;
  }
  if (copyProgress(target, "Copying", 0, 0, ""))
    return 1;
  int fd = fileXioOpen(copy->checksum, FIO_O_RDONLY);
  if (fd >= 0)
    fileXioClose(fd);
  int src = fileXioOpen(target->fullPath, FIO_O_RDONLY);
  if (src < 0)
    return -1;
  int64_t total = fileXioLseek64(src, 0, FIO_SEEK_END), start;
  if (total <= 0) {
    fileXioClose(src);
    return -1;
  }
  makeFolder(copy->local);
  int dst = reserveImage(copy, total, &start);
  if (dst < 0) {
    fileXioClose(src);
    char message[96];
    snprintf(message, sizeof(message), "Not enough room on %s for this game.", drive->mountpoint);
    copyPrompt(target, message, 0);
    return 1;
  }
  int res = transfer(copy, src, dst, start, total, NULL, copy->pos);
  fileXioClose(src);
  if (fileXioClose(dst) < 0)
    return -1;
  if (!res)
    res = checkImage(copy, total);
  if (!res)
    res = copyCard(copy, drive);
  if (res)
    return res;
  if (fileXioRename(copy->part, copy->local) < 0)
    return -1;
  fileXioRemove(copy->pos);
  return 0;
}

int copyGame(Target *target, struct DeviceMapEntry *drive) {
  Copy *copy = calloc(1, sizeof(*copy));
  int res = -1;
  if (!copy)
    goto exit;
  copy->target = target;
  if (localCopyName(target->fullPath, drive->mountpoint, copy->local, sizeof(copy->local) - strlen(".part.pos")) ||
      checksumPath(target->fullPath, copy->checksum, sizeof(copy->checksum)))
    goto exit;
  strcpy(copy->part, copy->local);
  strcat(copy->part, ".part");
  strcpy(copy->pos, copy->part);
  strcat(copy->pos, ".pos");
  copy->buffer = memalign(64, CHUNK);
  if (!copy->buffer)
    goto exit;
  char *path = strdup(copy->local);
  if (!path)
    goto exit;
  res = copyImage(copy, drive);
  if (!res) {
    target->remotePath = target->fullPath;
    target->remoteDevice = target->device;
    target->fullPath = path;
    target->device = drive;
    updateISOName(target);
  } else {
    free(path);
  }
exit:
  if (copy)
    free(copy->buffer);
  free(copy);
  if (res < 0)
    copyPrompt(target, "Couldn't finish the copy. Try again.", 0);
  return res == 0;
}

int deleteGame(Target *target) {
  if (!target->remoteDevice || !copyPrompt(target, "Delete from this PS2? Your saves will stay.", 1))
    return 0;
  if (fileXioRemove(target->fullPath) < 0) {
    copyPrompt(target, "Couldn't delete the local game.", 0);
    return 0;
  }
  free(target->fullPath);
  target->fullPath = target->remotePath;
  target->device = target->remoteDevice;
  target->remotePath = NULL;
  target->remoteDevice = NULL;
  updateISOName(target);
  return 1;
}
