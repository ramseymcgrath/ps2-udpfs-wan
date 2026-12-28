// Keeps memory cards on the UDPFS server and the PS2's drive in sync
#define NEWLIB_PORT_AWARE
#include "cardsync.h"
#include "common.h"
#include "dprintf.h"
#include "localcopy.h"
#include "options.h"
#include "plays.h"
#include "sha256.h"
#include "ui/copy.h"
#include "vmc.h"
#include <dirent.h>
#include <errno.h>
#include <fileXio_rpc.h>
#include <io_common.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// fileXio RPC packets hold 512 bytes per path including the terminator
#define CARD_PATH_SIZE 512
// Folder udpfsd serves the list and the cards from
#define SERVER_CARDS "/.udpfs-cards/"
// Name of the state file in the configuration directory on the drive
#define STATE_FILE "cardsync.txt"
// How long to wait for the server to hash its cards, on start and before a game
#define START_WAIT_MS 10000
#define GAME_WAIT_MS 3000

// A "<SHA-256> <value> <path>" line of the server's list or the state file
typedef struct CardEntry {
  struct CardEntry *next;
  char sum[65];   // Empty for a card without saves ("-" in the file)
  uint32_t value; // Time of the last change on the server. In the state file, 1 if a game may have changed the drive's card
  char path[];    // Relative to the share
} CardEntry;

typedef struct {
  struct DeviceMapEntry *server, *drive;
  unsigned char *buffer;
  char blank[65];   // SHA-256 of the card the server makes new cards from
  CardEntry *cards; // Cards with saves on the server
  CardEntry *state; // SHA-256 of each card when both copies were last the same
  Target *target;   // Title shown on the screen
  int quiet;        // Don't ask or report problems
} CardSync;

CardAction chooseCardAction(const char *server, const char *local, const char *synced) {
  if (!strcmp(server, local))
    return CARD_KEEP;
  if (!*local)
    return CARD_DOWNLOAD;
  if (!*server)
    return CARD_UPLOAD;
  if (!strcmp(server, synced))
    return CARD_UPLOAD;
  if (!strcmp(local, synced))
    return CARD_DOWNLOAD;
  return CARD_ASK;
}

static CardEntry *findEntry(CardEntry *entries, const char *path) {
  while (entries && strcasecmp(entries->path, path))
    entries = entries->next;
  return entries;
}

static CardEntry *addEntry(CardEntry **entries, const char *path) {
  CardEntry *entry = calloc(1, sizeof(*entry) + strlen(path) + 1);
  if (!entry)
    return NULL;
  strcpy(entry->path, path);
  entry->next = *entries;
  *entries = entry;
  return entry;
}

static void freeEntries(CardEntry *entries) {
  while (entries) {
    CardEntry *next = entries->next;
    free(entries);
    entries = next;
  }
}

// Changes text and ignores lines that aren't valid
static CardEntry *parseEntries(char *text) {
  CardEntry *entries = NULL;
  uint8_t digest[32];
  char *rest = text, *line;
  while ((line = strtok_r(rest, "\r\n", &rest))) {
    char *value = strchr(line, ' '), *path = value ? strchr(value + 1, ' ') : NULL;
    if (!path || !path[1])
      continue;
    *value++ = '\0';
    *path++ = '\0';
    int blank = !strcmp(line, "-");
    if (!blank && (strlen(line) != 64 || sha256_parse_hex(line, digest)))
      continue;
    CardEntry *entry = addEntry(&entries, path);
    if (!entry)
      break;
    if (!blank)
      strcpy(entry->sum, line);
    entry->value = strtoul(value, NULL, 10);
  }
  return entries;
}

// Reads a small file. Returns its text or NULL with the error in res
static char *readText(const char *path, int *res) {
  int fd = fileXioOpen(path, FIO_O_RDONLY);
  *res = fd;
  if (fd < 0)
    return NULL;
  *res = -EIO;
  int64_t size = fileXioLseek64(fd, 0, FIO_SEEK_END);
  char *text = size >= 0 && size < COPY_CHUNK ? memalign(64, size + 1) : NULL;
  if (text && (fileXioLseek64(fd, 0, FIO_SEEK_SET) != 0 || readAll(fd, (unsigned char *)text, size))) {
    free(text);
    text = NULL;
  }
  if (text) {
    text[size] = '\0';
    *res = 0;
  }
  fileXioClose(fd);
  return text;
}

