#include "devices/init.h"
#include "options.h"
#include "syncprogram.h"
#include "ui/copy.h"
#include <assert.h>
#include <errno.h>
#include <fileXio_rpc.h>
#include <hdd-ioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NEW "mass0:/neutrino/ps2sync-boot.elf"
#define NHDDL "mass0:/neutrino/nhddl-v2.elf"
#define STATE "mass0:/nhddl/ps2sync.sha256"
#define LAUNCHER "hdd0:__system/launcher"
#define INSTALLED LAUNCHER "/PS2SYNC.ELF"
#define V1 "\x7f" "ELF version 1"
#define V2 "\x7f" "ELF version two"

LauncherOptions LAUNCHER_OPTIONS;
struct DeviceMapEntry deviceModeMap[MAX_DEVICES] = {
    {.mountpoint = "udpfs0:", .mode = MODE_UDPFS, .scan = findISO},
    {.mountpoint = "mass0:", .mode = MODE_ATA, .scan = findISO},
};

int findISO(TargetList *list, struct DeviceMapEntry *device) {
  (void)list;
  (void)device;
  abort();
}

void buildConfigFilePath(char *out, const char *mountpoint, const char *name) { sprintf(out, "%s/nhddl/%s", mountpoint, name); }

int copyProgress(Target *target, const char *phase, uint64_t done, uint64_t total, const char *rate) {
  (void)target;
  (void)phase;
  (void)done;
  (void)total;
  (void)rate;
  abort();
}

static void put(const char *path, const char *text) {
  FILE *file = fopen(path, "wb");
  assert(file && fputs(text, file) >= 0 && !fclose(file));
}

static int is(const char *path, const char *text) {
  char data[128] = "";
  FILE *file = fopen(path, "rb");
  if (!file)
    return !text;
  data[fread(data, 1, sizeof(data) - 1, file)] = '\0';
  fclose(file);
  return text && !strcmp(data, text);
}

// The drive's drivers, with the ways they can go wrong
static int loads, loadError, mounts, mountError, mounted, writable, syncError, renameError, flushes;
static const char *damage; // This file changes on the way to the drive

int initPartitions(void) {
  loads++;
  return loadError;
}

int fileXioMount(const char *mountpoint, const char *device, int flags) {
  assert(!strcmp(mountpoint, "pfs1:") && !strcmp(device, "hdd0:__system") && !mounted);
  mounts++;
  if (mountError)
    return mountError;
  if (access(device, F_OK))
    return -ENOENT;
  writable = flags == FIO_MT_RDWR;
  mounted = !symlink(device, mountpoint);
  assert(mounted);
  return 0;
}

int fileXioUmount(const char *mountpoint) {
  assert(mounted);
  mounted = 0;
  if (damage && !access(damage, F_OK))
    put(damage, "damaged");
  return unlink(mountpoint);
}

int fileXioSync(const char *mountpoint, int flags) {
  (void)flags;
  assert(mounted && !strcmp(mountpoint, "pfs1:"));
  return syncError;
}

int fileXioDevctl(const char *name, int cmd, void *arg, unsigned int arglen, void *buf, unsigned int buflen) {
  (void)arg;
  (void)arglen;
  (void)buf;
  (void)buflen;
  assert(!strcmp(name, "hdd0:") && cmd == HDIOC_FLUSH && !mounted);
  flushes++;
  return 0;
}

int fileXioOpen(const char *path, int flags, ...) {
  assert(strncmp(path, "pfs", 3) || (mounted && (flags == O_RDONLY || writable)));
  int fd = open(path, flags, 0666);
  return fd < 0 ? -errno : fd;
}

int fileXioClose(int fd) { return close(fd); }

int fileXioRead(int fd, void *buf, int size) { return read(fd, buf, size); }

off_t fileXioLseek64(int fd, off_t offset, int whence) { return lseek(fd, offset, whence); }

