#include "localcopy.h"
#include "sha256.h"
#include "ui/copy.h"
#include "vmc.h"
#include <assert.h>
#include <errno.h>
#include <fileXio_rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MB (1024 * 1024)
#define SERVER "udpfs0:/DVD/Game.chd.iso"
#define LOCAL "mass0:/DVD/Game.iso"
#define CARD "mass0:/VMC/SLUS_123.45_0.bin"

struct DeviceMapEntry deviceModeMap[MAX_DEVICES] = {
    {.mountpoint = "udpfs0:", .mode = MODE_UDPFS, .scan = findISO},
    {.mountpoint = "mmce0:", .mode = MODE_MMCE, .scan = findISO},
    {.mountpoint = "mass0:", .mode = MODE_USB, .scan = findISO},
    {.mountpoint = "mass1:", .mode = MODE_ATA, .scan = findISO},
};

int findISO(TargetList *list, struct DeviceMapEntry *device) {
  (void)list;
  (void)device;
  abort();
}

static Target *add(TargetList *list, int device, const char *path, const char *id) {
  Target entry = {.device = &deviceModeMap[device], .fullPath = (char *)path, .name = "Game", .id = (char *)id};
  Target *t = copyTarget(&entry);
  t->prev = list->last;
  if (list->last)
    list->last->next = t;
  else
    list->first = t;
  list->last = t;
  list->total++;
  return t;
}

static void paths(void) {
  char path[128];
  assert(!localCopyName(SERVER, "mass0:", path, sizeof(path)) && !strcmp(path, LOCAL));
  assert(!localCopyName("udpfs0:/cD/sub/Game.ZsO.ISO", "mass1:", path, sizeof(path)) && !strcmp(path, "mass1:/CD/Game.iso"));
  assert(!localCopyName("udpfs0:/CD2/X.CSO.iso", "mass2:", path, sizeof(path)) && !strcmp(path, "mass2:/DVD/X.iso"));
  assert(!localCopyName("udpfs0:/X.chd.2.iso", "mass0:", path, sizeof(path)) && !strcmp(path, "mass0:/DVD/X.chd.2.iso"));
  assert(localCopyName(SERVER, "mass0:", path, 6));
  assert(!checksumPath(SERVER, path, sizeof(path)) && !strcmp(path, "udpfs0:/.udpfs-sha256/DVD/Game.chd.iso"));
  assert(!vmcLocalPath("mass0:", NULL, "ID", path, sizeof(path)) && !strcmp(path, "mass0:/VMC/ID_0.bin"));
  assert(!vmcLocalPath("mass0:", "mass0:/cards/shared.bin", "ID", path, sizeof(path)) && !strcmp(path, "mass0:/cards/ID_0.bin"));
  assert(vmcLocalPath("mass0:", NULL, "ID", path, 5));
  assert(vmcLocalPath("mass0:", NULL, "", path, sizeof(path)));
}

static void merge(void) {
  TargetList *list = calloc(1, sizeof(*list));
  assert(firstLocalDrive() == &deviceModeMap[2]);
  struct DeviceMapEntry hdl = {.mode = MODE_HDL, .scan = findISO};
  assert(!isLocalDrive(&hdl));
  hdl.mode = MODE_ATA;
  hdl.scan = NULL;
  assert(!isLocalDrive(&hdl));
  Target *server = add(list, 0, SERVER, "A");
  Target *mmce = add(list, 1, "mmce0:/Game.iso", "A");
  Target *diffId = add(list, 2, LOCAL, "B");
  Target *diffName = add(list, 0, "udpfs0:/Games.iso", "A");
  Target *local = add(list, 3, "mass1:/game.ISO", "A");
  Target *second = add(list, 2, "mass0:/CD/Two.iso", "C");
  add(list, 0, "udpfs0:/Two.zso.iso", "C");
  assert(!sameGame(server, diffId) && !sameGame(local, diffName) && sameGame(local, server));
  mergeTargetLists(list);
  assert(list->total == 5 && list->first == mmce && list->last == second);
  assert(!mmce->remoteDevice && !diffId->remotePath && !diffName->remoteDevice);
  assert(local->device == &deviceModeMap[3] && !strcmp(local->fullPath, "mass1:/game.ISO"));
  assert(local->remoteDevice == deviceModeMap && !strcmp(local->remotePath, SERVER));
  assert(second->remoteDevice == deviceModeMap && !strcmp(second->remotePath, "udpfs0:/Two.zso.iso"));
  int idx = 0;
  Target *prev = NULL;
  for (Target *t = list->first; t; t = t->next) {
    assert(t->idx == idx++ && t->prev == prev);
    prev = t;
  }
  assert(idx == 5 && prev == second);
  Target *clone = copyTarget(local);
  assert(clone->remotePath != local->remotePath && clone->remoteDevice == local->remoteDevice);
  freeTargetList(list);
  assert(!strcmp(clone->remotePath, SERVER));
  freeTarget(&(TargetList){0}, clone);
}