// The drive to sync with: the HDD, or the first local drive without one
static struct DeviceMapEntry *findDrive(void) {
  for (int i = 0; i < MAX_DEVICES; i++)
    if (deviceModeMap[i].mountpoint && deviceModeMap[i].mode == MODE_ATA && isLocalDrive(&deviceModeMap[i]))
      return &deviceModeMap[i];
  return firstLocalDrive();
}

static struct DeviceMapEntry *findServer(void) {
  for (int i = 0; i < MAX_DEVICES; i++)
    if (deviceModeMap[i].mountpoint && deviceModeMap[i].mode == MODE_UDPFS)
      return &deviceModeMap[i];
  return NULL;
}

static CardEntry *loadState(struct DeviceMapEntry *drive) {
  char path[PATH_MAX + 1];
  int res;
  buildConfigFilePath(path, drive->mountpoint, STATE_FILE);
  char *text = readText(path, &res);
  if (!text) {
    // The PS2 was turned off before the new file was renamed
    strcat(path, ".part");
    text = readText(path, &res);
  }
  CardEntry *state = text ? parseEntries(text) : NULL;
  free(text);
  return state;
}

static void saveState(struct DeviceMapEntry *drive, CardEntry *state) {
  char path[PATH_MAX + 1], part[PATH_MAX + 1], line[CARD_PATH_SIZE + 80];
  buildConfigFilePath(path, drive->mountpoint, STATE_FILE);
  buildConfigFilePath(part, drive->mountpoint, STATE_FILE ".part");
  makeFolder(path);
  int fd = fileXioOpen(part, CREATE_FILE, 0666);
  if (fd < 0)
    return;
  int res = 0;
  for (; state && !res; state = state->next) {
    int len = snprintf(line, sizeof(line), "%s %u %s\n", *state->sum ? state->sum : "-", (unsigned)state->value, state->path);
    res = writeAll(fd, (unsigned char *)line, len);
  }
  if (fileXioClose(fd) < 0 || res) {
    fileXioRemove(part);
    return;
  }
  fileXioRemove(path);
  fileXioRename(part, path);
}

// Remembers that both copies of the card have this SHA-256
static void setSynced(CardSync *sync, const char *path, const char *sum) {
  CardEntry *entry = findEntry(sync->state, path);
  if (entry && !strcmp(entry->sum, sum) && !entry->value)
    return;
  if (!entry && !(entry = addEntry(&sync->state, path)))
    return;
  strcpy(entry->sum, sum);
  entry->value = 0;
  saveState(sync->drive, sync->state);
}

// Reads the server's list. Returns 0, 1 on cancel or a negative error, with
// -EAGAIN if the server hasn't hashed its cards in time
static int loadCards(CardSync *sync) {
  char path[CARD_PATH_SIZE], *text;
  int res;
  snprintf(path, sizeof(path), "%s" SERVER_CARDS "list.txt", sync->server->mountpoint);
  uint64_t deadline = nowMs() + (sync->quiet ? GAME_WAIT_MS : START_WAIT_MS), next = 0;
  while (1) {
    if (nowMs() >= next) {
      text = readText(path, &res);
      if (text || res != -EAGAIN)
        break;
      next = nowMs() + 250;
    }
    if (nowMs() >= deadline)
      return -EAGAIN;
    if (copyProgress(sync->target, "Waiting for the server's list of saves", 0, 0, ""))
      return 1;
  }
  if (!text)
    return res;
  sync->blank[0] = '\0';
  sscanf(text, "template %64s", sync->blank);
  freeEntries(sync->cards);
  sync->cards = parseEntries(text);
  free(text);
  return 0;
}

