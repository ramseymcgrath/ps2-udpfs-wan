// Reads covers from the single file ps2sync keeps on the HDD
#define NEWLIB_PORT_AWARE
#include "covers.h"
#include "coverpack.h"
#include "devices/devices.h"
#include "dprintf.h"
#include "ui/copy.h"
#include <fileXio_rpc.h>
#include <io_common.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INDEX_FILE "/neutrino/coverpack.idx"
#define PACK_FILE "/neutrino/covers.pak"

static coverpack_t pack;     // Sorted by name
static char *indexText;      // The names in pack point into it
static int packFile = -1;
static int64_t packSize;
static int searched;

static int compareCovers(const void *a, const void *b) { return strcmp(((const cover_t *)a)->name, ((const cover_t *)b)->name); }

// Reads and parses the index into pack
static int loadIndex(const char *path) {
  int fd = fileXioOpen(path, FIO_O_RDONLY);
  if (fd < 0)
    return -1;
  int res = -1;
  int64_t size = fileXioLseek64(fd, 0, FIO_SEEK_END);
  if (size > 0 && size <= COVERPACK_INDEX_MAX && fileXioLseek64(fd, 0, FIO_SEEK_SET) == 0 && (indexText = memalign(64, size + 1)) &&
      !readAll(fd, (unsigned char *)indexText, size)) {
    indexText[size] = '\0';
    res = coverpack_parse(indexText, &pack);
  }
  fileXioClose(fd);
  return res;
}

static int openPack(const char *mountpoint) {
  static uint8_t header[COVERPACK_HEADER] __attribute__((aligned(64)));
  char path[64];
  snprintf(path, sizeof(path), "%s" INDEX_FILE, mountpoint);
  if (loadIndex(path))
    return -1;
  snprintf(path, sizeof(path), "%s" PACK_FILE, mountpoint);
  if ((packFile = fileXioOpen(path, FIO_O_RDONLY)) < 0)
    return -1;
  packSize = fileXioLseek64(packFile, 0, FIO_SEEK_END);
  if (fileXioLseek64(packFile, 0, FIO_SEEK_SET) != 0 || readAll(packFile, header, sizeof(header)) || !coverpack_is(&pack, header)) {
    DPRINTF("WARN: %s doesn't match its index\n", path);
    return -1;
  }
  qsort(pack.covers, pack.count, sizeof(cover_t), compareCovers);
  return 0;
}

void closeCoverPack(void) {
  if (packFile >= 0)
    fileXioClose(packFile);
  packFile = -1;
  coverpack_free(&pack);
  free(indexText);
  indexText = NULL;
  searched = 0;
}

void *readPackedCover(const char *titleID, int *size) {
  for (int i = 0; !searched && packFile < 0 && i < MAX_DEVICES; i++)
    if (deviceModeMap[i].mode == MODE_ATA && deviceModeMap[i].mountpoint && openPack(deviceModeMap[i].mountpoint))
      closeCoverPack();
  searched = 1;
  if (packFile < 0)
    return NULL;

  char name[COVERPACK_NAME_MAX];
  if (snprintf(name, sizeof(name), "%s_COV.png", titleID) >= (int)sizeof(name))
    return NULL;
  const cover_t key = {.name = name};
  const cover_t *cover = bsearch(&key, pack.covers, pack.count, sizeof(cover_t), compareCovers);
  // ps2sync may not have copied all of it yet
  if (!cover || (int64_t)cover->offset + cover->length > packSize)
    return NULL;
  unsigned char *data = memalign(64, cover->length);
  if (data && (fileXioLseek64(packFile, cover->offset, FIO_SEEK_SET) != cover->offset || readAll(packFile, data, cover->length))) {
    free(data);
    data = NULL;
  }
  *size = cover->length;
  return data;
}
