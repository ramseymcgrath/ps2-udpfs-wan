/* Host stand-in for the IOP sysmem API. Each test has its own fakes. */
#ifndef STUB_SYSMEM_H
#define STUB_SYSMEM_H
#define ALLOC_FIRST 0
void *AllocSysMemory(int mode, int size, void *ptr);
int FreeSysMemory(void *ptr);
#endif
