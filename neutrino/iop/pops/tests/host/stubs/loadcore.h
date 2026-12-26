#ifndef HOST_LOADCORE_H
#define HOST_LOADCORE_H

#include <irx.h>

#define MODULE_RESIDENT_END    0
#define MODULE_NO_RESIDENT_END 1

int RegisterLibraryEntries(struct irx_export_table *exports);
int ReleaseLibraryEntries(struct irx_export_table *exports);

#endif
