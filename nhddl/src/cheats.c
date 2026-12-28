// Per-title cheats: reads CHEATS/<title ID>.cht (OPL text format) and turns the
// chosen cheats into a config for Neutrino's built-in cheat engine
#include "cheats.h"
#include "devices/devices.h"
#include "dprintf.h"
#include <ctype.h>
#include <strings.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHEAT_FILE_MAX (1024 * 1024)
// The selection is saved as one line in the title config, which is written
// and read through PATH_MAX buffers
#define CHEAT_SELECTION_MAX 900

static const char cheatsPath[] = "/CHEATS";

static char *readFile(const char *path, int *size) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return NULL;
  char *buf = malloc(CHEAT_FILE_MAX + 1);
  if (!buf) {
    fclose(f);
    return NULL;
  }
  int n = fread(buf, 1, CHEAT_FILE_MAX, f);
  fclose(f);
  if (n <= 0) {
    free(buf);
    return NULL;
  }
  buf[n] = '\0';
  *size = n;
  return buf;
}

static int isHex8(const char *s) {
  for (int i = 0; i < 8; i++)
    if (!isxdigit((int)s[i]))
      return 0;
  return 1;
}

// Case-insensitive substring search
static int containsWord(const char *s, const char *word) {
  size_t n = strlen(word);
  for (; *s; s++)
    if (!strncasecmp(s, word, n))
      return 1;
  return 0;
}

static int isMasterName(const char *name) {
  return containsWord(name, "mastercode") || containsWord(name, "master code") || containsWord(name, "enable code") ||
         containsWord(name, "must be on");
}

// Names go into a '|'-separated list in a file where '#' starts a comment
static char *cleanName(const char *s) {
  char *name = strdup(s);
  char *w = name;
  for (const char *r = s; *r; r++)
    if ((*r != '|') && (*r != '#'))
      *w++ = *r;
  *w = '\0';
  return name;
}

