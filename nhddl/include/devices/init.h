#ifndef _DEVICES_INIT_H_
#define _DEVICES_INIT_H_

#include "common.h"

// Initializes IOP modules
int initModules(ModeType modeType);

// Loads the drivers for hdd0: and pfs1:, the PS2 partitions of the internal drive, next to those for its exFAT
// partition. Returns 0 if successful
int initPartitions(void);

// Makes fileXio read and write files in 64 KiB pieces, or in 16 KiB pieces if IOP memory is short. Must be called
// after loading the drivers, which need that memory first. Returns 0 if successful
int initFileBuffer(void);

#endif
