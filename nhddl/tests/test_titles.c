// The title ID cache and the last title file are on a device others can write
// The PS2 SDK headers bring these in
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/devices/iso.c"
#include "../src/options.c"
#include <assert.h>

#define CACHE "mass0:/nhddl/cache.bin"
#define LAST "mass0:/nhddl/lastTitle.bin"

struct DeviceMapEntry deviceModeMap[MAX_DEVICES] = {{.mountpoint = "mass0:", .mode = MODE_ATA}};

static void writeCache(const char *magic, int total, size_t pathLength, int entries) {
  CacheMetadata meta = {.version = CACHE_VERSION, .total = total};
  memcpy(meta.magic, magic, sizeof(meta.magic));
  FILE *f = fopen(CACHE, "wb");
  assert(f && fwrite(&meta, sizeof(meta), 1, f) == 1);
  for (int i = 0; i < entries; i++) {
    CacheEntryHeader header = {.pathLength = pathLength};
    memcpy(header.titleID, "SLUS_209.46X", sizeof(header.titleID)); // unterminated
    assert(fwrite(&header, sizeof(header), 1, f) == 1);
    for (size_t n = 0; n < pathLength; n++)
      fputc(n + 1 < pathLength ? 'a' : '\0', f);
  }
  assert(!fclose(f));
}

// Returns the number of entries read, or the error
static int load(void) {
  TitleIDCache *cache = calloc(1, sizeof(*cache));
  int res = loadTitleIDCache(cache, &deviceModeMap[0]);
  if (res) {
    free(cache);
    return res;
  }
  for (int i = 0; i < cache->total; i++)
    assert(!strcmp(cache->entries[i].titleID, "SLUS_209.46"));
  res = cache->total;
  freeTitleCache(cache);
  return res;
}

static void writeLast(uint32_t timestamp, size_t length) {
  FILE *f = fopen(LAST, "wb");
  assert(f && fwrite(&timestamp, sizeof(timestamp), 1, f) == 1);
  for (size_t i = 0; i < length; i++)
    fputc('a', f);
  assert(!fclose(f));
}

int main(void) {
  assert(!mkdir("mass0:", 0777) && !mkdir("mass0:/nhddl", 0777));

  writeCache("NIDC", 2, 10, 2);
  assert(load() == 2);
  writeCache("NIDX", 2, 10, 2);
  assert(load() == -EINVAL);
  writeCache("NIDC", -1, 10, 2);
  assert(load() == -EINVAL);
  writeCache("NIDC", CACHE_MAX_ENTRIES + 1, 10, 2);
  assert(load() == -EINVAL);
  // More entries than the header counts
  writeCache("NIDC", 1, 10, 3);
  assert(load() == 1);
  writeCache("NIDC", 3, PATH_MAX, 1);
  assert(load() == 1);
  writeCache("NIDC", 3, PATH_MAX + 1, 1);
  assert(load() == 0);
  writeCache("NIDC", 3, 4 * PATH_MAX, 1);
  assert(load() == 0);

  // The buffer is exactly the size the caller allocates
  char *path = calloc(1, PATH_MAX + 1);
  struct DeviceMapEntry *device = NULL;
  writeLast(1, 4 * PATH_MAX);
  assert(!getLastLaunchedTitle(path, &device) && !device && !path[0]);
  writeLast(1, PATH_MAX + 1);
  assert(!getLastLaunchedTitle(path, &device) && device && strlen(path) == PATH_MAX);
  memset(path, 'b', PATH_MAX);
  writeLast(1, 3);
  assert(!getLastLaunchedTitle(path, &device) && !strcmp(path, "aaa"));
  free(path);

  // Lines without a name are skipped
  FILE *f = fopen("options.yaml", "wb");
  assert(f && fputs(": x\n  : y\nqb:\n:\n", f) >= 0 && !fclose(f));
  ArgumentList *list = calloc(1, sizeof(*list));
  assert(!loadArgumentList(list, NULL, "options.yaml"));
  assert(list->total == 1 && !strcmp(list->first->arg, "qb") && !*list->first->value);
  freeArgumentList(list);
  return 0;
}