// Puts the file's SHA-256 in sum and copies it to the path in to, unless that is NULL.
// Returns 0 if successful, 1 on cancel and -1 on an I/O error
static int copyFile(CardSync *sync, const char *phase, const char *from, const char *to, char sum[65]) {
  int src = fileXioOpen(from, FIO_O_RDONLY);
  if (src < 0)
    return -1;
  int dst = -1, res = -1;
  int64_t done = 0, total = fileXioLseek64(src, 0, FIO_SEEK_END);
  uint64_t began = nowMs();
  sha256_ctx hash;
  uint8_t digest[32];
  sha256_init(&hash);
  if (total < 0 || fileXioLseek64(src, 0, FIO_SEEK_SET) != 0 || (to && (dst = fileXioOpen(to, CREATE_FILE, 0666)) < 0))
    goto exit;
  while (1) {
    char rate[64];
    formatCopyRate(rate, sizeof(rate), done, total - done, nowMs() - began);
    if (copyProgress(sync->target, phase, done, total, rate)) {
      res = 1;
      break;
    }
    if (done == total) {
      res = 0;
      break;
    }
    int n = total - done > COPY_CHUNK ? COPY_CHUNK : (int)(total - done);
    if (readAll(src, sync->buffer, n) || (to && writeAll(dst, sync->buffer, n)))
      break;
    sha256_update(&hash, sync->buffer, n);
    done += n;
  }
  sha256_final(&hash, digest);
  sha256_hex(digest, sum);
exit:
  fileXioClose(src);
  if (dst >= 0 && fileXioClose(dst) < 0 && !res)
    res = -1;
  return res;
}

static uint32_t readLE(const unsigned char *data, int bytes) {
  uint32_t value = 0;
  while (bytes--)
    value = value << 8 | data[bytes];
  return value;
}

// A formatted PS2 card without saves has only "." and ".." in its root directory.
// A card that isn't in that format may have saves
static int isEmptyPS2Card(int fd) {
  unsigned char head[0x40], dir[0x42];
  int64_t size = fileXioLseek64(fd, 0, FIO_SEEK_END);
  if (fileXioLseek64(fd, 0, FIO_SEEK_SET) != 0 || readAll(fd, head, sizeof(head)) || memcmp(head, "Sony PS2 Memory Card Format ", 28))
    return 0;
  // Page size, pages per cluster, clusters on the card, first cluster for files and the root directory's cluster counted from there
  int64_t cluster = (int64_t)readLE(head + 0x28, 2) * readLE(head + 0x2A, 2), clusters = readLE(head + 0x30, 4);
  int64_t root = (int64_t)readLE(head + 0x34, 4) + readLE(head + 0x3C, 4);
  if (!cluster || size != clusters * cluster || root >= clusters)
    return 0;
  if (fileXioLseek64(fd, root * cluster, FIO_SEEK_SET) != root * cluster || readAll(fd, dir, sizeof(dir)))
    return 0;
  // The "." entry must be a directory that exists (0x8020). Its length is the number of entries
  return (readLE(dir, 2) & 0x8020) == 0x8020 && dir[0x40] == '.' && !dir[0x41] && readLE(dir + 4, 4) == 2;
}

// Looks at the drive's card without reading all of it.
// Returns 0 if it can't be opened, 2 if it is formatted and has no saves, and 1 otherwise
static int inspectCard(const char *path) {
  int fd = fileXioOpen(path, FIO_O_RDONLY);
  if (fd < 0)
    return 0;
  int blank = isEmptyPS2Card(fd);
  fileXioClose(fd);
  return 1 + blank;
}

static int hashCard(CardSync *sync, const char *local, char sum[65]) {
  int res = copyFile(sync, "Checking saves", local, NULL, sum);
  if (!res && !strcmp(sum, sync->blank))
    sum[0] = '\0';
  return res;
}

static int serverCardPath(CardSync *sync, const char *sum, const char *path, char *out) {
  int n = snprintf(out, CARD_PATH_SIZE, "%s" SERVER_CARDS "%s/%s", sync->server->mountpoint, sum, path);
  return n < 0 || n >= CARD_PATH_SIZE ? -1 : 0;
}

// Copies the server's card to part. Only a complete copy is left there
static int download(CardSync *sync, const char *path, const char *sum, const char *part) {
  char from[CARD_PATH_SIZE], got[65];
  if (serverCardPath(sync, sum, path, from))
    return -1;
  int res = copyFile(sync, "Copying saves from the server", from, part, got);
  if (!res && strcmp(got, sum))
    res = -1;
  if (res)
    fileXioRemove(part);
  return res;
}

