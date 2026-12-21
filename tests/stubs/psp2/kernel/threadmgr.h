/* Minimal threadmgr surface, host type-check only: what music.c and
   texture.c use to run the audio thread and the stone-building worker. Anything added here must be reachable from the
   SDK's own psp2/kernel/threadmgr.h - see tools/check_stubs.sh. */
#ifndef STUB_PSP2_THREADMGR_H
#define STUB_PSP2_THREADMGR_H
#include <stddef.h>
typedef int SceUID;
typedef unsigned int SceSize;
typedef unsigned int SceUInt;
typedef int (*SceKernelThreadEntry)(SceSize args, void *argp);
typedef struct SceKernelThreadOptParam { SceSize size; unsigned int attr; } SceKernelThreadOptParam;
SceUID sceKernelCreateThread(const char *name, SceKernelThreadEntry entry, int initPriority,
                             SceSize stackSize, SceUInt attr, int cpuAffinityMask,
                             const SceKernelThreadOptParam *option);
int sceKernelStartThread(SceUID thid, SceSize arglen, void *argp);
int sceKernelWaitThreadEnd(SceUID thid, int *stat, SceUInt *timeout);
int sceKernelDeleteThread(SceUID thid);
int sceKernelDelayThread(SceUInt delay);
#endif