static int parseCheats(CheatList *list, char *text) {
  int maxCheats = 64, maxCodes = 256;
  list->cheats = calloc(maxCheats, sizeof(Cheat));
  list->codes = malloc(maxCodes * 2 * sizeof(uint32_t));
  if (!list->cheats || !list->codes)
    return -ENOMEM;

  char *save = NULL;
  for (char *line = strtok_r(text, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
    if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
      line += 3; // UTF-8 BOM
    while (isspace((int)*line))
      line++;
    char *end = line + strlen(line);
    while ((end > line) && isspace((int)end[-1]))
      *--end = '\0';
    if (line[0] == '"') {
      // Title line: "Name (USA) (v1.03) /ID SLUS_209.46"
      if (!list->total && !list->version[0])
        findVersionTag(line, list->version, sizeof(list->version));
      continue;
    }
    if (!*line || !strncmp(line, "//", 2))
      continue;

    if ((end - line >= 17) && isHex8(line) && isspace((int)line[8])) {
      char *val = line + 9;
      while (isspace((int)*val))
        val++;
      if (isHex8(val)) {
        if (!list->total)
          continue; // codes before any name
        if (list->codeTotal == maxCodes) {
          maxCodes *= 2;
          uint32_t *codes = realloc(list->codes, maxCodes * 2 * sizeof(uint32_t));
          if (!codes)
            return -ENOMEM;
          list->codes = codes;
        }
        list->codes[list->codeTotal * 2] = strtoul(line, NULL, 16);
        list->codes[list->codeTotal * 2 + 1] = strtoul(val, NULL, 16);
        list->codeTotal++;
        list->cheats[list->total - 1].codeCount++;
        continue;
      }
    }

    // A name starts a new cheat
    if (list->total == maxCheats) {
      maxCheats *= 2;
      Cheat *cheats = realloc(list->cheats, maxCheats * sizeof(Cheat));
      if (!cheats)
        return -ENOMEM;
      list->cheats = cheats;
    }
    Cheat *c = &list->cheats[list->total++];
    memset(c, 0, sizeof(*c));
    c->name = cleanName(line);
    // The selection is saved by name, so a repeated name gets a number
    int dup = 1;
    size_t len = strlen(c->name);
    for (int i = 0; i < list->total - 1; i++) {
      const char *prev = list->cheats[i].name;
      if (!strncmp(prev, c->name, len) && (!prev[len] || !strncmp(prev + len, " (", 2)))
        dup++;
    }
    if (dup > 1) {
      size_t n = strlen(c->name) + 16;
      char *numbered = malloc(n);
      if (!numbered)
        return -ENOMEM;
      snprintf(numbered, n, "%s (%d)", c->name, dup);
      free(c->name);
      c->name = numbered;
    }
    c->firstCode = list->codeTotal;
    c->isMaster = isMasterName(line);
    c->isDefault = !c->isMaster && containsWord(line, "widescreen");
  }

  for (int i = 0; i < list->total; i++)
    list->cheats[i].isHeader = !list->cheats[i].codeCount;
  return 0;
}

int loadCheats(CheatList *list, Target *target) {
  memset(list, 0, sizeof(*list));
  struct DeviceMapEntry *device = target->device->metadev ? target->device->metadev : target->device;
  char path[PATH_MAX + 1];
  char *text = NULL;
  int size = 0;

  // UDPFS titles: a copy on the HDD first, like cover art
  if (device->mode == MODE_UDPFS) {
    for (int i = 0; !text && (i < MAX_DEVICES); i++)
      if ((deviceModeMap[i].mode == MODE_ATA) && deviceModeMap[i].mountpoint) {
        snprintf(path, sizeof(path), "%s%s/%s.cht", deviceModeMap[i].mountpoint, cheatsPath, target->id);
        text = readFile(path, &size);
      }
  }
  if (!text) {
    snprintf(path, sizeof(path), "%s%s/%s.cht", device->mountpoint, cheatsPath, target->id);
    text = readFile(path, &size);
  }
  if (!text)
    return -ENOENT;

  DPRINTF("Loading cheats from %s\n", path);
  int res = parseCheats(list, text);
  free(text);
  if (res || !list->codeTotal) {
    freeCheats(list);
    return res ? res : -ENOENT;
  }
  return 0;
}

int findVersionTag(const char *name, char *out, size_t outLen) {
  for (const char *p = strstr(name, "(v"); p; p = strstr(p + 1, "(v")) {
    const char *v = p + 1;
    size_t n = 1;
    while (isdigit((int)v[n]) || (v[n] == '.' && isdigit((int)v[n + 1])))
      n++;
    if (n > 1 && v[n] == ')' && n < outLen) {
      memcpy(out, v, n);
      out[n] = '\0';
      return 0;
    }
  }
  return -1;
}

int cheatVersionMismatch(CheatList *list, Target *target) {
  char version[16];
  if (!list->version[0] || !target->name || findVersionTag(target->name, version, sizeof(version)))
    return 0;
  return strcasecmp(list->version, version) != 0;
}

void freeCheats(CheatList *list) {
  for (int i = 0; i < list->total; i++)
    free(list->cheats[i].name);
  free(list->cheats);
  free(list->codes);
  memset(list, 0, sizeof(*list));
}

void applyCheatSelection(CheatList *list, const char *selection) {
  if (!selection)
    return;
  for (int i = 0; i < list->total; i++) {
    Cheat *c = &list->cheats[i];
    if (c->isHeader || c->isMaster)
      continue;
    size_t n = strlen(c->name);
    for (const char *p = selection; *p;) {
      const char *sep = strchr(p, '|');
      size_t len = sep ? (size_t)(sep - p) : strlen(p);
      if ((len == n) && !strncmp(p, c->name, n)) {
        c->enabled = 1;
        break;
      }
      if (!sep)
        break;
      p = sep + 1;
    }
  }
}

void applyDefaultCheats(CheatList *list) {
  for (int i = 0; i < list->total; i++)
    if (list->cheats[i].isDefault && !list->cheats[i].isHeader)
      list->cheats[i].enabled = 1;
}

int hasDefaultCheats(CheatList *list) {
  for (int i = 0; i < list->total; i++)
    if (list->cheats[i].isDefault && !list->cheats[i].isHeader)
      return 1;
  return 0;
}

char *getCheatSelection(CheatList *list) {
  char *out = calloc(1, CHEAT_SELECTION_MAX + 1);
  if (!out)
    return NULL;
  size_t len = 0;
  for (int i = 0; i < list->total; i++) {
    Cheat *c = &list->cheats[i];
    if (!c->enabled || c->isHeader || c->isMaster)
      continue;
    size_t n = strlen(c->name);
    if (len + n + 1 > CHEAT_SELECTION_MAX) {
      DPRINTF("WARN: cheat selection too long, dropping %s\n", c->name);
      continue;
    }
    if (len)
      out[len++] = '|';
    memcpy(out + len, c->name, n);
    len += n;
  }
  if (!len) {
    free(out);
    return NULL;
  }
  return out;
}

static int anyEnabled(CheatList *list) {
  for (int i = 0; i < list->total; i++)
    if (list->cheats[i].enabled && !list->cheats[i].isMaster)
      return 1;
  return 0;
}

static int isHook(uint32_t addr) { return (addr & 0xfe000000) == 0x90000000; }

// Neutrino's engine reads the code list up to the first 0x00000000 0x00000000
// pair (ee_core cheat_api.c SetupCheats), so that pair can't be written as is.
// It is the second line of a type 4 serial write that writes zeros, e.g.
// "40365860 00160001 / 00000000 00000000". Those become one type 2 32-bit
// write per address. Any other all-zero pair is dropped.
// Returns how many address/value pairs code j of c turns into and sets *used
// to the number of input pairs it took. The pairs go to out unless it is NULL.
// It needs room for CHEAT_MAX_CODES pairs (more can't fit in the engine).
static int expandCode(CheatList *list, Cheat *c, int j, uint32_t *out, int *used) {
  uint32_t addr = list->codes[(c->firstCode + j) * 2];
  uint32_t val = list->codes[(c->firstCode + j) * 2 + 1];
  *used = 1;
  if (!addr && !val)
    return 0;
  if ((addr >> 28) == 4 && j + 1 < c->codeCount && !list->codes[(c->firstCode + j + 1) * 2] &&
      !list->codes[(c->firstCode + j + 1) * 2 + 1]) {
    *used = 2;
    uint32_t n = (val >> 16) > CHEAT_MAX_CODES ? CHEAT_MAX_CODES : (val >> 16), step = (val & 0xffff) * 4, a = addr & 0x0fffffff;
    if (out)
      for (uint32_t k = 0; k < n; k++) {
        out[k * 2] = 0x20000000 | ((a + k * step) & 0x0fffffff);
        out[k * 2 + 1] = 0;
      }
    return n;
  }
  if (out) {
    out[0] = addr;
    out[1] = val;
  }
  return 1;
}

// Lines the engine reads for the code that starts with addr (ee_core
// cheat_engine.S): 32-bit increments and types 4, 5 and 6 take two
static int linesInCode(uint32_t addr) {
  switch (addr >> 28) {
  case 3:
    return ((addr >> 20) & 6) == 4 ? 2 : 1;
  case 4:
  case 5:
  case 6:
    return 2;
  default:
    return 1;
  }
}

// Lines after it that a D or E conditional turns off
static int linesSkipped(uint32_t addr, uint32_t val) {
  int n;
  if ((addr >> 28) == 0xd)
    n = val >> 24;
  else if ((addr >> 28) == 0xe)
    n = (addr >> 16) & 0xff;
  else
    return 0;
  return n ? n : 1;
}

// Input lines of c, from j on, that only work together: one code, or a
// conditional and the codes it turns off
static int unitLines(CheatList *list, Cheat *c, int j) {
  int end = j + 1;
  for (int pos = j; pos < end && pos < c->codeCount;) {
    uint32_t addr = list->codes[(c->firstCode + pos) * 2];
    int skipped = linesSkipped(addr, list->codes[(c->firstCode + pos) * 2 + 1]);
    if (skipped && pos + 1 + skipped > end)
      end = pos + 1 + skipped;
    pos += linesInCode(addr);
    if (pos > end)
      end = pos;
  }
  return (end < c->codeCount ? end : c->codeCount) - j;
}

// Adds the codes and hooks in len lines of c from j on, and writes them to f
// unless it is NULL. As in ee_core's SetupCheats, a 9 line is a hook unless the
// line before it starts with 3 or 4, which *afterData tracks
static void addUnit(CheatList *list, Cheat *c, int j, int len, FILE *f, int *codes, int *hooks, int *afterData) {
  static uint32_t pairs[CHEAT_MAX_CODES * 2];
  for (int k = 0, used; k < len; k += used) {
    int n = expandCode(list, c, j + k, pairs, &used);
    for (int m = 0; m < n; m++) {
      uint32_t addr = pairs[m * 2], val = pairs[m * 2 + 1];
      (!*afterData && isHook(addr)) ? (*hooks)++ : (*codes)++;
      *afterData = (addr >> 28) == 3 || (addr >> 28) == 4;
      if (f)
        fprintf(f, "  0x%08lX, 0x%08lX,\n", (unsigned long)addr, (unsigned long)val);
    }
  }
}

// Goes through the mastercodes, then the chosen cheats. With a file it writes
// them, keeping within the engine limits
static void walkCheats(CheatList *list, FILE *f, int *codes, int *hooks) {
  *codes = *hooks = 0;
  int afterData = 0;
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < list->total; i++) {
      Cheat *c = &list->cheats[i];
      if ((pass == 0) ? !c->isMaster : (c->isMaster || !c->enabled))
        continue;
      for (int j = 0, len; j < c->codeCount; j += len) {
        len = unitLines(list, c, j);
        // A code is written whole or not at all
        if (f) {
          int newCodes = *codes, newHooks = *hooks, newAfterData = afterData;
          addUnit(list, c, j, len, NULL, &newCodes, &newHooks, &newAfterData);
          if (newCodes > CHEAT_MAX_CODES || newHooks > CHEAT_MAX_HOOKS) {
            DPRINTF("WARN: cheat engine is full, skipping the rest of %s\n", c->name);
            break;
          }
        }
        addUnit(list, c, j, len, f, codes, hooks, &afterData);
      }
    }
  }
}