static int upload(CardSync *sync, const char *path, const char *sum, const char *local) {
  char to[CARD_PATH_SIZE], got[65];
  if (serverCardPath(sync, sum, path, to))
    return -1;
  int res = copyFile(sync, "Copying saves to the server", local, to, got);
  // The server replaces the card when the file is closed, but the driver
  // doesn't tell if that worked
  if (!res)
    res = loadCards(sync);
  if (res)
    return res;
  CardEntry *card = findEntry(sync->cards, path);
  return card && !strcmp(card->sum, sum) ? 0 : -1;
}

static int replaceFile(const char *from, const char *to) {
  fileXioRemove(to);
  return fileXioRename(from, to) < 0 ? -1 : 0;
}

// Returns 0 if there is nothing left to do, 1 on cancel and -1 on an error
static int syncCard(CardSync *sync, const char *path, char *local) {
  char part[CARD_PATH_SIZE], old[CARD_PATH_SIZE], server[65] = "", synced[65] = "", sum[65] = "";
  if (snprintf(part, sizeof(part), "%s.part", local) >= (int)sizeof(part) || snprintf(old, sizeof(old), "%s.old", local) >= (int)sizeof(old))
    return -1;
  CardEntry *card = findEntry(sync->cards, path), *state = findEntry(sync->state, path);
  if (card)
    strcpy(server, card->sum);
  if (state)
    strcpy(synced, state->sum);

  int res, kind = inspectCard(local), found = kind != 0, blank = kind == 2;
  if (!card && !found)
    return 0;
  // Reading a card takes a while, so skip it if no game had a chance to change it
  int assumed = found && !blank && state && !state->value;
  if (assumed)
    strcpy(sum, synced);
  else if (found && !blank && (res = hashCard(sync, local, sum)))
    return res;
  CardAction action = chooseCardAction(server, sum, synced);
  // Another launcher doesn't tell NHDDL that a game could have changed the card, so check it before replacing it
  // or sending it. The server refuses an upload that doesn't match its hash
  if (action != CARD_KEEP && assumed) {
    if ((res = hashCard(sync, local, sum)))
      return res;
    action = chooseCardAction(server, sum, synced);
  }

  int conflict = action == CARD_ASK;
  if (conflict) {
    if (sync->quiet)
      return 0;
    char date[PLAY_DATE_LEN], message[160];
    formatPlayDate(date, card->value);
    snprintf(message, sizeof(message),
             "The server and this PS2 have different saves.\nThe server's are from %s.\nThe ones you don't pick are kept as a backup.", date);
    action = cardPrompt(sync->target, message);
    if (action == CARD_KEEP)
      return 0;
  }

  DPRINTF("Memory card %s: action %d\n", path, action);
  makeFolder(local);
  if (action == CARD_DOWNLOAD) {
    if ((res = download(sync, path, server, part)))
      return res;
    // The rename fails if the drive's card is there after all and couldn't be opened
    if ((conflict && replaceFile(local, old)) || (found ? replaceFile(part, local) : fileXioRename(part, local) < 0)) {
      fileXioRemove(part);
      return -1;
    }
    strcpy(sum, server);
  } else if (action == CARD_UPLOAD) {
    if (conflict && ((res = download(sync, path, server, part)) || (res = replaceFile(part, old))))
      return res;
    if ((res = upload(sync, path, sum, local)))
      return res;
  }
  setSynced(sync, path, sum);
  return 0;
}

// Matches the card names the server makes, <title ID>_0.bin
static int isCardName(const char *name) {
  static const char pattern[] = "AAAA_000.00_0.bin";
  if (strlen(name) != sizeof(pattern) - 1)
    return 0;
  for (int i = 0; pattern[i]; i++) {
    int digit = name[i] >= '0' && name[i] <= '9', upper = name[i] >= 'A' && name[i] <= 'Z';
    if (i < 11 && pattern[i] == 'A' ? !upper : i < 11 && pattern[i] == '0' ? !digit : name[i] != pattern[i])
      return 0;
  }
  return 1;
}

