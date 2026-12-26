// Tests for the ID of PS1 discs
#include "discid.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void put(const char *path, const void *data, size_t len) {
  FILE *file = fopen(path, "wb");
  assert(file && fwrite(data, 1, len, file) == len && !fclose(file));
}

#define HEADER_SIZE (1024 * 1024)
#define SECTORS 300
typedef struct {
  int raw;           // Bytes per sector: 2352, or 2048 without headers
  int mode;          // Sector mode of a raw image
  uint32_t root;     // First sector of the root folder
  uint32_t rootSize; // Its size
  uint32_t cnf;      // Sector of SYSTEM.CNF
  uint32_t cnfSize;  // 0 for the length of boot
  const char *name;
  const char *boot;
  int badDescriptor, badRecord, truncate;
} Disc;
static const Disc usual = {.raw = 2352, .mode = 2, .root = 22, .rootSize = 2048, .cnf = 23, .name = "SYSTEM.CNF;1",
                           .boot = "BOOT = cdrom:\\SCUS_944.26;1\r\nTCB = 4\r\nEVENT = 16\r\n"};

static void putNumber(uint8_t *p, uint32_t n) {
  for (int i = 0; i < 4; i++)
    p[i] = p[7 - i] = n >> (8 * i);
}

static int putRecord(uint8_t *p, const char *name, int nameLength, uint32_t lba, uint32_t size, int flags) {
  int length = (33 + nameLength + 1) & ~1;
  p[0] = length;
  putNumber(p + 2, lba);
  putNumber(p + 10, size);
  p[25] = flags;
  p[32] = nameLength;
  memcpy(p + 33, name, nameLength);
  return length;
}

// Writes a .VCD, which has a header in front of the disc
static void putDisc(const char *path, Disc disc) {
  static uint8_t data[SECTORS][2048];
  memset(data, 0, sizeof(data));
  uint8_t *pvd = data[16];
  pvd[0] = 1;
  memcpy(pvd + 1, disc.badDescriptor ? "CD002" : "CD001\1", disc.badDescriptor ? 5 : 6);
  pvd[128] = 0, pvd[129] = 8;
  putRecord(pvd + 156, "", 1, disc.root, disc.rootSize, 2);
  if (disc.root < SECTORS - 3) {
    uint8_t *p = data[disc.root];
    p += putRecord(p, "", 1, disc.root, disc.rootSize, 2);
    p += putRecord(p, "\1", 1, disc.root, disc.rootSize, 2);
    p += putRecord(p, "SYSTEM.CNF;1", 12, 5, 2048, 2); // A folder
    p += putRecord(p, "SYSTEM.CNFX;1", 13, 5, 2048, 0);
    if (disc.rootSize > 2048)
      p = data[disc.root + 1];
    putRecord(p, disc.name, strlen(disc.name), disc.cnf, disc.cnfSize ? disc.cnfSize : strlen(disc.boot), 0);
    if (disc.badRecord)
      p[0] = disc.badRecord;
  }
  if ((disc.cnf & 0xffff) < SECTORS)
    memcpy(data[disc.cnf & 0xffff], disc.boot, strlen(disc.boot));

  FILE *file = fopen(path, "wb");
  assert(file);
  uint8_t sector[2352] = {0};
  assert(!fseek(file, HEADER_SIZE, SEEK_SET));
  for (int i = 0; i < SECTORS; i++) {
    memset(sector, 0, sizeof(sector));
    if (disc.raw == 2352) {
      memset(sector + 1, 0xff, 10);
      sector[15] = disc.mode;
      memcpy(sector + (disc.mode == 1 ? 16 : 24), data[i], 2048);
    } else {
      memcpy(sector, data[i], 2048);
    }
    assert(fwrite(sector, 1, disc.raw, file) == (size_t)disc.raw);
  }
  assert(!fclose(file));
  if (disc.truncate)
    assert(!truncate(path, HEADER_SIZE + disc.truncate));
}

static const char *idOf(const char *path) {
  static char id[DISC_ID_SIZE];
  memset(id, 'x', sizeof(id));
  return getPOPSDiscID(path, id) ? NULL : id;
}

static int isID(const char *got, const char *want) { return want ? got && !strcmp(got, want) : !got; }

static void checkDisc(Disc disc, const char *want) {
  putDisc("Game.VCD", disc);
  const char *got = idOf("Game.VCD");
  if (!isID(got, want)) {
    fprintf(stderr, "disc with %s: %s, want %s\n", disc.boot, got ? got : "none", want ? want : "none");
    abort();
  }
}

