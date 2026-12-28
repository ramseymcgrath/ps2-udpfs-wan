#ifndef _CHEATS_H_
#define _CHEATS_H_

#include "options.h"
#include "target.h"
#include <stddef.h>
#include <stdint.h>

// Neutrino's cheat engine limits (ee_core cheat_engine.h)
#define CHEAT_MAX_HOOKS 5
#define CHEAT_MAX_CODES 250
// Name of the launch argument that holds the chosen cheats, as names
// separated by '|'. NHDDL turns it into a Neutrino config at launch
#define CHEAT_ARGUMENT "cheats"

typedef struct {
  char *name;
  int firstCode; // index of the first address/value pair in CheatList.codes
  int codeCount;
  int isHeader; // a name without codes, shown as a section heading
  int isMaster; // applied whenever any cheat is on
  int isDefault; // on for titles without a cheat setting (widescreen patches)
  int enabled;
} Cheat;

typedef struct {
  int total;
  Cheat *cheats;
  uint32_t *codes; // address/value pairs
  int codeTotal;
  // Game version the codes were written for, from the file's title line,
  // e.g. "v1.03" ("" if it names none)
  char version[16];
} CheatList;

// Loads CHEATS/<title ID>.cht for the target, trying the HDD before a UDPFS
// server. Returns 0, -ENOENT if the title has no cheats or another negative
// error
int loadCheats(CheatList *list, Target *target);
void freeCheats(CheatList *list);

// Finds the version tag of a release name, "(v1.03)" -> "v1.03". Returns
// 0, or -1 if the name has none
int findVersionTag(const char *name, char *out, size_t outLen);
// Reports whether the cheats were written for another release of the game
// than the target: both name a version and they differ. Codes are memory
// addresses, so they only work on the release they were made for
int cheatVersionMismatch(CheatList *list, Target *target);

// Enables the cheats named in a '|'-separated list
void applyCheatSelection(CheatList *list, const char *selection);
// Enables the cheats that are on by default, for titles without a setting
void applyDefaultCheats(CheatList *list);
int hasDefaultCheats(CheatList *list);
// Returns the enabled cheats as a '|'-separated list, or NULL if none are on.
// The caller frees it
char *getCheatSelection(CheatList *list);

// Counts the codes and hooks the enabled cheats need, mastercodes included
void countCheatCodes(CheatList *list, int *codes, int *hooks);

// Name of the Neutrino config NHDDL writes at launch (passed as -cfg)
#define LAUNCH_CONFIG_NAME "nhddl-launch"

// Config with the long path arguments for a title that has its own cfg.
// The launch config depends on it and then on the title's cfg
#define LAUNCH_PATHS_NAME "nhddl-paths"

// Writes a Neutrino config: the settings lines (may be NULL), then the
// enabled cheats of list (may be NULL) as the eecore cheats array.
// Returns a positive number when the file was written, 0 when there was
// nothing to write, -ENOENT when the file couldn't be created, or -EIO when it
// is incomplete
int writeCheatConfig(CheatList *list, const char *settings, const char *path);

// Writes the launch config to config/ and next to neutrino.elf and passes it
// with -cfg. It holds the title's cheats and the long path arguments (dvd,
// mc0, mc1), which come off the command line to keep it within the kernel's
// 256 bytes. A title with its own cfg gets no cheats, and the launch config
// loads that cfg after the paths, so its settings still win.
// Called right before launch
void prepareCheatArguments(Target *target, ArgumentList *arguments, const char *neutrinoPath);

// One line on whether the last launch applied cheats and why not, for the
// launch record ("" before the first launch)
const char *cheatLaunchStatus(void);

// The settings lines (depends, default_dvd and so on) of the launch config that
// prepareCheatArguments wrote, or "" when it wrote none
const char *launchConfigSettings(void);

#endif
