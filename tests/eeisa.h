/*  ISA levels for the EE recompiler harnesses.
 *
 *  The recompiler picks SSE2, SSSE3, SSE4.1, AVX2 or AVX-512 sequences at
 *  compile time from cpu_features_get(). A harness defines that function
 *  through this header and emits every case once per level, each only
 *  where the host can execute it, so an AVX-512 machine runs all five and
 *  under
 *  qemu-x86_64 -cpu qemu64,-pni (tests/eesse2gate) only the SSE2 one
 *  does, where an instruction above SSE2 faults instead of passing.
 */
#ifndef EEISA_H
#define EEISA_H

#include <stdint.h>
#include <libretro.h>

static uint64_t s_eeisa_features;
uint64_t cpu_features_get(void) { return s_eeisa_features; }

#define EEISA_COUNT 5
static const char* const kEeIsaName[EEISA_COUNT] = { "sse2", "ssse3", "sse4.1", "avx2", "avx512" };

/* Selects level i for the code emitted next; 0 if the host cannot run it. */
static int eeisa_select(int i)
{
	static const uint64_t mask[EEISA_COUNT] = {
		0,
		RETRO_SIMD_SSSE3,
		RETRO_SIMD_SSSE3 | RETRO_SIMD_SSE4,
		RETRO_SIMD_SSSE3 | RETRO_SIMD_SSE4 | RETRO_SIMD_AVX | RETRO_SIMD_AVX2,
		RETRO_SIMD_SSSE3 | RETRO_SIMD_SSE4 | RETRO_SIMD_AVX | RETRO_SIMD_AVX2 | RETRO_SIMD_AVX512
	};
	__builtin_cpu_init();
	if (i >= 1 && !__builtin_cpu_supports("ssse3"))
		return 0;
	if (i >= 2 && !__builtin_cpu_supports("sse4.1"))
		return 0;
	if (i >= 3 && !(__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma")))
		return 0;
	/* RETRO_SIMD_AVX512 is the x86-64-v4 set */
	if (i >= 4 && !(__builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512vl") &&
	                __builtin_cpu_supports("avx512bw") && __builtin_cpu_supports("avx512dq") &&
	                __builtin_cpu_supports("avx512cd")))
		return 0;
	s_eeisa_features = mask[i];
	return 1;
}

#endif