static void progress(void) {
  int64_t size = 6LL * 1024 * MB;
  assert(resumeOffset(size, "5368709123\n", size, MB) == 5368709120ULL);
  assert(resumeOffset(size, "6442450944", size, MB) == (uint64_t)size);
  assert(!resumeOffset(size - 1, "5368709123", size, MB));
  assert(!resumeOffset(size, NULL, size, MB));
  assert(!resumeOffset(size, "6442450945", size, MB));
  assert(!resumeOffset(size, "18446744073710600192", size, MB));
  assert(!resumeOffset(size, "-1", size, MB));
  assert(!resumeOffset(size, "1048576x", size, MB));
  assert(!resumeOffset(size, "1048575", size, MB));
  char text[80];
  uint8_t digest[32];
  sha256("abc", 3, digest);
  strcpy(text, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n");
  assert(checksumMatches(digest, text));
  text[63] = 'e';
  assert(!checksumMatches(digest, text) && !checksumMatches(digest, "abc"));
  formatCopyRate(text, sizeof(text), 12 * MB, 2940ULL * MB, 1000);
  assert(!strcmp(text, "12.0 MB/s, 4:05 left"));
  formatCopyRate(text, sizeof(text), MB, MB + 1, 2000);
  assert(!strcmp(text, "512.0 KB/s, 0:03 left"));
  formatCopyRate(text, sizeof(text), MB, 0, 0);
  assert(!text[0]);
}

// Only the server has a configured shared card in the simulated devices.
Argument *getArgument(ArgumentList *args, const char *key) {
  return args->first && !strcmp(args->first->arg, key) ? args->first : NULL;
}

Argument *insertArgument(ArgumentList *args, const char *key, char *value) {
  assert(!args->first);
  args->first = calloc(1, sizeof(Argument));
  args->first->arg = strdup(key);
  args->first->value = strdup(value);
  return args->first;
}

int getGlobalLaunchArguments(ArgumentList *args, struct DeviceMapEntry *device) {
  if (device->mode != MODE_UDPFS)
    return -ENOENT;
  insertArgument(args, "mc0", "udpfs0:/shared.bin");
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

static int cancel, confirm, mismatch, checking, waiting;
static int cardReadError;
static int shortAllocation, readError, cancelWait, noRoom, failed;

off_t fileXioLseek64(int fd, off_t offset, int whence) {
  if (shortAllocation && whence == SEEK_SET && offset > MB)
    offset = MB;
  return lseek(fd, offset, whence);
}

int fileXioRead(int fd, void *buf, int size) {
  if (readError && lseek(fd, 0, SEEK_CUR) == MB)
    return -EIO;
  // Force the caller to assemble short reads.
  return read(fd, buf, size > 65536 ? 65536 : size);
}

static int64_t firstOffset;

int copyProgress(Target *target, const char *phase, uint64_t done, uint64_t total, const char *rate) {
  (void)target;
  (void)rate;
  assert(access(LOCAL, F_OK) != 0);
  if (cardReadError && !strcmp(phase, "Copying memory card") && done == MB) {
    cardReadError = 0;
    readError = 1;
  }
  if (!strcmp(phase, "Checking"))
    checking++;
  if (!strcmp(phase, "Waiting for the server's checksum")) {
    waiting++;
    return cancelWait && waiting > 5;
  }
  if (total && !strcmp(phase, "Copying")) {
    if (firstOffset < 0)
      firstOffset = done;
    return cancel && done >= MB;
  }
  return 0;
}

int copyPrompt(Target *target, const char *message, int ask) {
  (void)target;
  if (!ask && !strcmp(message, "Not enough room on mass0: for this game."))
    noRoom++;
  else if (!ask && !strcmp(message, "Couldn't finish the copy. Try again."))
    failed++;
  else if (!ask) {
    assert(!strcmp(message, "The copy didn't match the server. Try again."));
    mismatch++;
  }
  return confirm;
}

static void put(const char *path, const void *data, size_t len) {
  FILE *file = fopen(path, "wb");
  assert(file && fwrite(data, 1, len, file) == len && !fclose(file));
}

static void workflow(void) {
  assert(!mkdir("mass0:", 0700) && !mkdir("udpfs0:", 0700) && !mkdir("udpfs0:/DVD", 0700));
  assert(!mkdir("udpfs0:/.udpfs-sha256", 0700) && !mkdir("udpfs0:/.udpfs-sha256/DVD", 0700));
  size_t size = MB + 37;
  char *data = malloc(size);
  memset(data, 'a', size);
  put(SERVER, data, size);
  uint8_t digest[32];
  char line[66], path[128];
  sha256(data, size, digest);
  free(data);
  sha256_hex(digest, line);
  strcpy(line + 64, "\n");
  assert(!checksumPath(SERVER, path, sizeof(path)));
  put("udpfs0:/SLUS_123.45_0.bin", "save", 4);

  TargetList *list = calloc(1, sizeof(*list));
  Target *game = add(list, 0, SERVER, "SLUS_123.45");
  shortAllocation = 1;
  assert(!copyGame(game, firstLocalDrive()) && noRoom == 1);
  assert(access(LOCAL ".part", F_OK) && access(LOCAL ".part.pos", F_OK));
  shortAllocation = 0;
  readError = 1;
  assert(!copyGame(game, firstLocalDrive()) && failed == 1);
  assert(!access(LOCAL ".part", F_OK) && !access(LOCAL ".part.pos", F_OK));
  readError = 0;
  firstOffset = -1;
  cancel = 1;
  assert(!copyGame(game, firstLocalDrive()));
  struct stat st;
  assert(!stat(LOCAL ".part", &st) && (size_t)st.st_size == size && !access(LOCAL ".part.pos", F_OK));
  assert(firstOffset == MB);
  cancel = 0;
  cancelWait = 1;
  assert(!copyGame(game, firstLocalDrive()) && waiting > 5);
  assert(!access(LOCAL ".part", F_OK) && !access(LOCAL ".part.pos", F_OK));
  cancelWait = 0;
  put(path, line, 65);
  firstOffset = -1;
  assert(copyGame(game, firstLocalDrive()));
  assert(firstOffset == MB && checking && waiting);
  assert(!strcmp(game->name, "Game") && !strcmp(game->fullPath, LOCAL) && !strcmp(game->remotePath, SERVER));
  assert(!access(LOCAL, F_OK) && access(LOCAL ".part", F_OK) && access(LOCAL ".part.pos", F_OK));
  ArgumentList *args = calloc(1, sizeof(*args));
  prepareVMCArguments(game, args);
  assert(args->first && !strcmp(args->first->value, CARD));
  freeArgumentList(args);
  args = calloc(1, sizeof(*args));
  Argument *mc0 = insertArgument(args, "mc0", "mass0:/custom.bin");
  prepareVMCArguments(game, args);
  assert(!strcmp(mc0->value, "mass0:/custom.bin"));
  mc0->isGlobal = 1;
  mc0->isDisabled = 1;
  prepareVMCArguments(game, args);
  assert(mc0->isDisabled && !strcmp(mc0->value, "mass0:/custom.bin"));
  mc0->isDisabled = 0;
  prepareVMCArguments(game, args);
  assert(!strcmp(mc0->value, CARD));
  freeArgumentList(args);
  assert(!deleteGame(game));
  confirm = 1;
  assert(deleteGame(game) && !game->remoteDevice && !strcmp(game->fullPath, SERVER));
  assert(!strcmp(game->name, "Game.chd"));
  assert(access(LOCAL, F_OK) && !stat(CARD, &st) && st.st_size == 4);
  put(CARD, "offline", 7);
  assert(copyGame(game, firstLocalDrive()) && !stat(CARD, &st) && st.st_size == 7);
  assert(deleteGame(game));
  assert(!unlink(CARD));
  // Interrupt the card read after the game has passed verification.
  assert(!truncate("udpfs0:/SLUS_123.45_0.bin", MB + 1));
  cardReadError = 1;
  assert(copyGame(game, firstLocalDrive()));
  readError = 0;
  assert(!cardReadError && access(CARD, F_OK) && access(CARD ".part", F_OK));
  assert(deleteGame(game));
  assert(!unlink("udpfs0:/SLUS_123.45_0.bin"));
  // A directory makes the read-write open fail with an error other than ENOENT.
  assert(!mkdir("udpfs0:/SLUS_123.45_0.bin", 0700));
  assert(copyGame(game, firstLocalDrive()) && access(CARD, F_OK));
  assert(deleteGame(game));
  assert(!rmdir("udpfs0:/SLUS_123.45_0.bin"));
  assert(copyGame(game, firstLocalDrive()));
  args = calloc(1, sizeof(*args));
  prepareVMCArguments(game, args);
  assert(!args->first && access(CARD, F_OK));
  freeArgumentList(args);
  assert(deleteGame(game));
  line[0] = line[0] == '0' ? '1' : '0';
  put(path, line, 65);
  assert(!copyGame(game, firstLocalDrive()) && mismatch == 1);
  assert(access(LOCAL, F_OK) && access(LOCAL ".part", F_OK) && access(LOCAL ".part.pos", F_OK));
  freeTargetList(list);
}

int main(void) {
  paths();
  merge();
  progress();
  workflow();
  puts("NHDDL local copy tests passed");
  return 0;
}