// A file can be replaced on a PS2 partition, but not on the exFAT drive
int renameNew(const char *from, const char *to) {
  int partition = !strncmp(to, "pfs1:", 5);
  if (partition && renameError)
    return renameError;
  return !partition && !access(to, F_OK) ? -1 : rename(from, to);
}

static int questions, messages, answer;
static char lastMessage[128];

int copyPrompt(Target *target, const char *message, int confirm) {
  assert(!mounted && target->name && target->id);
  if (confirm)
    questions++;
  else
    messages++;
  snprintf(lastMessage, sizeof(lastMessage), "%s", message);
  return answer;
}

// Starts NHDDL and checks what happened to the question, the message and the drivers.
// Returns the program to start now
static const char *start(int asks, int tells, int wantLoads) {
  questions = messages = loads = 0;
  const char *program = updateSyncProgram();
  assert(questions == asks && messages == tells && loads == wantLoads && !mounted);
  assert(is(LAUNCHER "/PS2SYNC.NEW", NULL));
  return program;
}

int main(void) {
  assert(!mkdir("mass0:", 0777) && !mkdir("mass0:/neutrino", 0777));
  assert(!mkdir("hdd0:__system", 0777) && !mkdir(LAUNCHER, 0777));

  // Nothing came with the sync, or it isn't a program
  put(NHDDL, "");
  put(INSTALLED, V1);
  start(0, 0, 0);
  put(NEW, "<html>");
  start(0, 0, 0);

  // The same version is only compared once
  put(NEW, V1);
  start(0, 0, 1);
  start(0, 0, 0);

  // A new one is offered on every start until it is installed
  put(NEW, V2);
  answer = 0;
  assert(!start(1, 0, 1));
  assert(!start(1, 0, 1));
  assert(is(INSTALLED, V1) && is(LAUNCHER "/PS2SYNC.BAK", NULL) && !flushes);

  // Whatever goes wrong, the old one stays
  answer = 1;
  syncError = -EIO;
  start(1, 1, 1);
  syncError = 0;
  renameError = -EIO;
  start(1, 1, 1);
  renameError = 0;
  damage = LAUNCHER "/PS2SYNC.NEW";
  start(1, 1, 1);
  damage = LAUNCHER "/PS2SYNC.BAK";
  assert(!start(1, 1, 1));
  damage = NULL;
  assert(is(INSTALLED, V1) && strstr(lastMessage, "Couldn't"));

  // The drivers don't load, or the partition can't be read this time
  loadError = 1;
  start(0, 0, 1);
  loadError = 0;
  mountError = -EIO;
  start(0, 0, 1);
  mountError = 0;

  // It starts right away, once
  flushes = 0;
  const char *program = start(1, 0, 1);
  assert(program && !strcmp(program, NEW));
  assert(is(INSTALLED, V2) && is(LAUNCHER "/PS2SYNC.BAK", V1) && flushes);
  assert(!start(0, 0, 0));

  // It couldn't come back to an NHDDL with another name, so it waits for the next start of the PS2
  put(NEW, V1);
  assert(!rename(NHDDL, "other.elf"));
  assert(!start(1, 1, 1));
  assert(is(INSTALLED, V1) && strstr(lastMessage, "next time"));

  // Never added to a PS2 that starts without it
  put(NEW, V2);
  assert(!unlink(INSTALLED));
  start(0, 0, 1);
  assert(is(INSTALLED, NULL));
  start(0, 0, 0);

  // Not a PS2 drive. The drivers aren't tried again until the next version
  put(NEW, V1);
  mountError = -ENODEV;
  start(0, 0, 1);
  start(0, 0, 0);
  mountError = 0;
  put(NEW, V2);
  assert(!rename("hdd0:__system", "gone"));
  start(0, 0, 1);
  start(0, 0, 0);

  // HDL mode's own driver can miss the partitions of a drive that has them
  put(NEW, V1);
  LAUNCHER_OPTIONS.mode = MODE_ATA | MODE_HDL;
  mountError = -ENODEV;
  start(0, 0, 1);
  start(0, 0, 1);
  puts("sync program tests passed");
  return 0;
}
