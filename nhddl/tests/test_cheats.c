#include "argvlimit.h"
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

#define PATHS "mass0:/neutrino/config/" LAUNCH_PATHS_NAME ".toml"

// Formats the command line as neutrino.c's assembleArgv does
static int commandLine(ArgumentList *list, char argv[][300]) {
  int argc = 1;
  strcpy(argv[0], ELF);
  for (Argument *arg = list->first; arg; arg = arg->next)
    if (!arg->isDisabled)
      snprintf(argv[argc++], 300, arg->value[0] ? "-%s=%s" : "-%s", arg->arg, arg->value);
  return argc;
}

// A title with its own cfg gets no cheats, but its long paths still move
static void ownCfgTitle(void) {
  static char iso[] = "udpfs:/DVD/Grand Theft Auto - San Andreas (USA) (v3.00).iso";
  static const char *const example[][2] = {
      {"bsd", "udpfs"},
      {"dvd", iso},
      {"qb", ""},
      {"ip", "192.168.1.50,mask=255.255.255.0,gw=192.168.1.1,dns=192.168.1.1"},
      {"server", "ps2.example.com"},
      {"key", "000102030405060708090a0b0c0d0e0f"},
      {"mc0", "udpfs:/VMC/SLUS_209.46_0.bin"},
      {"cfg", "udpfs-ra0"},
  };
  ArgumentList list = {0};
  for (int i = 0; i < 8; i++)
    appendArgument(&list, newArgument(example[i][0], (char *)example[i][1]));

  static char strings[ELF_MAX_ARGS][300];
  char *argv[ELF_MAX_ARGS];
  for (int i = 0; i < ELF_MAX_ARGS; i++)
    argv[i] = strings[i];
  int argc = commandLine(&list, strings);
  assert(argumentBytes(argc, argv) > ELF_MAX_ARG_BYTES);

  prepareCheatArguments(&game, &list, ELF);
  assert(!strcmp(cheatLaunchStatus(), "cheats: not applied, this title has its own cfg"));
  assert(!strcmp(getArgument(&list, "cfg")->value, LAUNCH_CONFIG_NAME));
  assert(getArgument(&list, "dvd")->isDisabled && getArgument(&list, "mc0")->isDisabled);
  argc = commandLine(&list, strings);
  assert(argumentsFit(argc, argv));
  // The paths load first, so the title's cfg can override them
  assert(fileHas(IN_CONFIG, "depends = [\"" LAUNCH_PATHS_NAME "\", \"udpfs-ra0\"]\n"));
  assert(!fileHas(IN_CONFIG, "default_") && !fileHas(IN_CONFIG, "cheats = ["));
  assert(fileHas(PATHS, "default_dvd = \"udpfs:/DVD/Grand Theft Auto"));
  assert(fileHas(PATHS, "default_mc0 = \"udpfs:/VMC/SLUS_209.46_0.bin\"") && !fileHas(PATHS, "depends"));
  assert(strstr(launchConfigSettings(), "depends") && strstr(launchConfigSettings(), "default_dvd"));
  clear(&list);

  // The paths can't be written: the title keeps its cfg
  assert(!unlink(PATHS) && !symlink("/dev/full", PATHS));
  list = prepare(1);
  assert(!strcmp(getArgument(&list, "cfg")->value, "own") && !getArgument(&list, "dvd")->isDisabled);
  assert(!launchConfigSettings()[0]);
  clear(&list);
  assert(!unlink(PATHS));
}

static void argumentLimits(void) {
  char text[ELF_MAX_ARG_BYTES + 1];
  memset(text, 'a', sizeof(text));
  text[ELF_MAX_ARG_BYTES - 1] = '\0';
  char *argv[ELF_MAX_ARGS + 1] = {text};
  assert(argumentBytes(1, argv) == ELF_MAX_ARG_BYTES && argumentsFit(1, argv));
  text[ELF_MAX_ARG_BYTES - 1] = 'a';
  text[ELF_MAX_ARG_BYTES] = '\0';
  assert(!argumentsFit(1, argv));
  for (int i = 0; i <= ELF_MAX_ARGS; i++)
    argv[i] = "";
  assert(argumentsFit(ELF_MAX_ARGS, argv) && !argumentsFit(ELF_MAX_ARGS + 1, argv));
}

// Lines of one value in the config that was written
static int linesWritten(const char *path, const char *addr) {
  FILE *f = fopen(path, "rb");
  assert(f);
  char line[64];
  int n = 0;
  while (fgets(line, sizeof(line), f))
    n += strstr(line, addr) != NULL;
  assert(!fclose(f));
  return n;
}

// A code that needs more lines than are left is left out whole
static void wholeCodes(void) {
  // The first line of each kind of code, and how many lines it takes
  static const struct {
    uint32_t addr, val;
    int lines;
  } kinds[] = {
      {0x30400000, 1, 2},          // 32-bit increment
      {0x40100000, 0x00020001, 2}, // serial write
      {0x50100000, 4, 2},          // copy
      {0x60100000, 4, 2},          // pointer write
      {0xD0100000, 0x02000000, 3}, // two lines if equal
      {0xE0020000, 0x00100000, 3}, // the same as an E code
  };
  static uint32_t codes[(CHEAT_MAX_CODES + 8) * 2];
  for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) {
    for (int fits = 0; fits < 2; fits++) {
      int filler = CHEAT_MAX_CODES - kinds[i].lines + !fits;
      for (int j = 0; j < filler; j++) {
        codes[j * 2] = 0x20100000;
        codes[j * 2 + 1] = 1;
      }
      for (int j = filler; j < filler + kinds[i].lines; j++) {
        codes[j * 2] = 0x20200000;
        codes[j * 2 + 1] = 2;
      }
      codes[filler * 2] = kinds[i].addr;
      codes[filler * 2 + 1] = kinds[i].val;
      Cheat cheat = {.name = "big", .codeCount = filler + kinds[i].lines, .enabled = 1};
      CheatList list = {.total = 1, .cheats = &cheat, .codes = codes};
      assert(writeCheatConfig(&list, "", "cheats.toml") == (fits ? CHEAT_MAX_CODES : filler) + 1);
      assert(linesWritten("cheats.toml", "0x20200000") == (fits ? kinds[i].lines - 1 : 0));
    }
  }
}

// Every 9 line is a hook to the engine, in a mastercode or not
static void hookLimit(void) {
  static uint32_t codes[] = {
      0x90100000, 1, 0x90100004, 1, 0x90100008, 1, 0x9010000C, 1, 0x90100010, 1, 0x90100014, 1,
      // The second line of a serial write isn't one
      0x40200000, 0x00020001, 0x90000000, 0,
  };
  Cheat cheats[7] = {{.name = "serial", .firstCode = 6, .codeCount = 2, .enabled = 1}};
  for (int i = 0; i < 6; i++)
    cheats[i + 1] = (Cheat){.name = "hook", .firstCode = i, .codeCount = 1, .enabled = 1};
  CheatList list = {.total = 7, .cheats = cheats, .codes = codes};
  int count, hooks;
  countCheatCodes(&list, &count, &hooks);
  assert(count == 2 && hooks == 6);
  assert(writeCheatConfig(&list, "", "cheats.toml") == 2 + CHEAT_MAX_HOOKS + 1);
  assert(linesWritten("cheats.toml", "0x90100010") == 1 && !linesWritten("cheats.toml", "0x90100014"));
}

int main(void) {
  wholeCodes();
  hookLimit();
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

  ownCfgTitle();
  argumentLimits();
  return 0;
}
