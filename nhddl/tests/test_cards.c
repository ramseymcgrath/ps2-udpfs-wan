#include "cardsync.h"
#include "options.h"
#include "sha256.h"
#include "ui/copy.h"
#include <assert.h>
#include <errno.h>
#include <fileXio_rpc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PS2 "VMC/SLUS_212.69_0.bin"
#define SECOND "VMC/SCUS_971.99_0.bin"
#define SERVER(path) "udpfs0:/" path
#define LOCAL(path) "mass0:/" path
#define STATE LOCAL("nhddl/cardsync.txt")
#define CARDS "udpfs0:/.udpfs-cards/"

struct DeviceMapEntry deviceModeMap[MAX_DEVICES] = {
    {.mountpoint = "udpfs0:", .mode = MODE_UDPFS, .scan = findISO},
    {.mountpoint = "mass0:", .mode = MODE_ATA, .scan = findISO},
};

int findISO(TargetList *list, struct DeviceMapEntry *device) {
  (void)list;
  (void)device;
  abort();
}

static const char *serverMC0 = "udpfs0:/VMC/shared.bin";

Argument *getArgument(ArgumentList *args, const char *key) {
  return args->first && !strcmp(args->first->arg, key) ? args->first : NULL;
}

Argument *insertArgument(ArgumentList *args, const char *key, char *value) {
  (void)args;
  (void)key;
  (void)value;
  abort();
}

static const char *driveMC0;

int getGlobalLaunchArguments(ArgumentList *args, struct DeviceMapEntry *device) {
  const char *mc0 = device->mode == MODE_UDPFS ? serverMC0 : driveMC0;
  if (!mc0)
    return -ENOENT;
  args->first = calloc(1, sizeof(Argument));
  args->first->arg = strdup("mc0");
  args->first->value = strdup(mc0);
  return 0;
}

void freeArgumentList(ArgumentList *args) {
  if (args->first) {
    free(args->first->value);
    free(args->first->arg);
    free(args->first);
  }
  free(args);
}

void buildConfigFilePath(char *out, const char *mountpoint, const char *name) { sprintf(out, "%s/nhddl/%s", mountpoint, name); }

static void put(const char *path, const void *data, size_t len) {
  FILE *file = fopen(path, "wb");
  assert(file && fwrite(data, 1, len, file) == len && !fclose(file));
}

static void putText(const char *path, const char *text) { put(path, text, strlen(text)); }

// Returns the contents, or "(none)" without the file
static const char *get(const char *path) {
  static char buffers[4][512];
  static int next;
  char *text = buffers[next++ % 4];
  FILE *file = fopen(path, "rb");
  if (!file)
    return "(none)";
  text[fread(text, 1, 511, file)] = '\0';
  fclose(file);
  return text;
}

static int is(const char *path, const char *text) { return !strcmp(get(path), text); }

static int hashFile(const char *path, char hex[65]) {
  FILE *file = fopen(path, "rb");
  if (!file)
    return -1;
  static uint8_t data[256 * 1024];
  uint8_t digest[32];
  size_t len = fread(data, 1, sizeof(data), file);
  fclose(file);
  sha256(data, len, digest);
  sha256_hex(digest, hex);
  return 0;
}

// Makes a formatted PS2 card of 16 KiB with that many entries in its root
// directory, "." and ".." included
#define CARD_SIZE (16 * 1024)
static void ps2Card(uint8_t *card, uint32_t entries) {
  uint16_t page = 512, pages = 2, flags = 0x8427;
  uint32_t clusters = CARD_SIZE / 1024, files = 3;
  memset(card, 0, CARD_SIZE);
  strcpy((char *)card, "Sony PS2 Memory Card Format 1.2.0.0");
  memcpy(card + 0x28, &page, 2);
  memcpy(card + 0x2A, &pages, 2);
  memcpy(card + 0x30, &clusters, 4);
  memcpy(card + 0x34, &files, 4); // The root directory is in the first cluster of the files
  uint8_t *root = card + files * 1024;
  memcpy(root, &flags, 2);
  memcpy(root + 4, &entries, 4);
  root[0x40] = '.';
  memcpy(root + 512, &flags, 2);
  strcpy((char *)root + 512 + 0x40, "..");
}

