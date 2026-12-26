#ifndef _UI_STARTUP_H_
#define _UI_STARTUP_H_

#include "ui/graphics.h"

// The screen NHDDL and ps2sync show while they start: the skyline with a few lines of text under it

#define STARTUP_PROBLEMS 4
#define STARTUP_HINTS 3

typedef struct {
  char left[64], right[112]; // Versions, in the top corners
  char status[64];           // What is going on
  uint64_t statusColor;
  char detail[256]; // Smaller print under it. Can have more than one line
  uint64_t detailColor;
  int done, total; // Shows a progress bar if total isn't 0
  struct {
    char text[96];
    uint64_t color;
  } problems[STARTUP_PROBLEMS]; // Shown over the skyline
  int problemCount;
  struct {
    IconType icon;
    const char *label;
  } hints[STARTUP_HINTS]; // Buttons to press, under one line of detail
  int hintCount;
} StartupScreen;

// Starts drawing in a thread of its own, so the screen keeps moving whenever the main thread waits.
// The first frame has the barcode for gameID, unless that is NULL. Returns 0 if successful
int startStartup(const char *gameID);

// Changes what the screen shows from the next frame on. Never waits
void showStartup(const StartupScreen *screen);

// Stops drawing. The last frame stays on the screen
void stopStartup(void);

// Draws one frame without showing it
void drawStartup(const StartupScreen *screen);

#endif
