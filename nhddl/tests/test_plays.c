#include "plays.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static PlayEntry *parseSummary(const char *summary) {
  FILE *file = tmpfile();
  assert(file);
  assert(fputs(summary, file) >= 0);
  rewind(file);
  PlayEntry *entries = readPlays(file);
  fclose(file);
  return entries;
}

static void testParsing(void) {
  PlayEntry *entries = parseSummary("SLUS_214.47 1765555555 3600 DVD/SLUS_214.47.Game.iso\n"
                                    "- 1765500000 42 CD/Other Game.iso\n");
  assert(entries);
  assert(strcmp(entries->id, "SLUS_214.47") == 0);
  assert(entries->lastPlayed == 1765555555u && entries->seconds == 3600);
  assert(strcmp(entries->path, "DVD/SLUS_214.47.Game.iso") == 0);
  PlayEntry *second = entries->next;
  assert(second && !second->next);
  assert(strcmp(second->id, "-") == 0);
  assert(second->lastPlayed == 1765500000u && second->seconds == 42);
  assert(strcmp(second->path, "CD/Other Game.iso") == 0);
  assert(findPlay(entries, "cd/other game.iso", "SLUS_214.47") == second);
  assert(findPlay(entries, "DVD/Renamed.iso", "slus_214.47") == entries);
  assert(!findPlay(entries, "DVD/Unknown.iso", "SLUS_000.00"));
  assert(!findPlay(entries, "DVD/Unknown.iso", "-"));
  freePlays(entries);
}

static void testMalformedLines(void) {
  PlayEntry *entries = parseSummary("\r\n"
                                    "garbage\n"
                                    "invalid 1 1 path.iso\n"
                                    "-  1 1 path.iso\n"
                                    "- invalid 1 path.iso\n"
                                    "- -1 1 path.iso\n"
                                    "- 4294967296 1 path.iso\n"
                                    "- 1 4294967296 path.iso\n"
                                    "- 1 2seconds path.iso\n"
                                    "- 1\t2 path.iso\n"
                                    "- 1 2 \n"
                                    "- 1 2 /absolute.iso\n"
                                    "- 4294967295 0 DVD/A Game.iso\r\n"
                                    "- 1 4294967295 DVD/B Game.iso");
  assert(entries && entries->next && !entries->next->next);
  assert(strcmp(entries->path, "DVD/A Game.iso") == 0);
  assert(entries->lastPlayed == UINT32_MAX && entries->seconds == 0);
  assert(strcmp(entries->next->path, "DVD/B Game.iso") == 0);
  assert(entries->next->seconds == UINT32_MAX);
  freePlays(entries);
  assert(!parseSummary(""));
}

static void testOversizedLine(void) {
  char summary[800];
  const char *prefix = "- 2 42 ";
  size_t prefixLen = strlen(prefix);
  memcpy(summary, prefix, prefixLen);
  memset(summary + prefixLen, 'x', 700 - prefixLen);
  strcpy(summary + 700, "\n- 1 60 DVD/Valid.iso\n");
  PlayEntry *entries = parseSummary(summary);
  assert(entries && !entries->next && strcmp(entries->path, "DVD/Valid.iso") == 0);
  freePlays(entries);
}

static void testLookupOrder(void) {
  PlayEntry *entries = parseSummary("SLUS_214.47 20 1 DVD/Latest.iso\n"
                                    "SLUS_214.47 10 2 DVD/Older.iso\n");
  assert(entries && entries->next);
  assert(findPlay(entries, "DVD/Older.iso", "SLUS_214.47") == entries->next);
  assert(findPlay(entries, "DVD/Renamed.iso", "SLUS_214.47") == entries);
  freePlays(entries);
}

static void testFormatting(void) {
  char time[PLAY_TIME_LEN], date[PLAY_DATE_LEN];
  formatPlayTime(time, 0);
  assert(strcmp(time, "<1m") == 0);
  formatPlayTime(time, 59);
  assert(strcmp(time, "<1m") == 0);
  formatPlayTime(time, 359);
  assert(strcmp(time, "5m") == 0);
  formatPlayTime(time, 3600);
  assert(strcmp(time, "1h 0m") == 0);
  formatPlayTime(time, 12 * 3600 + 34 * 60 + 59);
  assert(strcmp(time, "12h 34m") == 0);
  formatPlayTime(time, UINT32_MAX);
  assert(strcmp(time, "1193046h 28m") == 0);

  formatPlayDate(date, 0);
  assert(strcmp(date, "1970-01-01") == 0);
  formatPlayDate(date, 1709251199u);
  assert(strcmp(date, "2024-02-29") == 0);
  formatPlayDate(date, 1709251200u);
  assert(strcmp(date, "2024-03-01") == 0);
  formatPlayDate(date, 4107542400u);
  assert(strcmp(date, "2100-03-01") == 0);
  formatPlayDate(date, UINT32_MAX);
  assert(strcmp(date, "2106-02-07") == 0);
}

static void testHeights(void) {
  uint8_t heights[4];
  PlayEntry *entries = parseSummary("- 40 900 DVD/Quarter.iso\n"
                                    "- 30 3600 DVD/Most.iso\n"
                                    "- 20 0 DVD/Opened.iso\n"
                                    "- 10 1 DVD/Second.iso\n");
  assert(playHeights(entries, heights, 4) == 3);
  assert(heights[0] == 128); // A quarter of the time is half as tall
  assert(heights[1] == 255);
  assert(heights[2] == PLAY_HEIGHT_MIN);
  assert(playHeights(entries, heights, 1) == 1);
  assert(heights[0] == 128); // Still measured against the most played game
  freePlays(entries);

  entries = parseSummary("- 1 4294967295 DVD/Long.iso\n");
  assert(playHeights(entries, heights, 4) == 1 && heights[0] == 255);
  freePlays(entries);
  entries = parseSummary("- 1 0 DVD/Opened.iso\n");
  assert(playHeights(entries, heights, 4) == 0);
  freePlays(entries);
  assert(playHeights(NULL, heights, 4) == 0);
}

int main(void) {
  testParsing();
  testMalformedLines();
  testOversizedLine();
  testLookupOrder();
  testFormatting();
  testHeights();
  puts("Play history tests passed");
  return 0;
}
