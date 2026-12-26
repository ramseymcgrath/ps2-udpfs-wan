// Reads the ID of a PS1 disc from its image: SYSTEM.CNF names the program the
// console starts, and the program is named after the ID
#include "discid.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define DATA_SIZE 2048
#define RAW_SIZE 2352
// A PS1 disc has less than 80 minutes of 75 sectors a second
#define MAX_SECTORS (80 * 60 * 75)
// Sectors of the root folder to look for SYSTEM.CNF in
#define MAX_ROOT_SECTORS 8
// The disc in a .VCD starts after its table of contents
#define VCD_HEADER_SIZE (1024 * 1024)

typedef struct {
  int fd;
  int raw;                  // Sectors have headers
  uint8_t sector[RAW_SIZE]; // The last sector read
} Image;

static int readAt(int fd, uint32_t offset, void *data, uint32_t size) {
  if (lseek(fd, offset, SEEK_SET) != (off_t)offset)
    return -EIO;
  while (size > 0) {
    int res = read(fd, data, size);
    if (res <= 0)
      return -EIO;
    data = (uint8_t *)data + res;
    size -= res;
  }
  return 0;
}

// Returns the sector's 2048 bytes of data or NULL
static const uint8_t *readSector(Image *image, uint32_t lba) {
  static const uint8_t sync[12] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  int size = image->raw ? RAW_SIZE : DATA_SIZE;
  if (lba >= MAX_SECTORS || readAt(image->fd, VCD_HEADER_SIZE + lba * size, image->sector, size))
    return NULL;
  if (!image->raw)
    return image->sector;
  // The byte after the sync pattern and the address is the mode
  if (memcmp(image->sector, sync, sizeof(sync)) || (image->sector[15] != 1 && image->sector[15] != 2))
    return NULL;
  return image->sector + (image->sector[15] == 1 ? 16 : 24);
}

static uint32_t number(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// Returns the sector with the volume descriptor or NULL
static const uint8_t *readDescriptor(Image *image) {
  for (image->raw = 1; image->raw >= 0; image->raw--) {
    const uint8_t *data = readSector(image, 16);
    if (data && !memcmp(data, "\1CD001", 6))
      return data;
  }
  return NULL;
}

// Finds SYSTEM.CNF in the disc's root folder. Returns 0 if successful
static int findSystemCnf(Image *image, uint32_t *lba, uint32_t *size) {
  static const char name[] = "SYSTEM.CNF";
  const uint8_t *data = readDescriptor(image);
  if (!data)
    return -EINVAL;
  uint32_t root = number(data + 156 + 2), sectors = number(data + 156 + 10) / DATA_SIZE;
  for (uint32_t i = 0; i < sectors && i < MAX_ROOT_SECTORS; i++) {
    // root + i can't wrap: readSector refuses a root that is that large
    if (!(data = readSector(image, root + i)))
      return -EIO;
    // A record is 33 bytes, with its whole length first and the name's length last, then the name
    for (int pos = 0; pos + 33 <= DATA_SIZE && data[pos] >= 33 && pos + data[pos] <= DATA_SIZE; pos += data[pos]) {
      const uint8_t *record = data + pos;
      int length = record[32], isFolder = record[25] & 2;
      if (isFolder || length > record[0] - 33 || length < (int)strlen(name) || strncasecmp((const char *)record + 33, name, strlen(name)) ||
          (length > (int)strlen(name) && record[33 + strlen(name)] != ';'))
        continue;
      *lba = number(record + 2);
      *size = number(record + 10);
      return 0;
    }
  }
  return -ENOENT;
}

// Writes the ID in a program's name, like SCUS_944.26. Returns 0 if the name is one
static int formatID(const char *name, char id[DISC_ID_SIZE]) {
  char letters[5] = "", digits[6] = "";
  int n = 0;
  for (; n < 4 && isalpha((unsigned char)*name); name++)
    letters[n++] = toupper((unsigned char)*name);
  if (n == 4 && toupper((unsigned char)*name) == 'P') // Some demos have a fifth letter
    name++;
  if (*name == '_' || *name == '-')
    name++;
  int total = 0;
  for (; total < 5 && (isdigit((unsigned char)*name) || ((total == 2 || total == 3) && *name == '.')); name++)
    if (*name != '.')
      digits[total++] = *name;
  if (n < 4 || total < 5 || isalnum((unsigned char)*name))
    return -EINVAL;
  snprintf(id, DISC_ID_SIZE, "%s_%.3s.%s", letters, digits, digits + 3);
  return 0;
}

// Finds the BOOT line in SYSTEM.CNF and the ID in it. Returns 0 if successful
static int parseBoot(char *text, char id[DISC_ID_SIZE]) {
  char *state;
  for (char *line = strtok_r(text, "\r\n", &state); line; line = strtok_r(NULL, "\r\n", &state)) {
    line += strspn(line, " \t");
    if (strncasecmp(line, "BOOT", 4))
      continue;
    line += 4;
    line += strspn(line, " \t");
    if (*line != '=')
      continue;
    line++;
    line += strspn(line, " \t");
    line[strcspn(line, "; \t")] = '\0';
    // The program can be in a folder
    for (char *p = line; *p; p++)
      if (*p == '\\' || *p == '/' || *p == ':')
        line = p + 1;
    return formatID(line, id);
  }
  return -ENOENT;
}

int getPOPSDiscID(const char *path, char id[DISC_ID_SIZE]) {
  Image image = {.fd = open(path, O_RDONLY)};
  if (image.fd < 0)
    return -ENOENT;
  uint32_t lba, size;
  const uint8_t *data;
  int res = findSystemCnf(&image, &lba, &size);
  if (!res && (data = readSector(&image, lba))) {
    char text[DATA_SIZE + 1];
    if (size > DATA_SIZE)
      size = DATA_SIZE;
    memcpy(text, data, size);
    text[size] = '\0';
    res = parseBoot(text, id);
  } else {
    res = -EIO;
  }
  close(image.fd);
  return res;
}

