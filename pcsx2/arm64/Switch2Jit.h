#ifndef PCSX2_SWITCH2_JIT_H
#define PCSX2_SWITCH2_JIT_H

#include <stddef.h>

void* switch2_jit_alloc(size_t size);
void switch2_jit_free(void* executable, size_t size);
void* switch2_jit_writable(void* executable);
void switch2_jit_publish(const void* start, const void* end);

#endif
