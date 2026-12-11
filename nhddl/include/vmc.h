#ifndef _VMC_H_
#define _VMC_H_

#include "options.h"
#include "target.h"
#include <stddef.h>

// Name of the title option that picks the memory card. It is never passed to
// Neutrino: NHDDL turns it into (or removes) the mc0 argument at launch.
//   absent or "game": the title's own card, VMC/<title ID>_0.bin next to the
//                     shared card from global.yaml's mc0
//   "shared":         mc0 as configured
//   "off":            no memory card emulation
#define VMC_ARGUMENT "vmc"

typedef enum {
  VMC_MODE_GAME = 0,
  VMC_MODE_SHARED,
  VMC_MODE_OFF,
} VMCMode;

VMCMode vmcModeFromValue(const char *value);
const char *vmcModeValue(VMCMode mode);

// Writes the title's card path to out: sharedPath's folder, then
// "<titleID>_0.bin". Returns -1 if it doesn't fit or sharedPath has no folder.
int vmcGamePath(const char *sharedPath, const char *titleID, char *out, size_t outLen);

// Reports card copy progress: done and total in bytes
typedef void (*vmcProgressFunc)(size_t done, size_t total);

// Applies the title's memory card choice to the launch arguments. With the
// per-game card, creates it on first launch as a copy of the shared card, so
// existing saves carry over. Falls back to the shared card when there is no
// title ID, the title isn't on the network share, or the copy fails.
void prepareVMCArguments(Target *target, ArgumentList *arguments, vmcProgressFunc progress);

#endif
