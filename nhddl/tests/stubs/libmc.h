#pragma once
#define MC_WAIT 0
#define MC_TYPE_PSX 1
#define MC_TYPE_PS2 2
#define MC_TYPE_XMC 1
int mcInit(int type);
int mcGetInfo(int port, int slot, int *type, int *space, int *format);
int mcSync(int mode, int *cmd, int *result);