// What udpfsd leaves out of its list: a whole PS2 card with an empty root directory
static int isEmptyCard(const char *path) {
  static uint8_t data[CARD_SIZE + 1], empty[CARD_SIZE];
  FILE *file = fopen(path, "rb");
  if (!file)
    return 0;
  size_t len = fread(data, 1, sizeof(data), file);
  fclose(file);
  ps2Card(empty, 2);
  return len == CARD_SIZE && !memcmp(data, empty, CARD_SIZE);
}

// The server's side of /.udpfs-cards, with the ways it can go wrong
static int noFeature, offline, notReady, refuseUpload, dropUpload, damageDownload, downloads, uploads, lists, localReads;
static int cardFd = -1, cardBytes; // How much of the drive's card was read
static int localError; // The drive's card can't be opened
static int uploadFd = -1;
static char uploadPath[256], uploadHash[65];

static void listCard(FILE *list, const char *path) {
  char full[256], hex[65];
  snprintf(full, sizeof(full), "udpfs0:/%s", path);
  if (!hashFile(full, hex) && !is(full, "blank") && !isEmptyCard(full))
    fprintf(list, "%s 1766534400 %s\n", hex, path); // 2025-12-24
}

int fileXioOpen(const char *path, int flags, ...) {
  if (strncmp(path, CARDS, strlen(CARDS))) {
    assert(strncmp(path, "udpfs0:", 7)); // Would make a card, or be refused while a session has it open
    if (localError && !strcmp(path, LOCAL(PS2)))
      return -EIO;
    localReads += flags == O_RDONLY && strstr(path, "_0.bin");
    int fd = open(path, flags, 0666);
    if (flags == O_RDONLY && !strcmp(path, LOCAL(PS2)))
      cardFd = fd;
    return fd < 0 ? -errno : fd;
  }
  path += strlen(CARDS);
  if (offline)
    return -EIO;
  if (noFeature)
    return -ENOENT;
  if (!strcmp(path, "list.txt")) {
    assert(flags == O_RDONLY);
    if (notReady) {
      notReady--;
      return -EAGAIN;
    }
    lists++;
    char hex[65];
    FILE *list = fopen("list", "w");
    assert(!hashFile(SERVER("VMC/shared.bin"), hex));
    fprintf(list, "template %s\n", hex);
    listCard(list, PS2);
    listCard(list, SECOND);
    fclose(list);
    return open("list", O_RDONLY);
  }
  char full[256], hex[65];
  assert(strlen(path) > 65 && path[64] == '/');
  snprintf(full, sizeof(full), "udpfs0:/%s", path + 65);
  if (flags == O_RDONLY) {
    if (hashFile(full, hex) || strncmp(hex, path, 64))
      return -ENOENT;
    downloads++;
    if (damageDownload) {
      putText("damaged", "dam");
      return open("damaged", O_RDONLY);
    }
    return open(full, O_RDONLY);
  }
  assert(flags == (O_WRONLY | O_CREAT | O_TRUNC) && uploadFd < 0);
  if (refuseUpload)
    return -EACCES;
  uploads++;
  memcpy(uploadHash, path, 64);
  strcpy(uploadPath, full);
  return uploadFd = open("upload", flags, 0666);
}

int fileXioClose(int fd) {
  int res = close(fd);
  char hex[65];
  if (fd == cardFd)
    cardFd = -1;
  if (fd == uploadFd) {
    uploadFd = -1;
    // The real client doesn't pass on a failed close either
    if (!dropUpload && !hashFile("upload", hex) && !strcmp(hex, uploadHash))
      assert(!rename("upload", uploadPath));
  }
  return res;
}

int fileXioRead(int fd, void *buf, int size) {
  int n = read(fd, buf, size > 100 ? 100 : size);
  if (fd == cardFd && n > 0)
    cardBytes += n;
  return n;
}
// Unlike rename on the host, the PS2's file systems don't replace files
int renameNew(const char *from, const char *to) { return access(to, F_OK) ? rename(from, to) : -EEXIST; }
off_t fileXioLseek64(int fd, off_t offset, int whence) { return lseek(fd, offset, whence); }

static int cancel, prompts, messages;
static CardAction answer;
static char question[256], lastName[64], message[256];

int copyProgress(Target *target, const char *phase, uint64_t done, uint64_t total, const char *rate) {
  (void)rate;
  assert(target->name && target->id && *phase && done <= total);
  return cancel;
}

int copyPrompt(Target *target, const char *text, int confirm) {
  assert(target->name && target->id && !confirm);
  strcpy(message, text);
  messages++;
  return 1;
}

CardAction cardPrompt(Target *target, const char *text) {
  strcpy(question, text);
  strcpy(lastName, target->name);
  prompts++;
  return answer;
}

