#include "plays.h"
#include <stdlib.h>
#include <string.h>

static unsigned char upperAscii(unsigned char c) {
  return (c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c;
}

static int isDigit(char c) {
  return c >= '0' && c <= '9';
}

static int validId(const char *id, size_t len) {
  if (len == 1 && id[0] == '-')
    return 1;
  if (len != 11 || id[4] != '_' || id[8] != '.')
    return 0;
  for (int i = 0; i < 4; i++) {
    unsigned char c = upperAscii(id[i]);
    if (c < 'A' || c > 'Z')
      return 0;
  }
  return isDigit(id[5]) && isDigit(id[6]) && isDigit(id[7]) && isDigit(id[9]) && isDigit(id[10]);
}

static const char *readNumber(const char *start, uint32_t *number) {
  if (!isDigit(*start))
    return NULL;
  uint32_t value = 0;
  do {
    unsigned digit = *start++ - '0';
    if (value > (UINT32_MAX - digit) / 10)
      return NULL;
    value = value * 10 + digit;
  } while (isDigit(*start));
  if (*start != ' ')
    return NULL;
  *number = value;
  return start + 1;
}

PlayEntry *readPlays(FILE *file) {
  PlayEntry *entries = NULL;
  PlayEntry **tail = &entries;
  // Allow room for the fields and the longest path supported by UDPFS.
  char line[512];
  while (fgets(line, sizeof(line), file)) {
    size_t len = strlen(line);
    if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
      // Discard the rest of an oversized line before reading the next record.
      while (fgets(line, sizeof(line), file) && !strchr(line, '\n')) {
      }
      continue;
    }
    if (len && line[len - 1] == '\n')
      line[--len] = '\0';
    if (len && line[len - 1] == '\r')
      line[--len] = '\0';

    const char *idEnd = strchr(line, ' ');
    if (!idEnd || !validId(line, idEnd - line))
      continue;
    uint32_t lastPlayed, seconds;
    const char *total = readNumber(idEnd + 1, &lastPlayed);
    const char *path = total ? readNumber(total, &seconds) : NULL;
    if (!path || !*path || *path == '/')
      continue;

    size_t pathSize = strlen(path) + 1;
    PlayEntry *entry = malloc(sizeof(*entry) + pathSize);
    if (!entry) {
      freePlays(entries);
      return NULL;
    }
    entry->next = NULL;
    entry->lastPlayed = lastPlayed;
    entry->seconds = seconds;
    memcpy(entry->id, line, idEnd - line);
    entry->id[idEnd - line] = '\0';
    memcpy(entry->path, path, pathSize);
    *tail = entry;
    tail = &entry->next;
  }
  if (ferror(file)) {
    freePlays(entries);
    return NULL;
  }
  return entries;
}

void freePlays(PlayEntry *entries) {
  while (entries) {
    PlayEntry *next = entries->next;
    free(entries);
    entries = next;
  }
}

static int equalIgnoreCase(const char *a, const char *b) {
  while (*a && upperAscii(*a) == upperAscii(*b)) {
    a++;
    b++;
  }
  return *a == *b;
}

const PlayEntry *findPlay(const PlayEntry *entries, const char *path, const char *id) {
  const PlayEntry *fallback = NULL;
  for (const PlayEntry *entry = entries; entry; entry = entry->next) {
    if (path && equalIgnoreCase(path, entry->path))
      return entry;
    if (!fallback && id && entry->id[0] != '-' && equalIgnoreCase(id, entry->id))
      fallback = entry;
  }
  return fallback;
}

int playHeights(const PlayEntry *entries, uint8_t *heights, int max) {
  uint32_t most = 0;
  for (const PlayEntry *entry = entries; entry; entry = entry->next)
    if (entry->seconds > most)
      most = entry->seconds;

  int count = 0;
  for (const PlayEntry *entry = entries; entry && count < max; entry = entry->next) {
    if (!entry->seconds)
      continue;
    int height = PLAY_HEIGHT_MIN;
    while (height < 255 && (uint64_t)height * height * most < (uint64_t)entry->seconds * 255 * 255)
      height++;
    heights[count++] = height;
  }
  return count;
}

void formatPlayTime(char out[PLAY_TIME_LEN], uint32_t seconds) {
  unsigned long minutes = seconds / 60;
  if (minutes >= 60)
    snprintf(out, PLAY_TIME_LEN, "%luh %lum", minutes / 60, minutes % 60);
  else if (minutes > 0)
    snprintf(out, PLAY_TIME_LEN, "%lum", minutes);
  else
    snprintf(out, PLAY_TIME_LEN, "<1m");
}

static int isLeapYear(unsigned year) {
  return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

void formatPlayDate(char out[PLAY_DATE_LEN], uint32_t timestamp) {
  static const unsigned monthDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  unsigned days = timestamp / 86400;
  unsigned year = 1970;
  while (days >= 365u + isLeapYear(year)) {
    days -= 365u + isLeapYear(year);
    year++;
  }
  unsigned month = 0;
  while (month < 11) {
    unsigned length = monthDays[month] + (month == 1 && isLeapYear(year));
    if (days < length)
      break;
    days -= length;
    month++;
  }
  snprintf(out, PLAY_DATE_LEN, "%04u-%02u-%02u", year, month + 1, days + 1);
}
