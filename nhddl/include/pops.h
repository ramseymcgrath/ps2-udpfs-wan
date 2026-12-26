#ifndef _POPS_H_
#define _POPS_H_

#include "devices/devices.h"
#include "target.h"
#include <stdint.h>

// PS1 titles in POPS, Sony's PS1 emulator, started by POPStarter. Its drivers
// on a memory card make the UDPFS server the USB drive POPStarter expects

// User memory NHDDL is linked into. Matches gram in linkfile
#define USER_MEMORY_START 0x100000
#define USER_MEMORY_SIZE 0xF00000
// Free memory above it. Holds POPStarter's image until NHDDL's memory can be replaced
#define PROGRAM_BUFFER ((uint8_t *)0x1000000)

// The kernel passes at most 256 bytes of arguments
#define MAX_ARGUMENT_BYTES 256

// POPStarter's image and argument, ready to start
typedef struct {
  uint32_t entry;                   // Entry point
  uint32_t size;                    // Image size from USER_MEMORY_START
  char elfPath[MAX_ARGUMENT_BYTES]; // Path the program gets as its own, its only argument
} ProgramLaunch;

// Returns the UDPFS device if it has POPS/POPSTARTER.ELF, or NULL
struct DeviceMapEntry *findPOPS(void);

// Adds a title for each .VCD in the device's POPS folder and sets the list's indexes.
// Returns 0 if successful, non-zero if there are none
int findPOPSTitles(TargetList *result, struct DeviceMapEntry *device);

// Copies the drivers in POPS/POPSTARTER to the first formatted PS2 memory card if it doesn't have them,
// and writes what the network driver needs to connect: the console's address in the form
// udpfsGetAddressSpec returns, the server's address and the key. server and key can be empty.
// Returns 0 if successful, non-zero after telling the user why the title can't be started
int preparePOPSCard(Target *target, const char *address, const char *server, const char *key);

// Reads POPStarter for the target into buffer (USER_MEMORY_SIZE bytes) and fills in launch.
// Returns NULL if successful, or a message to show to the user
const char *loadPOPS(ProgramLaunch *launch, Target *target, uint8_t *buffer);

#endif
