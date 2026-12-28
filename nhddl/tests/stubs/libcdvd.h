#pragma once
// Only what options.c needs to compile. The tests don't call it
typedef struct {
  unsigned char stat, second, minute, hour, pad, day, month, year;
} sceCdCLOCK;
enum { SCECdINoD, SCECdEXIT };
#define btoi(b) (((b) / 16) * 10 + ((b) % 16))
int sceCdInit(int mode);
int sceCdReadClock(sceCdCLOCK *clock);
