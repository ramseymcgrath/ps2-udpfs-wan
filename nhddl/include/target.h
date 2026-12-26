#ifndef _TARGET_H_
#define _TARGET_H_

#include "common.h"
#include <stdint.h>

// Defined in devices.h
struct DeviceMapEntry;

// Console the title is for
typedef enum {
  TARGET_PS2 = 0, // Runs in Neutrino
  TARGET_POPS,    // PS1 title that runs in POPS
} TargetType;

// An entry in TargetList
typedef struct Target {
  uint16_t idx;           // Position in the title list
  TargetType type;        // PS2 unless set
  char *fullPath;         // Full path to ISO or .VCD
  char *name;             // Target name (extracted from file name)
  char *id;               // Title ID, or the name for POPS
  uint32_t lastPlayed;    // Last play in Unix seconds, or 0 if unavailable
  uint32_t playSeconds;   // Total recorded seconds, which can be 0 even after a play
  struct DeviceMapEntry *device; // Device entry
  // Server entry for a copy on a local drive, and the other way around.
  // NULL if the list has no other copy
  struct Target *otherCopy;

  struct Target *prev; // Previous target in the list
  struct Target *next; // Next target in the list
} Target;

// A linked list of launch candidates
typedef struct {
  int total;     // Total number of targets
  Target *first; // First target
  Target *last;  // Last target
} TargetList;

// Completely frees TargetList. Passed pointer will not be valid after this function executes
void freeTargetList(TargetList *result);

// Finds target with given index in the list and returns a pointer to it
Target *getTargetByIdx(TargetList *targets, int idx);

// Makes and returns a deep copy of src without the pointers to other targets.
Target *copyTarget(Target *src);

// Inserts title in the list while keeping the alphabetical order
void insertIntoTargetList(TargetList *result, Target *title);

// Completely frees Target and returns pointer to the next target in the list
Target *freeTarget(TargetList *targetList, Target *target);

#endif
