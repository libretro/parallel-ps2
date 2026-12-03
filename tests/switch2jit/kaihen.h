#ifndef TEST_KAIHEN_H
#define TEST_KAIHEN_H
#include <stddef.h>
typedef unsigned Result;
typedef enum { JitType_CodeMemory, JitType_SetProcessMemoryPermission } JitType;
typedef struct Jit {
	JitType type;
	size_t size;
	void* src_addr;
	void* rw_addr;
	void* rx_addr;
} Jit;
#define R_FAILED(rc) ((rc) != 0)
#define jitGetRxAddr(j) ((j)->rx_addr)
Result jitCreate(Jit* code, size_t size);
Result jitClose(Jit* code);
Result kaihenPublishJitAlias(Jit* code, size_t offset, const void* bytes, size_t size);
void armDCacheFlush(void* addr, size_t size);
void armICacheInvalidate(void* addr, size_t size);
#endif
