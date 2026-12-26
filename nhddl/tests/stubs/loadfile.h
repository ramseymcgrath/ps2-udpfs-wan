#pragma once
#include <stdint.h>
int SifExecModuleBuffer(void *irx, uint32_t size, uint32_t argLength, const char *args, int *result);
