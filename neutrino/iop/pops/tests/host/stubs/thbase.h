#ifndef HOST_THBASE_H
#define HOST_THBASE_H

#define TH_C 0x02000000

typedef struct {
    unsigned int attr, option;
    void (*thread)(void *);
    unsigned int stacksize, priority;
} iop_thread_t;

int DelayThread(int usec);
int CreateThread(iop_thread_t *thread);
int StartThread(int thid, void *arg);

#endif
