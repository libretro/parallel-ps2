/* SPDX-License-Identifier: GPL-3.0+ */

/* Code memory for the arm64 recompilers: libretro-common's memjit, or on
 * Switch 2 libounce's JIT, whose code is written through a second,
 * writable view (JIT_WRITABLE) and published by memsync. Include after
 * <memmap.h> users' prototypes, ahead of any memjit call. */

#ifndef ARM64_JITMEMORY_H
#define ARM64_JITMEMORY_H

#include <memmap.h>

#if defined(__SWITCH2__)
#include "arm64/Switch2Jit.h"
#define memjit_alloc(len)       switch2_jit_alloc(len)
#define memjit_free(addr, len)  switch2_jit_free((addr), (len))
#define memjit_write_begin()    ((void)0)
#define memjit_write_end()      ((void)0)
#define memsync(start, end)     switch2_jit_publish((start), (end))
#define JIT_WRITABLE(p)         switch2_jit_writable(p)
#else
#define JIT_WRITABLE(p)         ((void*)(p))
#endif

#endif
