#include "covers.h"
#include "devices/devices.h"
#include "pngsize.h"
#include "ui/copy.h"
#include <assert.h>
#include <errno.h>
#include <fileXio_rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define INDEX "mass0:/neutrino/coverpack.idx"
#define PACK "mass0:/neutrino/covers.pak"
#define ID "00112233445566778899aabbccddeeff"
#define PS1_GAME "Advanced Dungeons & Dragons - Iron & Blood - Warriors of Ravenloft (USA)"
#define SHA "98cc5516f378362dba42fbcb4cb88ef6c18dc45f48db60c4ede7a62d9d9ead5c "

struct DeviceMapEntry deviceModeMap[MAX_DEVICES] = {
    {.mountpoint = "udpfs0:", .mode = MODE_UDPFS},
    {.mountpoint = "mass0:", .mode = MODE_ATA},
};

static int opens, openFiles;

int fileXioOpen(const char *path, int flags, ...) {
  int fd = open(path, flags, 0666);
  opens++;
  openFiles += fd >= 0;
  return fd < 0 ? -errno : fd;
}

int fileXioClose(int fd) {
  openFiles--;
  return close(fd);
}

int fileXioRead(int fd, void *buf, int size) { return read(fd, buf, size); }

off_t fileXioLseek64(int fd, off_t offset, int whence) { return lseek(fd, offset, whence); }

static void put(const char *path, const void *data, size_t size) {
  FILE *file = fopen(path, "wb");
  assert(file && fwrite(data, 1, size, file) == size && !fclose(file));
}

static int is(const char *id, const char *want) {
  int size = -1;
  char *cover = readPackedCover(id, &size);
  int res = want ? cover && size == (int)strlen(want) && !memcmp(cover, want, size) : !cover;
  free(cover);
  return res;
}

static int allowed(uint32_t width, uint32_t height, size_t size) {
  uint8_t png[PNG_SIZE_BYTES] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
  for (int i = 0; i < 4; i++) {
    png[16 + i] = width >> (24 - 8 * i);
    png[20 + i] = height >> (24 - 8 * i);
  }
  return coverSizeAllowed(png, size);
}

static void coverSizes(void) {
  assert(allowed(140, 200, PNG_SIZE_BYTES) && allowed(256, 400, PNG_SIZE_BYTES));
  assert(!allowed(257, 200, PNG_SIZE_BYTES) && !allowed(140, 401, PNG_SIZE_BYTES));
  assert(!allowed(512, 736, PNG_SIZE_BYTES) && !allowed(0xffffffff, 1, PNG_SIZE_BYTES));
  assert(!allowed(140, 200, PNG_SIZE_BYTES - 1));
  assert(!coverSizeAllowed("not a PNG at all, only text", PNG_SIZE_BYTES));
}

int main(void) {
  coverSizes();
  char pack[2048] = "nhddl covers " ID "\n";
  strcpy(&pack[512], "second");
  strcpy(&pack[1024], "first!!");
  strcpy(&pack[1536], "third");
  const char index[] = "# covers " ID "\n" SHA "512 6 SLUS_202.65_COV.png\n" SHA "1024 7 SCES_500.00_COV.png\n" SHA "1536 5 " PS1_GAME "_COV.png\n";
  assert(!mkdir("mass0:", 0777) && !mkdir("mass0:/neutrino", 0777));

  // No pack: only looked for once
  assert(is("SLUS_202.65", NULL));
  opens = 0;
  assert(is("SLUS_202.65", NULL) && !opens);
  closeCoverPack();

  // Any order, with the file opened once
  put(INDEX, index, strlen(index));
  put(PACK, pack, 1541);
  assert(is("SLUS_202.65", "second") && openFiles == 1);
  opens = 0;
  assert(is("SCES_500.00", "first!!") && is(PS1_GAME, "third") && is("SLUS_202.65", "second"));
  assert(is("SLUS_202", NULL) && is("", NULL) && is("ZZZZ_000.00", NULL) && !opens);
  closeCoverPack();
  assert(!openFiles);
  closeCoverPack();

  // Not all of it is here yet
  put(PACK, pack, 1540);
  assert(is("SLUS_202.65", "second") && is(PS1_GAME, NULL));
  closeCoverPack();

  // The pack belongs to another index, or one of them is damaged
  pack[20]++;
  put(PACK, pack, 1541);
  assert(is("SLUS_202.65", NULL) && !openFiles);
  closeCoverPack();
  pack[20]--;
  put(PACK, pack, 100);
  assert(is("SLUS_202.65", NULL) && !openFiles);
  closeCoverPack();
  put(PACK, pack, 1541);
  put(INDEX, "hello", 5);
  assert(is("SLUS_202.65", NULL) && !openFiles);
  closeCoverPack();
  puts("cover tests passed");
  return 0;
}
