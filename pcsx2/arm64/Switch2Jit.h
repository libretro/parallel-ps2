#ifndef PCSX2_SWITCH2_JIT_H
#define PCSX2_SWITCH2_JIT_H

#include <stddef.h>

/* Code caches live at once: the EE and IOP recompilers, microVU0 and 1,
 * the two VIF dynarecs and their unpack kernels, and a recompiler's
 * start-up self-test page. */
#define SWITCH2_JIT_SLOTS 8

#ifdef __cplusplus
extern "C" {
#endif

void* switch2_jit_alloc(size_t size);
void switch2_jit_free(void* executable, size_t size);
void* switch2_jit_writable(void* executable);
void switch2_jit_publish(const void* start, const void* end);

#ifdef __cplusplus
}
#endif

#endif
