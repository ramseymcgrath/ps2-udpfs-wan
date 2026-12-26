#include "localcopy.h"
#include "sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int isLocalDrive(const struct DeviceMapEntry *device) {
  if (!device || device->scan != findISO)
    return 0;
  return device->mode == MODE_ATA || device->mode == MODE_USB || device->mode == MODE_MX4SIO || device->mode == MODE_ILINK;
}

struct DeviceMapEntry *firstLocalDrive(void) {
  for (int i = 0; i < MAX_DEVICES; i++)
    if (deviceModeMap[i].mountpoint && isLocalDrive(&deviceModeMap[i]))
      return &deviceModeMap[i];
  return NULL;
}

static const char *fileName(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

// Match the scanner's display name and config lookup after a device change.
void updateISOName(Target *target) {
  const char *name = fileName(target->fullPath);
  size_t len = strlen(name);
  if (len < 4 || strcasecmp(name + len - 4, ".iso"))
    return;
  char *copy = strdup(name);
  if (copy) {
    copy[len - 4] = '\0';
    free(target->name);
    target->name = copy;
  }
}

// Keep the name as a slice so matching doesn't allocate for each comparison.
static size_t nameLength(const char *name) {
  size_t n = strlen(name);
  if (n < 4 || strcasecmp(name + n - 4, ".iso"))
    return n;
  n -= 4;
  if (n >= 4) {
    const char *ext = name + n - 4;
    if (!strncasecmp(ext, ".chd", 4) || !strncasecmp(ext, ".zso", 4) || !strncasecmp(ext, ".cso", 4))
      n -= 4;
  }
  return n;
}

int localCopyName(const char *server, const char *mountpoint, char *out, size_t len) {
  const char *path = strchr(server, ':');
  path = path ? path + 1 : server;
  while (*path == '/')
    path++;
  const char *folder = !strncasecmp(path, "CD/", 3) ? "CD" : "DVD";
  const char *name = fileName(path);
  size_t size = nameLength(name);
  if (!size || size == strlen(name))
    return -1;
  int n = snprintf(out, len, "%s/%s/%.*s.iso", mountpoint, folder, (int)size, name);
  return n < 0 || (size_t)n >= len ? -1 : 0;
}

int checksumPath(const char *server, char *out, size_t len) {
  const char *path = strchr(server, ':');
  if (!path || path[1] != '/')
    return -1;
  int n = snprintf(out, len, "%.*s/.udpfs-sha256%s", (int)(path - server + 1), server, path + 1);
  return n < 0 || (size_t)n >= len ? -1 : 0;
}

int sameGame(const Target *a, const Target *b) {
  if (!a->id || !*a->id || !b->id || strcasecmp(a->id, b->id))
    return 0;
  const char *left = fileName(a->fullPath), *right = fileName(b->fullPath);
  size_t n = nameLength(left);
  return n && n == nameLength(right) && !strncasecmp(left, right, n);
}

void numberTitles(TargetList *list) {
  list->total = 0;
  for (Target *t = list->first; t; t = t->next)
    t->idx = list->total++;
}

void linkCopies(TargetList *list) {
  for (Target *server = list->first; server; server = server->next) {
    if (server->device->mode != MODE_UDPFS)
      continue;
    for (Target *local = list->first; local; local = local->next) {
      if (!isLocalDrive(local->device) || local->otherCopy || !sameGame(server, local))
        continue;
      local->otherCopy = server;
      server->otherCopy = local;
      break;
    }
  }
  numberTitles(list);
}

Target *findTitle(TargetList *list, const char *path, const struct DeviceMapEntry *device) {
  Target *found = NULL;
  for (Target *t = list->first; t; t = t->next) {
    int mountpointLen = getRelativePathIdx(t->fullPath);
    if (strcmp(path, &t->fullPath[mountpointLen < 0 ? 0 : mountpointLen]))
      continue;
    if (t->device == device || t->device->metadev == device)
      return t;
    if (!found)
      found = t;
  }
  return found;
}

uint64_t resumeOffset(int64_t partSize, const char *position, uint64_t total, unsigned chunk) {
  if (partSize < 0 || (uint64_t)partSize != total || !position || !chunk)
    return 0;
  uint64_t offset = 0;
  while (*position >= '0' && *position <= '9') {
    unsigned digit = *position++ - '0';
    if (digit > total || offset > (total - digit) / 10)
      return 0;
    offset = offset * 10 + digit;
  }
  if (*position && strcmp(position, "\n"))
    return 0;
  return offset - offset % chunk;
}

int checksumMatches(const uint8_t digest[32], const char *line) {
  char hex[65];
  sha256_hex(digest, hex);
  return strlen(line) == 65 && line[64] == '\n' && !memcmp(hex, line, 64);
}

void formatCopyRate(char *out, size_t len, uint64_t bytes, uint64_t remaining, uint64_t elapsedMs) {
  if (!bytes || !elapsedMs) {
    out[0] = '\0';
    return;
  }
  uint64_t rate = bytes * 1000 / elapsedMs;
  if (!rate)
    rate = 1;
  uint64_t seconds = (remaining + rate - 1) / rate;
  unsigned unit = rate >= 1048576 ? 1048576 : 1024;
  unsigned tenths = (rate * 10 + unit / 2) / unit;
  snprintf(out, len, "%u.%u %s/s, %llu:%02u left", tenths / 10, tenths % 10, unit == 1024 ? "KB" : "MB",
           (unsigned long long)(seconds / 60), (unsigned)(seconds % 60));
}