static TargetList *titles;

static Target *add(int type, int device, const char *path, const char *name, const char *id) {
  Target entry = {.type = type, .device = &deviceModeMap[device], .fullPath = (char *)path, .name = (char *)name, .id = (char *)id};
  Target *t = copyTarget(&entry);
  insertIntoTargetList(titles, t);
  return t;
}

// Syncs all cards and checks how many were copied each way
static void check(int down, int up) {
  downloads = uploads = lists = localReads = prompts = messages = cardBytes = 0;
  syncCards(titles, NULL);
  if (downloads != down || uploads != up)
    fprintf(stderr, "%d downloads and %d uploads, want %d and %d\n", downloads, uploads, down, up);
  assert(downloads == down && uploads == up);
  assert(access(LOCAL(PS2) ".part", F_OK) && access(STATE ".part", F_OK));
}

static void decisions(void) {
  assert(chooseCardAction("a", "a", "") == CARD_KEEP);
  assert(chooseCardAction("a", "a", "b") == CARD_KEEP);
  assert(chooseCardAction("", "", "b") == CARD_KEEP);
  assert(chooseCardAction("a", "b", "b") == CARD_DOWNLOAD);
  assert(chooseCardAction("b", "a", "b") == CARD_UPLOAD);
  assert(chooseCardAction("a", "b", "c") == CARD_ASK);
  assert(chooseCardAction("a", "b", "") == CARD_ASK);
  // A card without saves never replaces one that has them
  assert(chooseCardAction("a", "", "") == CARD_DOWNLOAD);
  assert(chooseCardAction("a", "", "a") == CARD_DOWNLOAD);
  assert(chooseCardAction("", "a", "") == CARD_UPLOAD);
  assert(chooseCardAction("", "a", "a") == CARD_UPLOAD);
}

static void bothWays(Target *local) {
  // The server's saves come to the drive, also for a game that is only on the server
  putText(SERVER(PS2), "one");
  putText(SERVER(SECOND), "second");
  check(2, 0);
  assert(is(LOCAL(PS2), "one") && is(LOCAL(SECOND), "second") && !messages && !prompts);
  // Nothing to do, and no reason to read the cards again
  check(0, 0);
  assert(lists == 1 && localReads <= 2);

  putText(SERVER(PS2), "two");
  check(1, 0);
  assert(is(LOCAL(PS2), "two") && access(LOCAL(PS2) ".old", F_OK));

  // Saves made offline go to the server
  markCardsPlayed(local);
  putText(LOCAL(PS2), "three");
  check(0, 1);
  assert(is(SERVER(PS2), "three") && !prompts);
  check(0, 0);
  // Played without saving
  markCardsPlayed(local);
  check(0, 0);
  assert(is(SERVER(PS2), "three") && is(LOCAL(PS2), "three"));

  // A card made on the drive
  assert(!unlink(SERVER(SECOND)) && !unlink(STATE));
  check(0, 1);
  assert(is(SERVER(SECOND), "second"));
  // The drive's card is gone
  assert(!unlink(LOCAL(SECOND)));
  check(1, 0);
  assert(is(LOCAL(SECOND), "second"));
}

static void conflicts(Target *local) {
  markCardsPlayed(local);
  putText(LOCAL(PS2), "mine");
  putText(SERVER(PS2), "theirs");
  answer = CARD_KEEP;
  check(0, 0);
  assert(prompts == 1 && !strcmp(lastName, "Bully") && strstr(question, "2025-12-24"));
  assert(is(LOCAL(PS2), "mine") && is(SERVER(PS2), "theirs"));
  // No questions when starting a game, and nothing is overwritten
  prompts = 0;
  syncCards(titles, local);
  assert(!prompts && !downloads && !uploads);

  answer = CARD_DOWNLOAD;
  check(1, 0);
  assert(prompts == 1 && is(LOCAL(PS2), "theirs") && is(LOCAL(PS2) ".old", "mine") && is(SERVER(PS2), "theirs"));
  check(0, 0);
  assert(!prompts);

  markCardsPlayed(local);
  putText(LOCAL(PS2), "mine again");
  putText(SERVER(PS2), "theirs again");
  answer = CARD_UPLOAD;
  check(1, 1); // The server's card is kept on the drive first
  assert(is(SERVER(PS2), "mine again") && is(LOCAL(PS2), "mine again") && is(LOCAL(PS2) ".old", "theirs again"));
  check(0, 0);
  assert(!prompts);

  // The backup is a condition for replacing the server's card
  markCardsPlayed(local);
  putText(LOCAL(PS2), "mine");
  putText(SERVER(PS2), "theirs");
  damageDownload = 1;
  check(1, 0);
  damageDownload = 0;
  assert(messages == 1 && is(SERVER(PS2), "theirs") && is(LOCAL(PS2), "mine"));

  // Something other than NHDDL started a game that saved to the drive
  answer = CARD_DOWNLOAD;
  check(1, 0);
  putText(LOCAL(PS2), "unnoticed");
  putText(SERVER(PS2), "new");
  answer = CARD_KEEP;
  check(0, 0);
  assert(prompts == 1 && is(LOCAL(PS2), "unnoticed"));
  answer = CARD_DOWNLOAD;
  check(1, 0);
}

