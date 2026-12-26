#ifndef HOST_INTRMAN_H
#define HOST_INTRMAN_H

int CpuSuspendIntr(int *state);
int CpuResumeIntr(int state);

#endif
