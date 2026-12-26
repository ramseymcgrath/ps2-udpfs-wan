#ifndef _UI_COPY_H_
#define _UI_COPY_H_

#include "cardsync.h"
#include "localcopy.h"

// Copies a server game and returns true if the copy was added to the list.
int copyGame(TargetList *list, Target *target, struct DeviceMapEntry *drive);

// Confirms deletion of a local copy and returns true if it was freed and removed from the list.
int deleteGame(TargetList *list, Target *target);

// File helpers shared with the memory card sync
#define COPY_CHUNK (1024 * 1024)
#define CREATE_FILE (FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC)
uint64_t nowMs(void);
// Read or write size bytes and return zero on success.
int readAll(int fd, unsigned char *buf, int size);
int writeAll(int fd, unsigned char *buf, int size);
int exists(const char *path);
// Creates the folder of the file at path. Its parent must exist.
void makeFolder(char *path);

// Draws one frame and returns true if Triangle is pressed.
int copyProgress(Target *target, const char *phase, uint64_t done, uint64_t total, const char *rate);

// Shows a message (confirm 0) or asks before a deletion (1), a save (2) or an installation (3). Returns true for Cross.
int copyPrompt(Target *target, const char *message, int confirm);

// Asks which memory card to keep. Returns CARD_DOWNLOAD for the server's,
// CARD_UPLOAD for the one on this PS2 or CARD_KEEP to decide later.
CardAction cardPrompt(Target *target, const char *message);

#endif
