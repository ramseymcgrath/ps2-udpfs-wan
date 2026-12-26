// Lists PS1 titles for POPS and gets POPStarter ready to run them from the UDPFS server
#define NEWLIB_PORT_AWARE
#include "pops.h"
#include "common.h"
#include "dprintf.h"
#include "ui/copy.h"
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <fileXio_rpc.h>
#include <io_common.h>
#include <libmc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Paths relative to the device mountpoint
static const char popsFolder[] = "/POPS";
static const char popstarterELF[] = "/POPS/POPSTARTER.ELF";

#define MAX_DRIVER_SIZE (256 * 1024)
#define CARD_FILES 2
// The driver reads settings shorter than this
#define SETTINGS_SIZE 240
// End of the console's memory
#define MEMORY_END 0x2000000

// The drivers POPStarter loads from the memory card. usbd.irx is udpfs_pops.irx
static const struct {
  const char *server;
  const char *card;
} cardFiles[CARD_FILES] = {
    {"/POPS/POPSTARTER/usbd.irx", "/POPSTARTER/usbd.irx"},
    {"/POPS/POPSTARTER/usbhdfsd.irx", "/POPSTARTER/usbhdfsd.irx"},
};
// Matches CARD_CONFIG in udpfs_pops
static const char settingsFile[] = "/POPSTARTER/UDPFS.CFG";

struct DeviceMapEntry *findPOPS(void) {
  char path[PATH_MAX + 1];
  for (int i = 0; i < MAX_DEVICES && deviceModeMap[i].mountpoint; i++) {
    if (deviceModeMap[i].mode != MODE_UDPFS)
      continue;
    snprintf(path, sizeof(path), "%s%s", deviceModeMap[i].mountpoint, popstarterELF);
    if (!tryFile(path))
      return &deviceModeMap[i];
  }
  return NULL;
}

int findPOPSTitles(TargetList *result, struct DeviceMapEntry *device) {
  char path[PATH_MAX + 1];
  snprintf(path, sizeof(path), "%s%s", device->mountpoint, popsFolder);
  DIR *directory = opendir(path);
  if (directory == NULL)
    return -ENOENT;

  struct dirent *entry;
  while ((entry = readdir(directory)) != NULL) {
    // POPStarter only opens an uppercase .VCD
    int length = strlen(entry->d_name) - 4;
    if ((entry->d_type == DT_DIR) || (entry->d_name[0] == '.') || (length <= 0) || strcmp(entry->d_name + length, ".VCD"))
      continue;

    snprintf(path, sizeof(path), "%s%s/%s", device->mountpoint, popsFolder, entry->d_name);
    Target *title = calloc(1, sizeof(Target));
    title->type = TARGET_POPS;
    title->fullPath = strdup(path);
    title->name = strndup(entry->d_name, length);
    title->id = strdup(title->name); // Names the cover art and POPStarter's game argument
    title->device = device;

    result->total++;
    if (result->first == NULL) {
      result->first = title;
      result->last = title;
    } else {
      insertIntoTargetList(result, title);
    }
  }
  closedir(directory);

  int idx = 0;
  for (Target *title = result->first; title; title = title->next)
    title->idx = idx++;
  return result->total ? 0 : -ENOENT;
}

// Returns the slot of the first formatted PS2 memory card. Without one, returns -EINVAL if there is
// an unformatted PS2 card, -ENOTSUP if there is a PS1 card and -ENODEV if there is no card
static int findCard(void) {
  int res = -ENODEV;
  mcInit(MC_TYPE_XMC);
  for (int port = 0; port < 2; port++) {
    int type = 0, space = 0, format = 0, result = 0;
    if (mcGetInfo(port, 0, &type, &space, &format))
      continue;
    mcSync(MC_WAIT, NULL, &result);
    if (type == MC_TYPE_PSX && res == -ENODEV)
      res = -ENOTSUP;
    if (type != MC_TYPE_PS2)
      continue;
    if (result >= -1) // -1 for a card that wasn't there before
      return port;
    res = -EINVAL;
  }
  return res;
}