static void blanks(void) {
  assert(!unlink(STATE));
  putText(LOCAL(PS2), "blank");
  putText(SERVER(PS2), "saves");
  check(1, 0);
  assert(!prompts && is(LOCAL(PS2), "saves"));
  assert(!unlink(STATE));
  putText(SERVER(PS2), "blank");
  check(0, 1);
  assert(!prompts && is(SERVER(PS2), "saves"));
  // Also when the copies were the same before
  putText(SERVER(PS2), "blank");
  check(0, 1);
  assert(is(SERVER(PS2), "saves") && is(LOCAL(PS2), "saves"));
  assert(!unlink(STATE));
  putText(SERVER(PS2), "blank");
  putText(LOCAL(PS2), "blank");
  check(0, 0);
  check(0, 0);
  assert(is(SERVER(PS2), "blank") && localReads <= 2);
}

// The server's template can have saves, so a card without any isn't a copy of it
static void emptyCards(Target *local) {
  static uint8_t empty[CARD_SIZE], saved[CARD_SIZE];
  char hex[65], state[128];
  ps2Card(empty, 2);
  ps2Card(saved, 3);
  put(LOCAL(PS2), empty, CARD_SIZE);
  assert(!hashFile(LOCAL(PS2), hex));
  snprintf(state, sizeof(state), "%s 0 " PS2 "\n", hex);

  // It never replaces the server's card, and finding that out doesn't take reading all of it
  assert(!unlink(STATE));
  putText(SERVER(PS2), "blank");
  check(0, 0);
  assert(is(SERVER(PS2), "blank") && !messages && cardBytes < 2048);
  // An earlier NHDDL put it on the server
  put(SERVER(PS2), empty, CARD_SIZE);
  putText(STATE, state);
  check(0, 0);
  assert(!messages && cardBytes < 2048);
  // The server's card is its template again
  putText(SERVER(PS2), "blank");
  putText(STATE, state);
  check(0, 0);
  assert(is(SERVER(PS2), "blank") && !isEmptyCard(SERVER(PS2)) && isEmptyCard(LOCAL(PS2)) && !messages);
  // A game that ran from the drive didn't save
  markCardsPlayed(local);
  check(0, 0);
  assert(isEmptyCard(LOCAL(PS2)));
  // Saves on the server still come to the drive
  putText(SERVER(PS2), "saves");
  check(1, 0);
  assert(is(LOCAL(PS2), "saves") && !prompts);

  // A card with a save goes to the server
  assert(!unlink(STATE));
  putText(SERVER(PS2), "blank");
  put(LOCAL(PS2), saved, CARD_SIZE);
  check(0, 1);
  // So does a card that isn't what an empty one looks like: it may have saves
  for (int i = 0; i < 5; i++) {
    uint32_t past = CARD_SIZE / 1024 - 3;
    memcpy(saved, empty, CARD_SIZE);
    if (i == 1)
      saved[0] = 's'; // Not formatted
    else if (i == 2)
      memcpy(saved + 0x3C, &past, 4); // The root directory would be past the end
    else if (i == 3)
      saved[3 * 1024 + 1] = 0; // It doesn't exist
    else if (i == 4)
      saved[3 * 1024 + 0x41] = '.'; // It starts with another entry
    put(LOCAL(PS2), saved, CARD_SIZE);
    assert((i || !truncate(LOCAL(PS2), CARD_SIZE - 1024)) && !unlink(STATE)); // Or part of the card is missing
    putText(SERVER(PS2), "blank");
    check(0, 1);
    assert(!hashFile(SERVER(PS2), hex) && !hashFile(LOCAL(PS2), state) && !strcmp(hex, state));
  }
}

