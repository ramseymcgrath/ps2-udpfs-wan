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
  // The server makes a missing card from the shared one when it's first
  // opened (udpfsd -vmc-template). Opening it here makes sure it exists
  // before Neutrino needs it; a server that doesn't make cards leaves the
  // game on the shared card
  if (!cardOpens(path)) {
    DPRINTF("WARN: %s isn't available, using the shared card\n", path);
    return;
  }
  free(mc0->value);
  mc0->value = strdup(path);
}
