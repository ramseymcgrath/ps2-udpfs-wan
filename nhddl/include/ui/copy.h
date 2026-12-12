#ifndef _UI_COPY_H_
#define _UI_COPY_H_

#include "localcopy.h"

// Copies a server game and returns true if the entry switched to the local drive.
int copyGame(Target *target, struct DeviceMapEntry *drive);

// Confirms deletion and returns true if the entry switched back to the server.
int deleteGame(Target *target);

// Draws one frame and returns true if Triangle is pressed.
int copyProgress(Target *target, const char *phase, uint64_t done, uint64_t total, const char *rate);

// Shows a message or deletion prompt and returns true for Cross.
int copyPrompt(Target *target, const char *message, int confirm);

#endif
