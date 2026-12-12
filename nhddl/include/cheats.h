#ifndef _CHEATS_H_
#define _CHEATS_H_

#include "options.h"
#include "target.h"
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
} CheatList;

// Loads CHEATS/<title ID>.cht for the target, trying the HDD before a UDPFS
// server. Returns 0, or -ENOENT if the title has no cheats
int loadCheats(CheatList *list, Target *target);
void freeCheats(CheatList *list);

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

// Writes a Neutrino config: the settings lines (may be NULL), then the
// enabled cheats of list (may be NULL) as the eecore cheats array.
// Returns a positive number when the file was written, 0 when there was
// nothing to write, or a negative error
int writeCheatConfig(CheatList *list, const char *settings, const char *path);

// Writes the launch config next to neutrino.elf and passes it with -cfg:
// the title's cheats, and the long path arguments (dvd, mc0, mc1), which are
// taken off the command line to keep it under the kernel's 256 bytes.
// Called right before launch
void prepareCheatArguments(Target *target, ArgumentList *arguments, const char *neutrinoPath);

// The settings lines (default_dvd and so on) of the launch config that
// prepareCheatArguments wrote, or "" when it wrote none
const char *launchConfigSettings(void);

#endif
