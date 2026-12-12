// Per-game memory cards on the network share and local drives
#include "vmc.h"
#include "localcopy.h"
#include "devices/devices.h"
#include "dprintf.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

int vmcLocalPath(const char *mountpoint, const char *sharedPath, const char *id, char *out, size_t len) {
  if (sharedPath && *sharedPath)
    return vmcGamePath(sharedPath, id, out, len);
  if (!id || !*id)
    return -1;
  int n = snprintf(out, len, "%s/VMC/%s_0.bin", mountpoint, id);
  return n < 0 || (size_t)n >= len ? -1 : 0;
}

int vmcDevicePath(struct DeviceMapEntry *device, const char *id, char *out, size_t len) {
  ArgumentList *globals = calloc(1, sizeof(*globals));
  if (!globals)
    return -1;
  // The options parser already prefixes paths starting with a slash.
  int res = getGlobalLaunchArguments(globals, device);
  if (!res || res == -ENOENT) {
    Argument *mc0 = getArgument(globals, "mc0");
    const char *shared = mc0 && !mc0->isDisabled ? mc0->value : NULL;
    if (isLocalDrive(device))
      res = vmcLocalPath(device->mountpoint, shared, id, out, len);
    else
      res = shared && *shared ? vmcGamePath(shared, id, out, len) : 1;
  } else {
    res = -1;
  }
  freeArgumentList(globals);
  return res;
}

// access() and stat() don't report files reliably on udpfs, so a card exists
// when it opens. It is opened for reading and writing, as Neutrino opens it:
// after a reboot the server still holds the card open for the last game
// session, and only shares it with an open that asks for the same access
static int cardOpens(const char *path) {
  int fd = open(path, O_RDWR);
  if (fd < 0)
    return 0;
  close(fd);
  return 1;
}

// What the last launch decided about the memory card, for the launch record
static char vmcStatus[PATH_MAX + 96] = "";

const char *vmcLaunchStatus(void) {
  return vmcStatus;
}

void prepareVMCArguments(Target *target, ArgumentList *arguments) {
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
    snprintf(vmcStatus, sizeof(vmcStatus), "memory card: off for this title");
    return;
  }
  char path[PATH_MAX + 1];
  if (mode == VMC_MODE_GAME && isLocalDrive(target->device) && (!mc0 || (mc0->isGlobal && !mc0->isDisabled))) {
    if (vmcDevicePath(target->device, target->id, path, sizeof(path)) || !cardOpens(path)) {
      snprintf(vmcStatus, sizeof(vmcStatus), "memory card: local game card unavailable, keeping configured settings");
      return;
    }
    if (mc0) {
      free(mc0->value);
      mc0->value = strdup(path);
    } else {
      insertArgument(arguments, "mc0", path);
    }
    snprintf(vmcStatus, sizeof(vmcStatus), "memory card: %s", path);
    return;
  }
  // Per-game cards need a shared card to start from, and are only made on
  // the network share. A title config's own mc0 always wins
  if (mode == VMC_MODE_SHARED || !mc0 || mc0->isDisabled || !mc0->isGlobal || !mc0->value) {
    snprintf(vmcStatus, sizeof(vmcStatus), "memory card: no per-game card (%s)",
             (mode == VMC_MODE_SHARED) ? "title uses the shared card" : !mc0 ? "no mc0 set" : mc0->isDisabled ? "mc0 is off" : !mc0->isGlobal ? "title has its own mc0" : "mc0 is empty");
    return;
  }
  if (target->device->mode != MODE_UDPFS) {
    snprintf(vmcStatus, sizeof(vmcStatus), "memory card: no per-game card (title isn't on the network share)");
    return;
  }

  if (vmcGamePath(mc0->value, target->id, path, sizeof(path))) {
    DPRINTF("WARN: no per-game card path for %s\n", target->id);
    snprintf(vmcStatus, sizeof(vmcStatus), "memory card: no per-game card (no path for ID '%s' from %s)", target->id, mc0->value);
    return;
  }
  // The server makes a missing card from the shared one when it's first
  // opened (udpfsd -vmc-template). Opening it here makes sure it exists
  // before Neutrino needs it. A server that doesn't make cards leaves the
  // game on the shared card
  errno = 0;
  if (!cardOpens(path)) {
    DPRINTF("WARN: %s isn't available, using the shared card\n", path);
    snprintf(vmcStatus, sizeof(vmcStatus), "memory card: %s didn't open (errno %d), using the shared card", path, errno);
    return;
  }
  snprintf(vmcStatus, sizeof(vmcStatus), "memory card: %s", path);
  free(mc0->value);
  mc0->value = strdup(path);
}