// Puts the path a PS2 card has on the drive in local.
// Returns non-zero if the server keeps no per-game cards in VMC
static int ps2CardPath(CardSync *sync, const char *id, char *local) {
  char path[CARD_PATH_SIZE];
  if (vmcDevicePath(sync->server, id, path, sizeof(path)))
    return -1;
  const char *folder = path + strlen(sync->server->mountpoint);
  while (*folder == '/')
    folder++;
  if (strncasecmp(folder, "VMC/", 4) || strchr(folder + 4, '/'))
    return -1;
  return vmcDevicePath(sync->drive, id, local, CARD_PATH_SIZE);
}

static Target *findByID(TargetList *titles, const char *id) {
  for (Target *t = titles ? titles->first : NULL; t; t = t->next)
    if (!strcasecmp(t->id, id))
      return t;
  return NULL;
}

// Reports a problem and returns non-zero if the sync must stop
static int finishCard(CardSync *sync, int res) {
  if (res < 0 && !sync->quiet)
    copyPrompt(sync->target, "Couldn't sync these saves.\nNHDDL will try again the next time it starts.", 0);
  return res > 0;
}

static void syncGameCards(CardSync *sync, TargetList *titles, Target *only) {
  char local[CARD_PATH_SIZE], name[32];
  CardEntry *names = NULL;
  int stop = 0;
  if (ps2CardPath(sync, only ? only->id : "SLUS_000.00", local))
    return;

  if (only) {
    snprintf(name, sizeof(name), "%s_0.bin", only->id);
    if (isCardName(name))
      addEntry(&names, name);
  } else {
    for (CardEntry *card = sync->cards; card; card = card->next)
      if (!strncmp(card->path, "VMC/", 4) && isCardName(card->path + 4))
        addEntry(&names, card->path + 4);
    // The card's folder. The configured path may use either separator, as in vmcGamePath
    char *slash = strrchr(local, '/'), *bslash = strrchr(local, '\\');
    if (bslash && (!slash || bslash > slash))
      slash = bslash;
    DIR *folder = NULL;
    if (slash) {
      char separator = *slash;
      *slash = '\0';
      folder = opendir(local);
      *slash = separator;
    }
    struct dirent *file;
    while (folder && (file = readdir(folder)))
      if (isCardName(file->d_name) && !findEntry(names, file->d_name))
        addEntry(&names, file->d_name);
    if (folder)
      closedir(folder);
  }

  for (CardEntry *card = names; card && !stop; card = card->next) {
    char id[12], path[32], cardPath[CARD_PATH_SIZE];
    snprintf(id, sizeof(id), "%.11s", card->path);
    snprintf(path, sizeof(path), "VMC/%.17s", card->path);
    if (vmcGamePath(local, id, cardPath, sizeof(cardPath)))
      continue;
    Target unknown = {.name = "Memory card", .id = id};
    sync->target = only ? only : findByID(titles, id);
    if (!sync->target)
      sync->target = &unknown;
    stop = finishCard(sync, syncCard(sync, path, cardPath));
  }
  freeEntries(names);
}

void syncCards(TargetList *titles, Target *only) {
  Target all = {.name = "Memory cards", .id = ""};
  CardSync sync = {.server = findServer(), .drive = findDrive(), .target = only ? only : &all, .quiet = only != NULL};
  if (only && only->device != sync.server && only->device != sync.drive)
    return;
  if (!sync.server || !sync.drive || !(sync.buffer = memalign(64, COPY_CHUNK)))
    return;
  int res = loadCards(&sync);
  if (res == -EAGAIN && !sync.quiet)
    copyPrompt(sync.target, "The server is still reading its memory cards.\nSaves will be synced the next time NHDDL starts.", 0);
  if (!res) {
    sync.state = loadState(sync.drive);
    syncGameCards(&sync, titles, only);
  }
  freeEntries(sync.cards);
  freeEntries(sync.state);
  free(sync.buffer);
}

void markCardsPlayed(Target *target) {
  struct DeviceMapEntry *drive = findDrive();
  if (!drive || target->device != drive)
    return;
  CardEntry *state = loadState(drive);
  char path[CARD_PATH_SIZE];
  snprintf(path, sizeof(path), "VMC/%s_0.bin", target->id);
  CardEntry *entry = findEntry(state, path);
  if (entry && !entry->value) {
    entry->value = 1;
    saveState(drive, state);
  }
  freeEntries(state);
}
