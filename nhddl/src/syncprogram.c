// Installs new versions of ps2sync on the PS2's system partition
#define NEWLIB_PORT_AWARE
#include "syncprogram.h"
#include "common.h"
#include "devices/devices.h"
#include "devices/init.h"
#include "dprintf.h"
#include "options.h"
#include "sha256.h"
#include "ui/copy.h"
#include <errno.h>
#include <fileXio_rpc.h>
#include <hdd-ioctl.h>
#include <io_common.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

// Comes with a sync. scripts/ps2hdd-boot.sh puts the first version in the launcher folder
#define NEW_PROGRAM "/neutrino/ps2sync-boot.elf"
// What it starts when it is done
#define NEXT_PROGRAM "/neutrino/nhddl-v2.elf"
#define PARTITION "hdd0:__system"
#define MOUNTPOINT "pfs1:"
#define INSTALLED MOUNTPOINT "/launcher/PS2SYNC.ELF"
#define INSTALLED_BACKUP MOUNTPOINT "/launcher/PS2SYNC.BAK"
#define INSTALLED_PART MOUNTPOINT "/launcher/PS2SYNC.NEW"
// SHA-256 of the last version that needs no more work, in the configuration directory
#define STATE_FILE "ps2sync.sha256"
#define MAX_SIZE (4 * COPY_CHUNK)

typedef struct {
  unsigned char *data;
  int size; // Negative error without data
} File;

static File readFile(const char *path) {
  File file = {NULL, -EIO};
  int fd = fileXioOpen(path, FIO_O_RDONLY);
  if (fd < 0) {
    file.size = fd;
    return file;
  }
  int64_t size = fileXioLseek64(fd, 0, FIO_SEEK_END);
  if (size > 0 && size <= MAX_SIZE && fileXioLseek64(fd, 0, FIO_SEEK_SET) == 0 && (file.data = memalign(64, size))) {
    if (!readAll(fd, file.data, size)) {
      file.size = size;
    } else {
      free(file.data);
      file.data = NULL;
    }
  }
  fileXioClose(fd);
  return file;
}

static int writeFile(const char *path, const File *file) {
  int fd = fileXioOpen(path, CREATE_FILE, 0666);
  if (fd < 0)
    return -1;
  int res = writeAll(fd, file->data, file->size);
  return fileXioClose(fd) < 0 ? -1 : res;
}

static int isSame(const File *a, const File *b) { return a->data && b->data && a->size == b->size && !memcmp(a->data, b->data, a->size); }

static int hasContents(const char *path, const File *file) {
  File found = readFile(path);
  int same = isSame(&found, file);
  free(found.data);
  return same;
}

// Copies both versions to the partition and only then puts the new one in place, so the PS2 can always start
static int install(const File *program, const File *installed) {
  if (fileXioMount(MOUNTPOINT, PARTITION, FIO_MT_RDWR) < 0)
    return -1;
  int res = writeFile(INSTALLED_BACKUP, installed) || writeFile(INSTALLED_PART, program) || fileXioSync(MOUNTPOINT, FXIO_WAIT) < 0;
  // Mount it again to compare what is on the drive, not what the driver remembers
  fileXioUmount(MOUNTPOINT);
  if (fileXioMount(MOUNTPOINT, PARTITION, FIO_MT_RDWR) < 0)
    return -1;
  res = res || !hasContents(INSTALLED_BACKUP, installed) || !hasContents(INSTALLED_PART, program) ||
        fileXioRename(INSTALLED_PART, INSTALLED) < 0;
  if (res)
    fileXioRemove(INSTALLED_PART);
  fileXioUmount(MOUNTPOINT);
  fileXioDevctl("hdd0:", HDIOC_FLUSH, NULL, 0, NULL, 0);
  return res;
}

static Target header = {.name = "ps2sync", .id = "Updates this PS2 when it starts"};

// Returns 2 if this version was installed, 1 if it already was or has no place on this PS2, and 0 to look again on the
// next start
static int updateInstalled(const File *program) {
  if (initPartitions())
    return 0;
  int res = fileXioMount(MOUNTPOINT, PARTITION, FIO_MT_RDONLY);
  if (res < 0) {
    DPRINTF("Can't open " PARTITION ": %d\n", res);
    // HDL mode's driver doesn't find the partitions of every drive that has them
    return res == -ENOENT || (res == -ENODEV && !(LAUNCHER_OPTIONS.mode & MODE_HDL));
  }
  File installed = readFile(INSTALLED);
  fileXioUmount(MOUNTPOINT);

  if (!installed.data) {
    res = installed.size == -ENOENT;
  } else if (!(res = isSame(program, &installed))) {
    if (copyPrompt(&header, "Update is available", 3)) {
      if (!install(program, &installed))
        res = 2;
      else
        copyPrompt(&header, "Couldn't install the new sync program.\nThe old one is still in place.", 0);
    }
  }
  free(installed.data);
  return res;
}

const char *updateSyncProgram(void) {
  static char newProgram[PATH_MAX + 1];
  char path[PATH_MAX + 1], sum[65];
  uint8_t digest[32];
  int res = 0;
  File program = {NULL, 0};
  struct DeviceMapEntry *drive = NULL;
  for (int i = 0; i < MAX_DEVICES && !program.data; i++) {
    drive = &deviceModeMap[i];
    if (!drive->mountpoint || drive->mode != MODE_ATA)
      continue;
    snprintf(newProgram, sizeof(newProgram), "%s" NEW_PROGRAM, drive->mountpoint);
    program = readFile(newProgram);
  }
  if (!program.data)
    return NULL;
  if (program.size < 4 || memcmp(program.data, "\x7f" "ELF", 4))
    goto exit;

  sha256(program.data, program.size, digest);
  sha256_hex(digest, sum);
  File state = {(unsigned char *)sum, 64};
  buildConfigFilePath(path, drive->mountpoint, STATE_FILE);
  if (!hasContents(path, &state) && (res = updateInstalled(&program))) {
    makeFolder(path);
    writeFile(path, &state);
  }
  if (res == 2) {
    snprintf(path, sizeof(path), "%s" NEXT_PROGRAM, drive->mountpoint);
    int fd = fileXioOpen(path, FIO_O_RDONLY);
    if (fd < 0) {
      copyPrompt(&header, "The new sync program will run the next time the PS2 starts.", 0);
      res = 0;
    } else {
      fileXioClose(fd);
      if (drive->sync)
        drive->sync();
    }
  }
exit:
  free(program.data);
  return res == 2 ? newProgram : NULL;
}
