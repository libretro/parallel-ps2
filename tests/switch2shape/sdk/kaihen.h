/* Declarations only: the JIT part of libounce that pcsx2/arm64/Switch2Jit.c
 * uses (see switch.h here). */
#ifndef SWITCH2SHAPE_KAIHEN_H
#define SWITCH2SHAPE_KAIHEN_H

#include "switch.h"

typedef enum { JitType_SetProcessMemoryPermission, JitType_CodeMemory } JitType;

typedef struct Jit
{
	JitType type;
	size_t  size;
	void*   src_addr;
	void*   rx_addr;
	void*   rw_addr;
} Jit;

Result jitCreate(Jit* j, size_t size);
Result jitClose(Jit* j);
void* jitGetRxAddr(Jit* j);
Result kaihenPublishJitAlias(Jit* j, size_t offset, const void* src, size_t size);
void armDCacheFlush(void* addr, size_t size);
void armICacheInvalidate(void* addr, size_t size);

#endif
