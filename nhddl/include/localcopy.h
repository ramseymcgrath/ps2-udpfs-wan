#ifndef _LOCALCOPY_H_
#define _LOCALCOPY_H_

#include "devices/devices.h"
#include <stddef.h>

// Returns true for local drives that scan ISO files.
int isLocalDrive(const struct DeviceMapEntry *device);

// Returns the first local drive in device order or NULL if none is available.
struct DeviceMapEntry *firstLocalDrive(void);

// Builds the local ISO path and returns zero on success.
int localCopyName(const char *server, const char *mountpoint, char *out, size_t len);

// Builds the server checksum path and returns zero on success.
int checksumPath(const char *server, char *out, size_t len);

// Refreshes the title name from its current ISO path.
void updateISOName(Target *target);

// Compares title IDs and normalized file names without regard to case.
int sameGame(const Target *a, const Target *b);

// Sets the index of every title and the total.
void numberTitles(TargetList *list);

// Links server titles to their copies on local drives and numbers the list.
// Both stay in the list because each copy has its own saves and settings.
void linkCopies(TargetList *list);

// Finds a title by its path without the mountpoint. Prefers the copy on device
// (or with device as its metadata device) and returns NULL if there is none.
Target *findTitle(TargetList *list, const char *path, const struct DeviceMapEntry *device);

// Returns the last complete chunk boundary or zero if the checkpoint is invalid.
uint64_t resumeOffset(int64_t partSize, const char *position, uint64_t total, unsigned chunk);

// Returns true if the digest matches the server checksum line.
int checksumMatches(const uint8_t digest[32], const char *line);

// Formats the transfer speed and estimated time remaining.
void formatCopyRate(char *out, size_t len, uint64_t bytes, uint64_t remaining, uint64_t elapsedMs);

#endif
