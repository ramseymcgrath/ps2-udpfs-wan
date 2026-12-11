// Per-game memory cards on the network share
#include "vmc.h"
#include "devices/devices.h"
#include "dprintf.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define COPY_CHUNK (64 * 1024)

VMCMode vmcModeFromValue(const char *value) {
  if (value && !strcmp(value, "shared"))
    return VMC_MODE_SHARED;
  if (value && !strcmp(value, "off"))
    return VMC_MODE_OFF;
  return VMC_MODE_GAME;
}

const char *vmcModeValue(VMCMode mode) {
  switch (mode) {
  case VMC_MODE_SHARED:
    return "shared";
  case VMC_MODE_OFF:
    return "off";
  default:
    return "game";
  }
}

int vmcGamePath(const char *sharedPath, const char *titleID, char *out, size_t outLen) {
  if (!sharedPath || !titleID || !titleID[0])
    return -1;
  const char *slash = strrchr(sharedPath, '/');
  const char *bslash = strrchr(sharedPath, '\\');
  if (bslash && (!slash || bslash > slash))
    slash = bslash;
  if (!slash)
    return -1;
  size_t dirLen = slash - sharedPath + 1;
  int n = snprintf(out, outLen, "%.*s%s_0.bin", (int)dirLen, sharedPath, titleID);
  if (n < 0 || (size_t)n >= outLen)
    return -1;
  return 0;
}

// Copies src to dst. udpfs has no rename, so an empty dst.part marks a copy
// in progress: it is made first and removed last, and a card with a marker
// next to it is copied again (see cardReady)
static int copyCard(const char *src, const char *dst, vmcProgressFunc progress) {
  char part[PATH_MAX + 1];
  if (snprintf(part, sizeof(part), "%s.part", dst) >= (int)sizeof(part))
    return -ENAMETOOLONG;

  int in = open(src, O_RDONLY);
  if (in < 0)
    return in;
  off_t total = lseek(in, 0, SEEK_END);
  lseek(in, 0, SEEK_SET);
  if (total <= 0) {
    close(in);
    return -EIO;
  }

  int marker = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (marker < 0) {
    close(in);
    return marker;
  }
  close(marker);

  int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (out < 0) {
    close(in);
    remove(part);
    return out;
  }

  char *buf = malloc(COPY_CHUNK);
  int ret = buf ? 0 : -ENOMEM;
  size_t done = 0;
  while (!ret && done < (size_t)total) {
    if (progress)
      progress(done, total);
    int n = read(in, buf, COPY_CHUNK);
    if (n <= 0) {
      ret = n < 0 ? n : -EIO;
      break;
    }
    for (int off = 0; off < n;) {
      int w = write(out, buf + off, n - off);
      if (w <= 0) {
        ret = w < 0 ? w : -EIO;
        break;
      }
      off += w;
    }
    done += n;
  }
  free(buf);
  close(in);
  if (close(out) < 0 && !ret)
    ret = -EIO;

  if (ret) {
    remove(dst);
    remove(part);
    return ret;
  }
  if (remove(part))
    DPRINTF("WARN: failed to remove %s\n", part);
  if (progress)
    progress(total, total);
  return 0;
}

// access() and stat() don't report files reliably on udpfs, so a file
// exists when it opens
static int fileExists(const char *path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    return 0;
  close(fd);
  return 1;
}

// A card is ready when it exists without a copy-in-progress marker
static int cardReady(const char *path) {
  char part[PATH_MAX + 1];
  if (!fileExists(path))
    return 0;
  if (snprintf(part, sizeof(part), "%s.part", path) >= (int)sizeof(part))
    return 1;
  return !fileExists(part);
}

void prepareVMCArguments(Target *target, ArgumentList *arguments, vmcProgressFunc progress) {
  Argument *arg = getArgument(arguments, VMC_ARGUMENT);
  VMCMode mode = VMC_MODE_GAME;
  if (arg) {
    if (!arg->isDisabled)
      mode = vmcModeFromValue(arg->value);
    arg->isDisabled = 1; // never passed to Neutrino
  }

  Argument *mc0 = getArgument(arguments, "mc0");
  if (mode == VMC_MODE_OFF) {
    if (mc0)
      mc0->isDisabled = 1;
    return;
  }
  // Per-game cards need a shared card to start from, and are only made on
  // the network share. A title config's own mc0 always wins
  if (mode == VMC_MODE_SHARED || !mc0 || mc0->isDisabled || !mc0->isGlobal || !mc0->value)
    return;
  if (target->device->mode != MODE_UDPFS)
    return;

  char path[PATH_MAX + 1];
  if (vmcGamePath(mc0->value, target->id, path, sizeof(path))) {
    DPRINTF("WARN: no per-game card path for %s\n", target->id);
    return;
  }
  if (!cardReady(path)) {
    DPRINTF("Creating %s from %s\n", path, mc0->value);
    int res = copyCard(mc0->value, path, progress);
    if (res) {
      DPRINTF("WARN: failed to create %s: %d, using the shared card\n", path, res);
      return;
    }
  }
  free(mc0->value);
  mc0->value = strdup(path);
}