// Reads a file of up to size bytes and returns its length, or a negative number.
// Reads to the end because the memory card driver has no 64-bit seek
static int readFile(const char *path, uint8_t *data, int size) {
  int fd = fileXioOpen(path, FIO_O_RDONLY);
  if (fd < 0)
    return -ENOENT;
  int length = 0, res = 0;
  while (length < size && (res = fileXioRead(fd, data + length, size - length)) > 0)
    length += res;
  fileXioClose(fd);
  return res < 0 ? -EIO : length;
}

// Writes the file and reads it back into check, which has room for a longer one. Returns 0 if successful
static int writeFile(char *path, uint8_t *data, int size, uint8_t *check) {
  makeFolder(path);
  int fd = fileXioOpen(path, CREATE_FILE, 0666);
  if (fd < 0)
    return -EIO;
  int res = writeAll(fd, data, size);
  if (fileXioClose(fd) < 0 || res)
    return -EIO;
  return readFile(path, check, size + 1) == size && !memcmp(data, check, size) ? 0 : -EIO;
}

// Writes the driver's settings: arguments as Neutrino's modules take them.
// Returns the length or a negative number without an address
static int formatSettings(char *text, int size, const char *address, const char *server, const char *key) {
  char ip[16] = "", mask[16] = "", gateway[16] = "";
  const char *field;
  if (sscanf(address, "%15[0-9.]", ip) != 1 || !strcmp(ip, "0.0.0.0"))
    return -EINVAL;
  if ((field = strstr(address, ",mask=")))
    sscanf(field + 6, "%15[0-9.]", mask);
  if ((field = strstr(address, ",gw=")))
    sscanf(field + 4, "%15[0-9.]", gateway);
  int length = snprintf(text, size, "ip=%s", ip);
  if (mask[0] && gateway[0])
    length += snprintf(text + length, size - length, " mask=%s gw=%s", mask, gateway);
  if (server[0])
    length += snprintf(text + length, size - length, " server=%s", server);
  if (key[0])
    length += snprintf(text + length, size - length, " key=%s", key);
  return length + snprintf(text + length, size - length, "\n");
}

int preparePOPSCard(Target *target, const char *address, const char *server, const char *key) {
  static const char writeError[] = "Can't write to the memory card.\nCheck that it has 200 KB free.";
  const char *message = NULL;
  char path[PATH_MAX + 1], settings[SETTINGS_SIZE];
  int port = findCard();
  if (port < 0) {
    copyPrompt(target, port == -EINVAL    ? "The memory card isn't formatted.\nFormat it in the PS2's browser first."
                       : port == -ENOTSUP ? "That's a PS1 memory card.\nThis game needs a PS2 memory card in either slot."
                                          : "This game needs a PS2 memory card in either slot.\nPlug one in and try again.", 0);
    return port;
  }

  // One file from the server, and one from the card with room to see that it is longer
  uint8_t *data = malloc(2 * MAX_DRIVER_SIZE + 1);
  if (!data)
    message = "Not enough memory.";
  uint8_t *old = data + MAX_DRIVER_SIZE;
  int isAllowed = 0;
  // Look at every file before the first one is written
  for (int isWriting = 0; isWriting < 2 && !message; isWriting++) {
    for (int i = 0; i < CARD_FILES && !message; i++) {
      snprintf(path, sizeof(path), "%s%s", target->device->mountpoint, cardFiles[i].server);
      int size = readFile(path, data, MAX_DRIVER_SIZE);
      if (size <= 0 || size == MAX_DRIVER_SIZE) {
        snprintf(path, sizeof(path), "Can't read %s from the server.", cardFiles[i].server + 1);
        message = path;
        break;
      }
      snprintf(path, sizeof(path), "mc%d:%s", port, cardFiles[i].card);
      int length = readFile(path, old, size + 1);
      if (length == size && !memcmp(data, old, size))
        continue;
      if (isWriting) {
        if (writeFile(path, data, size, old))
          message = writeError;
      } else if (length >= 0 && !isAllowed) {
        if (!copyPrompt(target, "The memory card has other drivers for POPStarter.\nReplace them?", 2)) {
          free(data);
          return -ECANCELED;
        }
        isAllowed = 1;
      }
    }
  }

  // The address and the server can have changed since the last start
  if (!message) {
    int size = formatSettings(settings, sizeof(settings), address, server, key);
    snprintf(path, sizeof(path), "mc%d:%s", port, settingsFile);
    if (size < 0)
      message = "This PS2 has no network address yet.";
    else if ((readFile(path, old, size + 1) != size || memcmp(settings, old, size)) && writeFile(path, (uint8_t *)settings, size, old))
      message = writeError;
  }
  free(data);
  if (message)
    copyPrompt(target, message, 0);
  return message ? -EIO : 0;
}

