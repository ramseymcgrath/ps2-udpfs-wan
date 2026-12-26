#include "localcopy.h"
#include "pops.h"
#include "sha256.h"
#include "ui/copy.h"
#include "vmc.h"
#include <assert.h>
#include <elf.h>
#include <errno.h>
#include <fileXio_rpc.h>
#include <libmc.h>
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

// Checks the indexes and links of the whole list
static void checkOrder(TargetList *list, int total) {
  int idx = 0;
  Target *prev = NULL;
  for (Target *t = list->first; t; t = t->next) {
    assert(t->idx == idx++ && t->prev == prev);
    assert(!t->otherCopy || t->otherCopy->otherCopy == t);
    prev = t;
  }
  assert(idx == total && list->total == total && list->last == prev);
}

static void copies(void) {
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
  Target *secondServer = add(list, 0, "udpfs0:/Two.zso.iso", "C");
  assert(!sameGame(server, diffId) && !sameGame(local, diffName) && sameGame(local, server));
  linkCopies(list);
  // Both copies stay in the list, because each one has its own saves
  checkOrder(list, 7);
  assert(list->first == server && list->last == secondServer);
  assert(!mmce->otherCopy && !diffId->otherCopy && !diffName->otherCopy);
  assert(local->otherCopy == server && !strcmp(server->fullPath, SERVER));
  assert(second->otherCopy == secondServer);
  Target *clone = copyTarget(local);
  assert(!clone->otherCopy);
  freeTarget(&(TargetList){0}, clone);

  // The copy on the device that was used last is selected again
  assert(findTitle(list, "/DVD/Game.chd.iso", deviceModeMap) == server);
  Target *sameName = add(list, 2, "mass0:/Game.iso", "A");
  assert(findTitle(list, "/Game.iso", &deviceModeMap[2]) == sameName);
  assert(findTitle(list, "/Game.iso", &deviceModeMap[1]) == mmce);
  assert(findTitle(list, "/Game.iso", deviceModeMap) == mmce); // Not there anymore
  assert(!findTitle(list, "/None.iso", deviceModeMap));
  deviceModeMap[2].metadev = &hdl;
  assert(findTitle(list, "/Game.iso", &hdl) == sameName);
  deviceModeMap[2].metadev = NULL;
  freeTargetList(list);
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

int fileXioOpen(const char *path, int flags, ...) {
  int fd = open(path, flags, 0666);
  return fd < 0 ? -errno : fd;
}

int fileXioClose(int fd) { return close(fd); }

// Unlike rename on the host, the PS2's file systems don't replace files
int renameNew(const char *from, const char *to) { return access(to, F_OK) ? rename(from, to) : -EEXIST; }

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
static char lastPhase[64], lastMessage[128];
static int popsMessages;

int copyProgress(Target *target, const char *phase, uint64_t done, uint64_t total, const char *rate) {
  (void)target;
  (void)rate;
  assert(access(LOCAL, F_OK) != 0);
  snprintf(lastPhase, sizeof(lastPhase), "%s", phase);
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
  if (total && !strncmp(phase, "Copying", 7) && strcmp(phase, "Copying memory card")) {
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
  else if (!ask && !strcmp(message, "The copy didn't match the server. Try again."))
    mismatch++;
  else if (!ask)
    assert(popsMessages);
  snprintf(lastMessage, sizeof(lastMessage), "%s", message);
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
  assert(!copyGame(list, game, firstLocalDrive()) && noRoom == 1);
  assert(access(LOCAL ".part", F_OK) && access(LOCAL ".part.pos", F_OK));
  shortAllocation = 0;
  readError = 1;
  assert(!copyGame(list, game, firstLocalDrive()) && failed == 1);
  assert(!access(LOCAL ".part", F_OK) && !access(LOCAL ".part.pos", F_OK));
  readError = 0;
  firstOffset = -1;
  cancel = 1;
  assert(!copyGame(list, game, firstLocalDrive()));
  struct stat st;
  assert(!stat(LOCAL ".part", &st) && (size_t)st.st_size == size && !access(LOCAL ".part.pos", F_OK));
  assert(firstOffset == MB);
  cancel = 0;
  cancelWait = 1;
  assert(!copyGame(list, game, firstLocalDrive()) && waiting > 5);
  assert(!access(LOCAL ".part", F_OK) && !access(LOCAL ".part.pos", F_OK));
  cancelWait = 0;
  put(path, line, 65);
  firstOffset = -1;
  game->lastPlayed = 5;
  assert(copyGame(list, game, firstLocalDrive()));
  assert(firstOffset == MB && checking && waiting);
  checkOrder(list, 2);
  Target *local = game->otherCopy;
  assert(!strcmp(game->fullPath, SERVER) && game->device == deviceModeMap);
  assert(!strcmp(local->name, "Game") && !strcmp(local->fullPath, LOCAL) && local->device == firstLocalDrive());
  assert(!strcmp(local->id, game->id) && local->lastPlayed == 5);
  assert(!access(LOCAL, F_OK) && access(LOCAL ".part", F_OK) && access(LOCAL ".part.pos", F_OK));
  ArgumentList *args = calloc(1, sizeof(*args));
  prepareVMCArguments(local, args);
  assert(args->first && !strcmp(args->first->value, CARD));
  freeArgumentList(args);
  args = calloc(1, sizeof(*args));
  Argument *mc0 = insertArgument(args, "mc0", "mass0:/custom.bin");
  prepareVMCArguments(local, args);
  assert(!strcmp(mc0->value, "mass0:/custom.bin"));
  mc0->isGlobal = 1;
  mc0->isDisabled = 1;
  prepareVMCArguments(local, args);
  assert(mc0->isDisabled && !strcmp(mc0->value, "mass0:/custom.bin"));
  mc0->isDisabled = 0;
  prepareVMCArguments(local, args);
  assert(!strcmp(mc0->value, CARD));
  freeArgumentList(args);
  assert(!deleteGame(list, local));
  confirm = 1;
  assert(!deleteGame(list, game)); // Only copies on this PS2 can be deleted
  assert(deleteGame(list, local) && !game->otherCopy && !strcmp(game->fullPath, SERVER));
  checkOrder(list, 1);
  assert(access(LOCAL, F_OK) && !stat(CARD, &st) && st.st_size == 4);
  put(CARD, "offline", 7);
  assert(copyGame(list, game, firstLocalDrive()) && !stat(CARD, &st) && st.st_size == 7);
  assert(deleteGame(list, game->otherCopy));
  assert(!unlink(CARD));
  // Interrupt the card read after the game has passed verification.
  assert(!truncate("udpfs0:/SLUS_123.45_0.bin", MB + 1));
  cardReadError = 1;
  assert(copyGame(list, game, firstLocalDrive()));
  readError = 0;
  assert(!cardReadError && access(CARD, F_OK) && access(CARD ".part", F_OK));
  assert(deleteGame(list, game->otherCopy));
  assert(!unlink("udpfs0:/SLUS_123.45_0.bin"));
  // A directory makes the read-write open fail with an error other than ENOENT.
  assert(!mkdir("udpfs0:/SLUS_123.45_0.bin", 0700));
  assert(copyGame(list, game, firstLocalDrive()) && access(CARD, F_OK));
  assert(deleteGame(list, game->otherCopy));
  assert(!rmdir("udpfs0:/SLUS_123.45_0.bin"));
  assert(copyGame(list, game, firstLocalDrive()));
  args = calloc(1, sizeof(*args));
  prepareVMCArguments(game->otherCopy, args);
  assert(!args->first && access(CARD, F_OK));
  freeArgumentList(args);
  assert(deleteGame(list, game->otherCopy));
  line[0] = line[0] == '0' ? '1' : '0';
  put(path, line, 65);
  assert(!copyGame(list, game, firstLocalDrive()) && mismatch == 1);
  assert(access(LOCAL, F_OK) && access(LOCAL ".part", F_OK) && access(LOCAL ".part.pos", F_OK));
  freeTargetList(list);
}

// Writes a POPSTARTER.ELF with two segments, the second one changed by the caller
static void putElf(const char *path, Elf32_Ehdr *header, Elf32_Phdr *second) {
  uint8_t file[512] = {0};
  Elf32_Phdr first = {.p_type = PT_LOAD, .p_offset = 256, .p_vaddr = 0x100000, .p_filesz = 100, .p_memsz = 100};
  memcpy(file, header, sizeof(*header));
  memcpy(file + 64, &first, sizeof(first));
  memcpy(file + 64 + sizeof(first), second, sizeof(*second));
  memset(file + 256, 'a', 100);
  memset(file + 400, 'b', 50);
  put(path, file, sizeof(file));
}

//
// POPS titles
//

// The card in each slot: its type and what mcSync returns for it
static int cardType[2], cardResult[2], checkedPort;
int mcInit(int type) { return type == MC_TYPE_XMC ? 0 : -1; }
int mcGetInfo(int port, int slot, int *type, int *space, int *format) {
  assert(!slot);
  checkedPort = port;
  *type = cardType[port];
  *space = *format = 0;
  return 0;
}
int mcSync(int mode, int *cmd, int *result) {
  assert(mode == MC_WAIT && !cmd);
  *result = cardResult[checkedPort];
  return 1;
}

static int hasBytes(const char *path, const char *want) {
  char got[128] = "";
  FILE *file = fopen(path, "rb");
  if (!file)
    return 0;
  size_t n = fread(got, 1, sizeof(got), file);
  fclose(file);
  return n == strlen(want) && !memcmp(got, want, n);
}

#define ADDRESS "192.168.3.141,mask=255.255.254.0,gw=192.168.3.1,dns=192.168.3.1"
#define POPS_SERVER "192.168.90.88:62977"
#define KEY "00112233445566778899aabbccddeeff"
#define SETTINGS "mc1:/POPSTARTER/UDPFS.CFG"

// Prepares the card. Returns the message shown to the user, or NULL if the game can start
static const char *prepare(Target *target, const char *address) {
  lastMessage[0] = '\0';
  int res = preparePOPSCard(target, address, POPS_SERVER, KEY);
  assert(res ? lastMessage[0] != 0 : 1);
  return res ? lastMessage : NULL;
}

static void pops(void) {
  popsMessages = 1;
  struct DeviceMapEntry *server = deviceModeMap;
  assert(!findPOPS()); // No POPS folder
  assert(!mkdir("udpfs0:/POPS", 0700) && !mkdir("udpfs0:/POPS/Folder.VCD", 0700) && !mkdir("udpfs0:/POPS/POPSTARTER", 0700));
  assert(!findPOPS());
  put("udpfs0:/POPS/POPSTARTER.ELF", "x", 1);
  assert(findPOPS() == server);
  TargetList *list = calloc(1, sizeof(*list));
  assert(findPOPSTitles(list, server) && !list->total);
  const char *files[] = {"Spyro.VCD", "crash (USA).VCD", "Ape.vcd", ".hidden.VCD", ".VCD", "POPS_IOX.PAK", "Bash.VCD"};
  for (size_t i = 0; i < sizeof(files) / sizeof(*files); i++) {
    char path[64];
    snprintf(path, sizeof(path), "udpfs0:/POPS/%s", files[i]);
    put(path, "x", 1);
  }
  assert(!findPOPSTitles(list, server));
  checkOrder(list, 3); // POPStarter only opens an uppercase .VCD
  Target *game = list->first->next;
  assert(!strcmp(list->first->name, "Bash") && !strcmp(game->name, "crash (USA)") && !strcmp(list->last->name, "Spyro"));
  assert(game->type == TARGET_POPS && game->device == server && !strcmp(game->id, game->name));
  assert(!strcmp(game->fullPath, "udpfs0:/POPS/crash (USA).VCD"));

  // POPStarter finds the game by the name of its own file
  uint8_t *buffer = malloc(USER_MEMORY_SIZE);
  ProgramLaunch launch;
  assert(loadPOPS(&launch, game, buffer)); // One byte long
  Elf32_Ehdr header = {.e_ident = {0x7f, 'E', 'L', 'F', ELFCLASS32, ELFDATA2LSB}, .e_machine = EM_MIPS, .e_entry = 0x100010,
                       .e_phoff = 64, .e_phentsize = sizeof(Elf32_Phdr), .e_phnum = 2};
  Elf32_Phdr second = {.p_type = PT_LOAD, .p_offset = 400, .p_vaddr = 0x101000, .p_filesz = 50, .p_memsz = 0x1af4dd0};
  const char *elf = "udpfs0:/POPS/POPSTARTER.ELF";
  putElf(elf, &header, &second); // Its .bss runs over the buffer
  assert(!loadPOPS(&launch, game, buffer) && launch.entry == 0x100010 && launch.size == 0x1000 + 50);
  assert(buffer[0] == 'a' && buffer[99] == 'a' && !buffer[100] && !buffer[0xfff] && buffer[0x1000] == 'b' && !buffer[0x1000 + 50]);
  assert(!strcmp(launch.elfPath, "mass:/POPS/XX.crash (USA).ELF"));

  // Segments outside of memory, or with file data over the buffer
  Elf32_Phdr bad[] = {second, second, second, second, second};
  bad[0].p_vaddr = 0xfff00;
  bad[1].p_memsz = 0x2000000;
  bad[2].p_vaddr = 0xfffff0;
  bad[2].p_memsz = 50;
  bad[3].p_filesz = 0xffffffff;
  bad[4].p_offset = 500; // Past the end of the file
  for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
    putElf(elf, &header, &bad[i]);
    assert(loadPOPS(&launch, game, buffer));
  }
  header.e_entry = 0x200000;
  putElf(elf, &header, &second);
  assert(loadPOPS(&launch, game, buffer));
  header.e_entry = 0x100010;
  putElf(elf, &header, &second);

  // 256 bytes with the terminator is the most the kernel passes
  char *id = game->id, longName[MAX_ARGUMENT_BYTES];
  memset(longName, 'x', sizeof(longName) - 1);
  size_t longest = MAX_ARGUMENT_BYTES - sizeof("mass:/POPS/XX..ELF");
  longName[longest] = '\0';
  game->id = longName;
  assert(!loadPOPS(&launch, game, buffer) && strlen(launch.elfPath) == MAX_ARGUMENT_BYTES - 1);
  strcat(longName, "x");
  assert(loadPOPS(&launch, game, buffer));
  game->id = id;
  free(buffer);

  // Without a card, with a PS1 card and with one that isn't formatted
  assert(!mkdir("mc0:", 0700) && !mkdir("mc1:", 0700));
  put("udpfs0:/POPS/POPSTARTER/usbd.irx", "net", 3);
  assert(strstr(prepare(game, ADDRESS), "memory card"));
  assert(!strstr(lastMessage, "PS1"));
  cardType[0] = MC_TYPE_PSX;
  cardResult[0] = -2;
  assert(strstr(prepare(game, ADDRESS), "PS1 memory card"));
  cardType[1] = MC_TYPE_PS2;
  cardResult[1] = -2;
  assert(strstr(prepare(game, ADDRESS), "formatted"));
  // One of the drivers isn't on the server: nothing is written
  cardResult[1] = -1; // A card that wasn't there before
  assert(strstr(prepare(game, ADDRESS), "usbhdfsd.irx") && access("mc1:/POPSTARTER", F_OK));

  // Only slot 2 has a card
  put("udpfs0:/POPS/POPSTARTER/usbhdfsd.irx", "stub", 4);
  confirm = 0; // An empty card doesn't need a question
  assert(!prepare(game, ADDRESS) && !lastMessage[0]);
  assert(hasBytes("mc1:/POPSTARTER/usbd.irx", "net") && hasBytes("mc1:/POPSTARTER/usbhdfsd.irx", "stub"));
  assert(hasBytes(SETTINGS, "ip=192.168.3.141 mask=255.255.254.0 gw=192.168.3.1 server=" POPS_SERVER " key=" KEY "\n"));
  assert(access("mc0:/POPSTARTER", F_OK));

  // Nothing is written twice, and settings from another start are replaced without a question
  assert(!chmod("mc1:/POPSTARTER/usbd.irx", 0400) && !chmod(SETTINGS, 0400));
  assert(!prepare(game, ADDRESS));
  assert(!chmod("mc1:/POPSTARTER/usbd.irx", 0600) && !chmod(SETTINGS, 0600));
  assert(!preparePOPSCard(game, "10.0.0.2,dns=10.0.0.1", "", "") && hasBytes(SETTINGS, "ip=10.0.0.2\n"));
  assert(!preparePOPSCard(game, "10.0.0.2", "10.0.0.1:5", "") && hasBytes(SETTINGS, "ip=10.0.0.2 server=10.0.0.1:5\n"));

  // The driver reads up to 239 bytes
  assert(!preparePOPSCard(game, "255.255.255.255,mask=255.255.255.255,gw=255.255.255.255,dns=255.255.255.255", "255.255.255.255:65535", KEY));
  struct stat info;
  assert(!stat(SETTINGS, &info) && info.st_size < 240);

  // Without an address there is no point
  assert(!unlink(SETTINGS) && strstr(prepare(game, "0.0.0.0"), "address") && strstr(prepare(game, ""), "address"));
  assert(access(SETTINGS, F_OK) && !prepare(game, ADDRESS));

  // Other drivers are only replaced if the user agrees
  put("mc1:/POPSTARTER/usbd.irx", "other", 5);
  assert(preparePOPSCard(game, ADDRESS, POPS_SERVER, KEY) && strstr(lastMessage, "Replace") && hasBytes("mc1:/POPSTARTER/usbd.irx", "other"));
  confirm = 1;
  assert(!preparePOPSCard(game, ADDRESS, POPS_SERVER, KEY) && hasBytes("mc1:/POPSTARTER/usbd.irx", "net"));

  // A card that can't be written
  assert(!unlink("mc1:/POPSTARTER/usbd.irx") && !mkdir("mc1:/POPSTARTER/usbd.irx", 0700));
  assert(strstr(prepare(game, ADDRESS), "write"));
  freeTargetList(list);
}

int main(void) {
  paths();
  copies();
  progress();
  workflow();
  pops();
  puts("NHDDL local copy tests passed");
  return 0;
}
