/* Host stand-in for the IOP sysmem API (see fake_iop.c). */
#ifndef STUB_SYSMEM_H
#define STUB_SYSMEM_H
#define ALLOC_FIRST 0
void *AllocSysMemory(int mode, int size, void *ptr);
int FreeSysMemory(void *ptr);
#endif