// Reads exactly size bytes at offset. Returns 0 if successful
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

// Lays the ELF out in buffer as it will be in memory from USER_MEMORY_START.
// Memory past the image is zeroed when the program starts, which covers its .bss
static const char *readImage(int fd, ProgramLaunch *launch, uint8_t *buffer) {
  static const char readError[] = "Can't read %s.";
  static const char formatError[] = "%s is not a program this version can start.";
  Elf32_Ehdr header;
  if (readAt(fd, 0, &header, sizeof(header)))
    return readError;
  if (memcmp(header.e_ident, ELFMAG, SELFMAG) || (header.e_ident[EI_CLASS] != ELFCLASS32) || (header.e_ident[EI_DATA] != ELFDATA2LSB) ||
      (header.e_machine != EM_MIPS) || (header.e_phentsize != sizeof(Elf32_Phdr)))
    return formatError;

  memset(buffer, 0, USER_MEMORY_SIZE);
  launch->entry = header.e_entry;
  launch->size = 0;
  for (int i = 0; i < header.e_phnum; i++) {
    Elf32_Phdr segment;
    if (readAt(fd, header.e_phoff + i * sizeof(segment), &segment, sizeof(segment)))
      return readError;
    if ((segment.p_type != PT_LOAD) || !segment.p_memsz)
      continue;

    uint32_t offset = segment.p_vaddr - USER_MEMORY_START;
    if ((segment.p_vaddr < USER_MEMORY_START) || (offset > USER_MEMORY_SIZE) || (segment.p_filesz > USER_MEMORY_SIZE - offset) ||
        (segment.p_filesz > segment.p_memsz) || (segment.p_memsz > MEMORY_END - segment.p_vaddr))
      return formatError;
    if (readAt(fd, segment.p_offset, buffer + offset, segment.p_filesz))
      return readError;
    if (launch->size < offset + segment.p_filesz)
      launch->size = offset + segment.p_filesz;
  }

  if ((launch->entry < USER_MEMORY_START) || (launch->entry - USER_MEMORY_START >= launch->size) || (launch->entry & 3))
    return formatError;
  return NULL;
}

// Reads the program at path into buffer (USER_MEMORY_SIZE bytes) and fills in launch's entry and size.
// Returns NULL if successful, or a message to show to the user
static const char *loadProgram(ProgramLaunch *launch, const char *path, uint8_t *buffer) {
  static char message[80];
  const char *error = "Can't open %s.";
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    DPRINTF("ERROR: Failed to open %s: %d\n", path, errno);
  } else {
    error = readImage(fd, launch, buffer);
    close(fd);
  }
  if (!error)
    return NULL;
  snprintf(message, sizeof(message), error, strrchr(path, '/') + 1);
  return message;
}

const char *loadPOPS(ProgramLaunch *launch, Target *target, uint8_t *buffer) {
  // POPStarter takes the game from its own name. mass: is the server once its drivers have started
  if (snprintf(launch->elfPath, sizeof(launch->elfPath), "mass:/POPS/XX.%s.ELF", target->id) >= (int)sizeof(launch->elfPath))
    return "The game's name is too long.";

  char path[PATH_MAX + 1];
  snprintf(path, sizeof(path), "%s%s", target->device->mountpoint, popstarterELF);
  return loadProgram(launch, path, buffer);
}
