#include "cheats.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ELF "mass0:/neutrino/neutrino.elf"
#define IN_CONFIG "mass0:/neutrino/config/" LAUNCH_CONFIG_NAME ".toml"
#define FLAT "mass0:/neutrino/" LAUNCH_CONFIG_NAME ".toml"

struct DeviceMapEntry deviceModeMap[MAX_DEVICES] = {{.mountpoint = "mass0:", .mode = MODE_ATA}};

static char gameName[] = "Game", gamePath[] = "mass0:/DVD/Game.iso", gameID[] = "SLUS_209.46";
static Target game = {.name = gameName, .fullPath = gamePath, .id = gameID, .device = &deviceModeMap[0]};

// The parts of options.c that cheats.c uses
Argument *newArgument(const char *name, char *value) {
  Argument *arg = calloc(1, sizeof(*arg));
  arg->arg = strdup(name);
  arg->value = strdup(value);
  return arg;
}

void appendArgument(ArgumentList *list, Argument *arg) {
  arg->prev = list->last;
  if (list->last)
    list->last->next = arg;
  else
    list->first = arg;
  list->last = arg;
  list->total++;
}

Argument *getArgument(ArgumentList *list, const char *name) {
  for (Argument *arg = list->first; arg; arg = arg->next)
    if (!strcmp(arg->arg, name))
      return arg;
  return NULL;
}

static ArgumentList prepare(int withCfg) {
  ArgumentList list = {0};
  appendArgument(&list, newArgument("dvd", gamePath));
  if (withCfg)
    appendArgument(&list, newArgument("cfg", "own"));
  prepareCheatArguments(&game, &list, ELF);
  return list;
}

static void clear(ArgumentList *list) {
  for (Argument *arg = list->first, *next; arg; arg = next) {
    next = arg->next;
    free(arg->arg);
    free(arg->value);
    free(arg);
  }
}

static int fileHas(const char *path, const char *text) {
  char buf[1024];
  FILE *f = fopen(path, "rb");
  if (!f)
    return 0;
  buf[fread(buf, 1, sizeof(buf) - 1, f)] = '\0';
  fclose(f);
  return strstr(buf, text) != NULL;
}

// The launch has no config: the path stays on the command line
static void notWritten(void) {
  ArgumentList list = prepare(0);
  assert(!strcmp(cheatLaunchStatus(), "cheats: not applied, the launch config could not be written"));
  assert(!launchConfigSettings()[0] && !getArgument(&list, "cfg") && !getArgument(&list, "dvd")->isDisabled);
  clear(&list);
}

int main(void) {
  assert(!mkdir("mass0:", 0777) && !mkdir("mass0:/CHEATS", 0777));
  FILE *f = fopen("mass0:/CHEATS/SLUS_209.46.cht", "wb");
  fputs("\"Game\"\nWidescreen\n20123456 3F400000\n", f);
  assert(!fclose(f));

  // No neutrino folder: nothing can be written
  notWritten();

  // Flat layout: the write into config/ fails, which is normal
  assert(!mkdir("mass0:/neutrino", 0777));
  ArgumentList list = prepare(0);
  assert(!strcmp(cheatLaunchStatus(), "cheats: 1 codes, 0 hooks"));
  assert(fileHas(FLAT, "0x20123456") && !strcmp(getArgument(&list, "cfg")->value, LAUNCH_CONFIG_NAME));
  assert(getArgument(&list, "dvd")->isDisabled && launchConfigSettings()[0]);
  clear(&list);

  // The drive is full
  assert(!unlink(FLAT) && !symlink("/dev/full", FLAT));
  notWritten();

  // Neutrino reads config/ when it is there, so the copy next to it doesn't help
  assert(!unlink(FLAT) && !mkdir("mass0:/neutrino/config", 0777) && !symlink("/dev/full", IN_CONFIG));
  notWritten();
  assert(!unlink(IN_CONFIG));

  // A title with its own cfg gets no cheats
  list = prepare(1);
  assert(!strcmp(cheatLaunchStatus(), "cheats: not applied, this title has its own cfg"));
  assert(!strcmp(getArgument(&list, "cfg")->value, "own"));
  clear(&list);
  return 0;
}
