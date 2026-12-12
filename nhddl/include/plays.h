#ifndef _PLAYS_H_
#define _PLAYS_H_

#include <stdint.h>
#include <stdio.h>

#define PLAY_TIME_LEN 16
#define PLAY_DATE_LEN 11

typedef struct PlayEntry {
  struct PlayEntry *next;
  uint32_t lastPlayed;
  uint32_t seconds;
  char id[12];
  char path[];
} PlayEntry;

// Reads the summary in file order. Returns NULL if there are no valid entries or the read fails.
PlayEntry *readPlays(FILE *file);
void freePlays(PlayEntry *entries);

// A path match takes precedence over an ID match. The first matching ID is the most recent.
const PlayEntry *findPlay(const PlayEntry *entries, const char *path, const char *id);

void formatPlayTime(char out[PLAY_TIME_LEN], uint32_t seconds);
void formatPlayDate(char out[PLAY_DATE_LEN], uint32_t timestamp);

#endif
