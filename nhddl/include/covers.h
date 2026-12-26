#ifndef _COVERS_H_
#define _COVERS_H_

// Reads a title's cover from the cover file ps2sync keeps on the HDD (see coverpack.h).
// Returns the PNG file, which the caller must free, or NULL if it isn't there.
// The file stays open for the next cover.
void *readPackedCover(const char *titleID, int *size);

// Closes the cover file. The next read looks for it again.
void closeCoverPack(void);

#endif