static void failures(Target *local) {
  putText(SERVER(PS2), "a");
  check(1, 0);
  putText(SERVER(PS2), "b");
  damageDownload = 1;
  check(1, 0);
  assert(messages == 1 && is(LOCAL(PS2), "a"));
  damageDownload = 0;
  cancel = 1;
  check(0, 0);
  assert(!messages && is(LOCAL(PS2), "a"));
  cancel = 0;
  check(1, 0);
  assert(is(LOCAL(PS2), "b"));

  markCardsPlayed(local);
  putText(LOCAL(PS2), "c");
  refuseUpload = 1;
  check(0, 0);
  assert(messages == 1 && is(SERVER(PS2), "b") && is(LOCAL(PS2), "c"));
  // A problem doesn't hold up a game
  messages = 0;
  syncCards(titles, local);
  assert(!messages);
  refuseUpload = 0;
  dropUpload = 1;
  check(0, 1);
  assert(messages == 1 && is(SERVER(PS2), "b"));
  dropUpload = 0;
  check(0, 1);
  assert(is(SERVER(PS2), "c"));

  // A card that is there but can't be read isn't a missing one
  putText(SERVER(PS2), "d");
  localError = 1;
  check(1, 0);
  localError = 0;
  assert(messages == 1 && is(LOCAL(PS2), "c"));

  offline = 1;
  check(0, 0);
  offline = 0;
  noFeature = 1;
  check(0, 0);
  noFeature = 0;
  assert(!messages);
  notReady = 1000000;
  check(0, 0);
  assert(messages == 1 && notReady > 0);
  notReady = 3;
  check(1, 0);
  assert(!notReady && !messages && is(LOCAL(PS2), "d"));

  // Without per-game cards on the server
  putText(SERVER(PS2), "e");
  serverMC0 = NULL;
  check(0, 0);
  serverMC0 = "udpfs0:/other/shared.bin";
  check(0, 0);
  serverMC0 = "udpfs0:/VMC/shared.bin";
  check(1, 0);

  // A damaged state file only means more questions
  putText(STATE, "x\n\nabc 0 VMC/SLUS_212.69_0.bin\n12345");
  check(0, 0);
  assert(!prompts && is(LOCAL(PS2), "e"));
}

static void oneTitle(Target *local, Target *server) {
  putText(SERVER(PS2), "f");
  putText(SERVER(SECOND), "f");
  downloads = 0;
  syncCards(NULL, server);
  assert(downloads == 1 && is(LOCAL(PS2), "f") && is(LOCAL(SECOND), "second"));
  markCardsPlayed(server); // Runs from the server, so it doesn't change the drive's card
  localReads = 0;
  syncCards(NULL, local);
  assert(localReads <= 1);
  check(1, 0);
}

int main(void) {
  const char *dirs[] = {"udpfs0:", "udpfs0:/VMC", "mass0:", "mass0:/nhddl"};
  for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++)
    assert(!mkdir(dirs[i], 0700));
  putText(SERVER("VMC/shared.bin"), "blank");
  titles = calloc(1, sizeof(*titles));
  Target first = {.device = deviceModeMap, .fullPath = "udpfs0:/DVD/Bully.iso", .name = "Bully", .id = "SLUS_212.69"};
  titles->first = titles->last = copyTarget(&first);
  titles->total = 1;
  Target *server = titles->first;
  Target *local = add(TARGET_PS2, 1, "mass0:/DVD/Bully.iso", "Bully", "SLUS_212.69");

  decisions();
  check(0, 0); // No cards at all, and no VMC folder on the drive
  bothWays(local);
  conflicts(local);
  blanks();
  emptyCards(local);
  failures(local);
  oneTitle(local, server);

  // A card changed without NHDDL knowing, and the server's is gone: it is
  // hashed before the upload
  check(0, 0);
  assert(!unlink(SERVER(PS2)));
  putText(LOCAL(PS2), "changed elsewhere");
  check(0, 1);
  assert(is(SERVER(PS2), "changed elsewhere") && !messages);
  check(0, 0);

  // The drive's card path may be written with backslashes
  driveMC0 = "mass0:\\VMC\\shared.bin";
  syncCards(titles, NULL);
  driveMC0 = NULL;

  // Without a drive there is nothing to sync
  deviceModeMap[1].mode = MODE_NONE;
  check(0, 0);
  assert(!lists);
  freeTargetList(titles);
  puts("NHDDL memory card sync tests passed");
  return 0;
}
