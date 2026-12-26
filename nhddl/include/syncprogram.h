#ifndef _SYNCPROGRAM_H_
#define _SYNCPROGRAM_H_

// ps2sync runs from the PS2's system partition when the console starts and never replaces itself there.
// If the last sync brought a new version, asks to install it.
// Returns the path of the new version if it can start now and come back to NHDDL, or NULL.
const char *updateSyncProgram(void);

#endif