void countCheatCodes(CheatList *list, int *codes, int *hooks) {
  *codes = *hooks = 0;
  if (anyEnabled(list))
    walkCheats(list, NULL, codes, hooks);
}

// fclose alone doesn't report a write that failed earlier
static int closeConfig(FILE *f) {
  int failed = ferror(f);
  return fclose(f) || failed;
}

int writeCheatConfig(CheatList *list, const char *settings, const char *path) {
  int hasCheats = list && anyEnabled(list);
  if (!hasCheats && !(settings && settings[0]))
    return 0;
  FILE *f = fopen(path, "wb");
  if (!f)
    return -ENOENT;
  fputs("# Written by NHDDL at launch: this title's settings and cheats\n", f);
  if (settings)
    fputs(settings, f);
  if (!hasCheats)
    return closeConfig(f) ? -EIO : 1;
  // Neutrino reads the list from the eecore table (loader config.c,
  // load_config_eecore), like compat.toml's eecore.cheats
  fputs("[eecore]\ncheats = [\n", f);
  int codes, hooks;
  walkCheats(list, f, &codes, &hooks);
  int written = codes + hooks;
  fputs("]\n", f);
  if (closeConfig(f))
    return -EIO;
  return written + 1;
}

// Arguments that hold long paths. They go in the config file as Neutrino's
// default_<name> settings instead of on the command line. The PS2 kernel
// passes at most 256 bytes of arguments to a program, and a launch with more
// hangs on a black screen before Neutrino starts
static const char *const movedArguments[] = {"dvd", "mc0", "mc1"};
#define MOVED_ARGUMENT_COUNT (int)(sizeof(movedArguments) / sizeof(movedArguments[0]))

