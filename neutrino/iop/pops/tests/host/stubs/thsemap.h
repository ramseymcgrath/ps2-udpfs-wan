#ifndef HOST_THSEMAP_H
#define HOST_THSEMAP_H

typedef struct {
    int attr, option, initial, max;
} iop_sema_t;

int CreateSema(iop_sema_t *sem);
int WaitSema(int sem);
int SignalSema(int sem);
int iSignalSema(int sem);

#endif
