#ifndef IOPMGR_H
#define IOPMGR_H


void services_start(void);
void services_exit(void);

void New_Reset_Iop(const char *arg, int arglen);
void New_Reset_Iop2(const char *arg, int arglen, int eeload);

void Install_Kernel_Hooks(void);

// Called from asm.S when the RESET button is tapped in game. Never returns
void Reset_To_OSD(void) __attribute__((noreturn));


#endif