// The settings lines of the launch config that was written last, with the
// depends line of a title that has its own cfg
static char launchSettings[(MOVED_ARGUMENT_COUNT + 1) * (PATH_MAX * 2 + 64)];
static int launchSettingsWritten = 0;

const char *launchConfigSettings(void) {
  return launchSettingsWritten ? launchSettings : "";
}

// What the last launch did about cheats, for the launch record
static char cheatStatus[96] = "";

const char *cheatLaunchStatus(void) {
  return cheatStatus;
}

// Appends value to out as the inside of a TOML basic string, then end
static void appendQuoted(char *out, size_t size, const char *value, const char *end) {
  size_t n = strlen(out);
  for (const char *c = value; *c && n + 4 < size; c++) {
    if (*c == '"' || *c == '\\')
      out[n++] = '\\';
    out[n++] = *c;
  }
  snprintf(out + n, size - n, "%s", end);
}

// Appends default_<name> = "<value>" to out
static void appendSetting(char *out, size_t size, const char *name, const char *value) {
  size_t n = strlen(out);
  snprintf(out + n, size - n, "default_%s = \"", name);
  appendQuoted(out, size, value, "\"\n");
}

void prepareCheatArguments(Target *target, ArgumentList *arguments, const char *neutrinoPath) {
  // Without a cheat setting for the title, the defaults apply
  Argument *arg = getArgument(arguments, CHEAT_ARGUMENT);
  int wanted = 1;
  if (arg) {
    wanted = !arg->isDisabled && arg->value && arg->value[0];
    arg->isDisabled = 1; // never passed to Neutrino as is
  }

  // Neutrino takes one -cfg. A title's own one is loaded by the launch config
  Argument *cfg = getArgument(arguments, "cfg");
  const char *ownCfg = NULL;
  launchSettingsWritten = 0;
  if (cfg && !cfg->isDisabled && (!cfg->value || strcmp(cfg->value, LAUNCH_CONFIG_NAME))) {
    DPRINTF("WARN: cfg is already set, cheats are not applied\n");
    snprintf(cheatStatus, sizeof(cheatStatus), "cheats: not applied, this title has its own cfg");
    if (!cfg->value || !cfg->value[0])
      return;
    ownCfg = cfg->value;
    wanted = 0;
  }

  // The long path arguments go into the config file. Neutrino loads the files
  // in depends in order and before the file that names them, so with its own
  // cfg the paths go in a file of their own that the title's cfg can override
  char *settings = launchSettings;
  settings[0] = '\0';
  char depends[PATH_MAX * 2 + 64] = "";
  if (ownCfg) {
    snprintf(depends, sizeof(depends), "depends = [\"" LAUNCH_PATHS_NAME "\", \"");
    appendQuoted(depends, sizeof(depends), ownCfg, "\"]\n");
    strcpy(settings, depends);
  }
  Argument *moved[MOVED_ARGUMENT_COUNT];
  for (int i = 0; i < MOVED_ARGUMENT_COUNT; i++) {
    moved[i] = getArgument(arguments, movedArguments[i]);
    if (moved[i] && (moved[i]->isDisabled || !moved[i]->value || !moved[i]->value[0]))
      moved[i] = NULL;
    if (moved[i])
      appendSetting(settings, sizeof(launchSettings), movedArguments[i], moved[i]->value);
  }

  CheatList list;
  int hasList = 0;
  if (!ownCfg)
    snprintf(cheatStatus, sizeof(cheatStatus), "cheats: off for this title");
  else if (!settings[strlen(depends)])
    return; // nothing to move, -cfg stays as it is
  if (wanted) {
    if (loadCheats(&list, target)) {
      DPRINTF("WARN: no cheat file for %s\n", target->id);
      snprintf(cheatStatus, sizeof(cheatStatus), "cheats: no cheat file for %s", target->id);
    } else if (cheatVersionMismatch(&list, target)) {
      char version[16] = "";
      findVersionTag(target->name, version, sizeof(version));
      DPRINTF("WARN: the cheats are for %s, the title is %s; not applying them\n", list.version, version);
      snprintf(cheatStatus, sizeof(cheatStatus), "cheats: not applied, they are for %s and this is %s", list.version, version);
      freeCheats(&list);
    } else {
      hasList = 1;
      if (arg)
        applyCheatSelection(&list, arg->value);
      else
        applyDefaultCheats(&list);
      int codes, hooks;
      countCheatCodes(&list, &codes, &hooks);
      snprintf(cheatStatus, sizeof(cheatStatus), "cheats: %d codes, %d hooks", codes, hooks);
    }
  }

  // Neutrino reads -cfg files from config/ next to neutrino.elf, or from
  // the folder itself in the flat layout. Which one it uses can't be checked
  // reliably from here (access() misreports files on some devices), so the
  // file is written to both. The write into config/ fails when there is no
  // such folder
  char path[PATH_MAX + 1];
  strncpy(path, neutrinoPath, PATH_MAX);
  path[PATH_MAX] = '\0';
  char *slash = strrchr(path, '/');
  if (!slash)
    slash = strrchr(path, ':');
  int res = -ENOENT;
  if (slash) {
    slash[1] = '\0';
    size_t dirLen = strlen(path);
    static const char *const dirs[] = {"config/", ""};
    for (int i = 0; i < 2; i++) {
      int written = 1;
      if (ownCfg) {
        snprintf(path + dirLen, sizeof(path) - dirLen, "%s" LAUNCH_PATHS_NAME ".toml", dirs[i]);
        written = writeCheatConfig(NULL, settings + strlen(depends), path);
      }
      if (written > 0) {
        snprintf(path + dirLen, sizeof(path) - dirLen, "%s" LAUNCH_CONFIG_NAME ".toml", dirs[i]);
        written = writeCheatConfig(hasList ? &list : NULL, ownCfg ? depends : settings, path);
      }
      if (written > 0) {
        DPRINTF("Wrote the launch config to %s\n", path);
        res = written;
      } else {
        DPRINTF("WARN: failed to write %s: %d\n", path, written);
        if (res <= 0)
          res = written;
        if (res == -EIO)
          break; // Neutrino would read this incomplete file, not the next one
      }
    }
  }
  if (res < 0 && hasList && anyEnabled(&list))
    snprintf(cheatStatus, sizeof(cheatStatus), "cheats: not applied, the launch config could not be written");
  if (hasList)
    freeCheats(&list);
  if (res <= 0)
    return; // the arguments stay on the command line, without cheats

  launchSettingsWritten = 1;
  for (int i = 0; i < MOVED_ARGUMENT_COUNT; i++)
    if (moved[i])
      moved[i]->isDisabled = 1;
  if (cfg) {
    free(cfg->value);
    cfg->value = strdup(LAUNCH_CONFIG_NAME);
    cfg->isDisabled = 0;
  } else
    appendArgument(arguments, newArgument("cfg", LAUNCH_CONFIG_NAME));
}
