#ifndef _DISCID_H_
#define _DISCID_H_

// Length of an ID like SCUS_944.26 with its terminator
#define DISC_ID_SIZE 12

// Reads the ID of the PS1 disc in a .VCD, the format POPS uses. Returns 0 if successful
int getPOPSDiscID(const char *path, char id[DISC_ID_SIZE]);

#endif
