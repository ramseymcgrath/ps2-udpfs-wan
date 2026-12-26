#ifndef RESET_H
#define RESET_H

#include <tamtypes.h>
#include <sifdma.h>

// RESET button trap. g_poff_armed is set while a game runs.
// g_poff_ksp is the stack pointer the SifSetDma hook sees when a thread calls
// SifSetDma. Calling SifSetDma(NULL, 0) once records it.
extern u32 g_poff_armed;
extern u32 g_poff_ksp;

// The kernel's own syscall handlers
extern int (*Old_SifSetReg)(u32 register_num, int register_value);
extern u32 (*Old_SifSetDma)(SifDmaTransfer_t *sdd, s32 len);

int Reset_Iop(const char *arg, int mode, int stop_sif0);

// Called when the RESET button is tapped in game. Never returns
void Reset_To_OSD(void) __attribute__((noreturn));

// Undo our changes to the kernel for Reset_To_OSD. The first is called before
// SIF is used, the second once the IOP reset has been requested.
void Reset_Restore_Syscalls(void);
void Reset_Restore_Kernel(void);

#endif