static void checkBoot(const char *boot, const char *want) {
  Disc disc = usual;
  disc.boot = boot;
  checkDisc(disc, want);
}

static void discImages(void) {
  assert(!idOf("missing.VCD"));
  put("Game.VCD", "x", 1);
  assert(!idOf("Game.VCD"));
  Disc disc = usual;
  checkDisc(disc, "SCUS_944.26");
  disc.mode = 1;
  checkDisc(disc, "SCUS_944.26");
  disc.raw = 2048;
  checkDisc(disc, "SCUS_944.26");
  disc = usual, disc.cnf = 234, disc.name = "system.cnf";
  checkDisc(disc, "SCUS_944.26");
  disc = usual, disc.root = 40, disc.rootSize = 4096;
  checkDisc(disc, "SCUS_944.26");
  disc = usual, disc.cnfSize = 0xffffffff; // Only the first sector is read
  checkDisc(disc, "SCUS_944.26");

  // Damaged images
  disc = usual, disc.badDescriptor = 1;
  checkDisc(disc, NULL);
  disc = usual, disc.name = "PSX.EXE;1";
  checkDisc(disc, NULL);
  disc = usual, disc.rootSize = 0;
  checkDisc(disc, NULL);
  disc = usual, disc.name = "OTHER.CNF;1", disc.rootSize = 0xffffffff;
  checkDisc(disc, NULL);
  disc = usual, disc.mode = 3;
  checkDisc(disc, NULL);
  const uint32_t sectors[] = {SECTORS, 0x7fffffff, 0xffffffff};
  for (int i = 0; i < 3; i++) {
    disc = usual, disc.root = sectors[i];
    checkDisc(disc, NULL);
    disc = usual, disc.cnf = sectors[i];
    checkDisc(disc, NULL);
  }
  // Would be sector 23 if its offset were allowed to wrap
  disc = usual, disc.raw = 2048, disc.cnf = 0x200000 + 23;
  checkDisc(disc, NULL);
  // Too short for the name in it
  const int lengths[] = {1, 32, 33, 44};
  for (int i = 0; i < 4; i++) {
    disc = usual, disc.badRecord = lengths[i];
    checkDisc(disc, NULL);
  }
  const int ends[] = {1, 16 * 2352 + 100, 17 * 2352, 23 * 2352 + 30};
  for (int i = 0; i < 4; i++) {
    disc = usual, disc.truncate = ends[i];
    checkDisc(disc, NULL);
  }
}

static void bootLines(void) {
  checkBoot("BOOT=cdrom:SCES_021.04;1", "SCES_021.04");
  checkBoot("TCB = 4\nboot = CDROM:\\\\slus_012.34;1\n", "SLUS_012.34");
  checkBoot("BOOT = cdrom:\\EXE\\SCUS_946.06;1", "SCUS_946.06");
  checkBoot("BOOT = cdrom:/EXE/SCUS-94606 arg", "SCUS_946.06");
  checkBoot("BOOT = cdrom:\\slusp-01234;1", "SLUS_012.34");
  checkBoot("BOOT = cdrom:\\SLUS_00.220;1", "SLUS_002.20"); // Battle Arena Toshinden 2
  checkBoot("BOOT = cdrom:\\SLPS_000.0", NULL);
  checkBoot("BOOT = cdrom:\\SLPS_000.012;1", NULL);
  checkBoot("BOOT = cdrom:\\SLP_000.01;1", NULL);
  checkBoot("BOOT = cdrom:\\MAIN.EXE;1", NULL);
  checkBoot("BOOT = \n", NULL);
  checkBoot("BOOT", NULL);
  checkBoot("BOOT2 = cdrom0:\\SLUS_212.69;1", NULL);
  checkBoot("XBOOT = cdrom:\\SCUS_944.26;1", NULL);
  checkBoot("", NULL);
  char full[2049];
  memset(full, 'x', 2048);
  full[2048] = '\0';
  checkBoot(full, NULL);
  memcpy(full + 2048 - 28, "\nBOOT = cdrom:\\SCUS_944.26;1", 28);
  checkBoot(full, "SCUS_944.26"); // Ends with the sector
}

int main(void) {
  discImages();
  bootLines();
  puts("NHDDL PS1 tests passed");
  return 0;
}
