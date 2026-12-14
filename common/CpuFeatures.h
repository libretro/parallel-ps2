/* SPDX-FileCopyrightText: 2002-2025 PCSX2 Dev Team */
/* SPDX-License-Identifier: GPL-3.0+ */

#pragma once

/* The instruction set questions the emulator asks, over the probe in
 * libretro-common. cpu_features_get() runs the probe once and hands out
 * a cached mask thereafter, so these are a load and a test. */

#include <features/features_cpu.h>
#include <libretro.h>

/* Plain bit tests over the cached mask; no wrapper functions to inline. */
#define CPU_HAS_SSSE3 ((cpu_features_get() & RETRO_SIMD_SSSE3) != 0)
#define CPU_HAS_SSE41 ((cpu_features_get() & RETRO_SIMD_SSE4) != 0)
#define CPU_HAS_AVX   ((cpu_features_get() & RETRO_SIMD_AVX)  != 0)
#define CPU_HAS_AVX2  ((cpu_features_get() & RETRO_SIMD_AVX2) != 0)
#define CPU_HAS_AVX512 ((cpu_features_get() & RETRO_SIMD_AVX512) != 0)

/* The multi-ISA tiers (the GS and IPU sources built once per instruction
 * set, each naming its functions after its tier: fn_isa_sse2, fn_isa_sse4,
 * ...). MULTI_ISA_PROTOS declares one function of every tier, and of the
 * single build that has no tiers (fn_isa_native); MULTI_ISA_PICK is the
 * newest tier the CPU runs. Selection happens once, where a renderer or
 * worker is made, so the hot paths call their tier's code directly. A new
 * tier is added here, in the Makefile's MULTI_ISA_TIERS and in
 * pcsx2/CMakeLists.txt, and nowhere else. */
#define MULTI_ISA_PROTOS(ret, fn, params) \
	ret fn##_isa_native params; \
	ret fn##_isa_sse2 params; \
	ret fn##_isa_sse4 params; \
	ret fn##_isa_avx params; \
	ret fn##_isa_avx2 params

/* fn's name in the tier being compiled, for a tier source's definitions */
#define MULTI_ISA_CAT2_(a, b) a##b
#define MULTI_ISA_CAT_(a, b) MULTI_ISA_CAT2_(a, b)
#ifdef MULTI_ISA_UNSHARED_COMPILATION
#define MULTI_ISA_NAME(fn) MULTI_ISA_CAT_(fn##_, MULTI_ISA_UNSHARED_COMPILATION)
#else
#define MULTI_ISA_NAME(fn) fn##_isa_native
#endif

#if defined(MULTI_ISA_SHARED_COMPILATION) || defined(MULTI_ISA_UNSHARED_COMPILATION)
#define MULTI_ISA_PICK(fn) \
	(CPU_HAS_AVX2  ? fn##_isa_avx2 : \
	 CPU_HAS_AVX   ? fn##_isa_avx  : \
	 CPU_HAS_SSE41 ? fn##_isa_sse4 : fn##_isa_sse2)
#else
#define MULTI_ISA_PICK(fn) (fn##_isa_native)
#endif
