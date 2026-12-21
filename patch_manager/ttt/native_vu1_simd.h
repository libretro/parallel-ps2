#ifndef LRPS2_TTT_NATIVE_VU1_SIMD_H
#define LRPS2_TTT_NATIVE_VU1_SIMD_H
#include <stdint.h>
#if defined(__x86_64__) || defined(_M_X64)
#define TTT_VU1_SSE2 1
#include <emmintrin.h>
typedef unsigned ttt_fp_state;
static ttt_fp_state ttt_fp_get(void) { return _mm_getcsr(); }
static void ttt_fp_enter(void) { _mm_setcsr(0xffc0); }
static void ttt_fp_restore(ttt_fp_state state) { _mm_setcsr(state); }
#ifndef TTT_VU1_TEST
static int ttt_fp_compatible(uint64_t state) { return (state & 0xffffu) == 0xffc0u; }
#endif
static float ttt_sqrt(float value) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(value))); }
static double ttt_sqrt_d(double value) { return _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(value))); }
#elif defined(__aarch64__) || defined(_M_ARM64)
#define TTT_VU1_NEON 1
#include <arm_neon.h>
/* FPCR/FPSR each have 32 architecturally meaningful bits. Preserve control
 * and cumulative exception/QC state, including the caller's rounding mode. */
typedef uint64_t ttt_fp_state;
static ttt_fp_state ttt_fp_get(void)
{
	uint64_t control, status;
	__asm__ __volatile__("mrs %0, fpcr" : "=r"(control));
	__asm__ __volatile__("mrs %0, fpsr" : "=r"(status));
	return (uint64_t)(uint32_t)control | ((uint64_t)(uint32_t)status << 32);
}
static void ttt_fp_enter(void)
{
	uint64_t control = 0x01c00000u;
	__asm__ __volatile__("msr fpcr, %0\n\tmsr fpsr, xzr\n\tisb" ::"r"(control) : "memory");
}
static void ttt_fp_restore(ttt_fp_state state)
{
	uint64_t control = (uint32_t)state, status = state >> 32;
	__asm__ __volatile__("msr fpcr, %0\n\tmsr fpsr, %1\n\tisb" ::"r"(control), "r"(status) : "memory");
}
#ifndef TTT_VU1_TEST
static int ttt_fp_compatible(uint64_t state) { return state == 0x01c00000u; }
#endif
static float ttt_sqrt(float value) { return vget_lane_f32(vsqrt_f32(vdup_n_f32(value)), 0); }
static double ttt_sqrt_d(double value) { return vget_lane_f64(vsqrt_f64(vdup_n_f64(value)), 0); }
#endif
#endif
