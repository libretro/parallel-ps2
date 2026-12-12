/* Native presentation math for the core-owned Tekken Tag FPS helper.
 * Persistent poses/history stay in guest RAM, including across states.
 * No guest GPR/FPR or emulated clock is modified by this adapter. */
#include "native_pose.h"
#include "pose/generated.h"
#include "pose/generated_usa1.h"
#include "pose/generated_pal.h"
#include "pose/generated_jp3.h"
#include "pose/generated_korea.h"
#include <math.h>
#if defined(__SSE2__) || defined(_M_X64) ||                                    \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define POSE_NATIVE_SSE 1
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define POSE_NATIVE_NEON 1
#ifdef _MSC_VER
#include <intrin.h>
#endif
#endif
/* Four rows at once; same non-fused, left-associated sum as the portable C reference. */
static void pose_native_mul(float *d, const float *a, const float *b)
{
   unsigned c;
#if defined(POSE_NATIVE_SSE) && !defined(TTT_POSE_NO_SIMD)
   __m128 a0 = _mm_loadu_ps(a), a1 = _mm_loadu_ps(a + 4),
          a2 = _mm_loadu_ps(a + 8), a3 = _mm_loadu_ps(a + 12), v;
   for (c = 0; c < 4; c++)
   {
      v = _mm_mul_ps(a0, _mm_set1_ps(b[c * 4]));
      v = _mm_add_ps(v, _mm_mul_ps(a1, _mm_set1_ps(b[c * 4 + 1])));
      v = _mm_add_ps(v, _mm_mul_ps(a2, _mm_set1_ps(b[c * 4 + 2])));
      v = _mm_add_ps(v, _mm_mul_ps(a3, _mm_set1_ps(b[c * 4 + 3])));
      _mm_storeu_ps(d + c * 4, v);
   }
#elif defined(POSE_NATIVE_NEON) && !defined(TTT_POSE_NO_SIMD)
   float32x4_t a0 = vld1q_f32(a), a1 = vld1q_f32(a + 4), a2 = vld1q_f32(a + 8),
               a3 = vld1q_f32(a + 12), v;
   for (c = 0; c < 4; c++)
   {
      v = vmulq_f32(a0, vdupq_n_f32(b[c * 4]));
      v = vaddq_f32(v, vmulq_f32(a1, vdupq_n_f32(b[c * 4 + 1])));
      v = vaddq_f32(v, vmulq_f32(a2, vdupq_n_f32(b[c * 4 + 2])));
      v = vaddq_f32(v, vmulq_f32(a3, vdupq_n_f32(b[c * 4 + 3])));
      vst1q_f32(d + c * 4, v);
   }
#else
   unsigned r;
   for (c = 0; c < 4; c++)
      for (r = 0; r < 4; r++)
         d[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] +
                        a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
#endif
}
#define POSE_MUL_OVERRIDE pose_native_mul
/* EE SQRT rounds to nearest even when normal EE arithmetic uses chop.
 * Do not let a host cast of double sqrt inherit that chop rounding. */
static float pose_native_sqrt(float x)
{
#ifdef POSE_NATIVE_SSE
   unsigned csr = _mm_getcsr();
   __m128 v = _mm_set_ss(x);
   if (csr & 0x6000u)
      _mm_setcsr(csr & ~0x6000u);
   v = _mm_sqrt_ss(v);
   if (csr & 0x6000u)
      _mm_setcsr(csr);
   return _mm_cvtss_f32(v);
#elif defined(POSE_NATIVE_NEON)
   uint64_t fpcr;
   float32x4_t v;
#ifdef _MSC_VER
   fpcr = _ReadStatusReg(ARM64_FPCR);
   _WriteStatusReg(ARM64_FPCR, fpcr & ~((uint64_t)3u << 22));
#else
   uint64_t nearest;
   __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
   nearest = fpcr & ~((uint64_t)3u << 22);
   __asm__ __volatile__("msr fpcr, %0" : : "r"(nearest) : "memory");
#endif
   v = vsqrtq_f32(vdupq_n_f32(x));
#ifdef _MSC_VER
   _WriteStatusReg(ARM64_FPCR, fpcr);
#else
   __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr) : "memory");
#endif
   return vgetq_lane_f32(v, 0);
#else
   return (float)sqrt((double)x);
#endif
}
#define POSE_SQRT(x) pose_native_sqrt(x)
#define POSE_API static
#define TTT_POSE_NATIVE
#define ttt_pose_prepare pose_native_prepare_impl
/* Set with the EE parked, then read only by its native service. */
static uint32_t pose_game_bias, pose_sdata_bias;
static uint32_t pose_projection = 0x4334C0u;
static unsigned pose_region;
#define POSE_GAME_ADDR(a) ((a) == 0x4334C0u ? pose_projection : ((a) == 0x5F5C18u || (a) == 0x5F5C20u) ? (a) - pose_sdata_bias : (a) - pose_game_bias)
#define POSE_EXTRA_HZ(hz) (pose_region == 2 && (hz) == 60)
#define ttt_pose_apply pose_native_apply_impl
#include "pose/guest.c"
static int pose_supported, pose_enabled;
void lrps2_ttt_pose_profile(uint32_t crc)
{
   pose_region = crc == 0xD73A8856u ? 4u : crc == 0x06979F19u ? 3u : crc == 0x0DD8941Cu || crc == 0xD07E8F35u ? 2u : crc == 0xE84C9242u ? 1u : 0u;
   pose_game_bias = pose_region == 4 ? 0x3800u : pose_region == 3 ? 0xDC300u : pose_region == 2 ? 0u - 0x3F00u : pose_region == 1 ? 0x100u : 0u;
   pose_sdata_bias = pose_region == 3 ? 0x10100u : pose_game_bias;
   pose_projection = pose_region == 4 ? 0x43BEC0u : pose_region == 3 ? 0x432110u : pose_region == 2 ? 0x4377E0u : 0x4334C0u - pose_game_bias;
}
static uint32_t pose_entry_marker(void)
{
   return pose_region == 4 ? TTT_KOREA_POSE_BREAK_ENTRY : pose_region == 3 ? TTT_JP3_POSE_BREAK_ENTRY : pose_region == 2 ? TTT_PAL_POSE_BREAK_ENTRY : pose_region == 1 ? TTT_USA1_POSE_BREAK_ENTRY : TTT_POSE_BREAK_ENTRY;
}
static uint32_t pose_post_marker(void)
{
   return pose_region == 4 ? TTT_KOREA_POSE_BREAK_POST : pose_region == 3 ? TTT_JP3_POSE_BREAK_POST : pose_region == 2 ? TTT_PAL_POSE_BREAK_POST : pose_region == 1 ? TTT_USA1_POSE_BREAK_POST : TTT_POSE_BREAK_POST;
}
void lrps2_ttt_pose_configure(int supported, int enabled)
{
   pose_supported = supported != 0;
   pose_enabled = pose_supported && enabled;
#if !defined(POSE_NATIVE_SSE) && !defined(POSE_NATIVE_NEON)
   pose_enabled = 0; /* Other hosts retain the guest FP implementation. */
#endif
   lrps2_ttt_pose_break_hook = pose_supported ? lrps2_ttt_pose_service : NULL;
   pose_native_ram = NULL;
}
uint32_t lrps2_ttt_pose_patch_word(uint32_t a, uint32_t w)
{
   if (!pose_enabled)
      return w;
   if (a == (pose_region == 4 ? 0x357E88u : pose_region == 3 ? 0x357770u : pose_region == 1 ? 0x3577B0u : 0x357808u) && w == TTT_POSE_ENTRY_CALL)
      return 0x0C000000u | (TTT_POSE_NATIVE_ENTRY >> 2);
   if ((a == 0xF84D8u || a == 0xF8D80u) && w == TTT_POSE_POST_JUMP)
      return 0x08000000u | (TTT_POSE_NATIVE_POST >> 2);
   return w;
}
/* Saved guest scratch is untrusted. Check the exact adjacency construction,
 * rather than accepting an in-range cycle or a duplicated child list. */
static int native_cache_valid(void)
{
   unsigned s, j, k, n, depth;
   unsigned char head[NODES + 1], next[NODES];
   if (cache.magic != MAGIC)
      return 0;
   for (s = 0; s < 2; s++)
   {
      if (cache.valid[s] > 1)
         return 0;
      if (!cache.valid[s])
         continue;
      for (j = 0; j <= NODES; j++)
         head[j] = NONE;
      n = ttt_pose_counts[s];
      if (n < 98u || n > NODES)
         return 0;
      for (j = n; j > 0; j--)
      {
         k = cache.parent[s][j - 1];
         if ((k != ROOT && k >= n) || cache.kind[s][j - 1] > 2)
            return 0;
         next[j - 1] = head[k];
         head[k] = (unsigned char)(j - 1);
      }
      for (j = 0; j <= NODES; j++)
         if (head[j] != cache.head[s][j])
            return 0;
      for (j = 0; j < n; j++)
      {
         if (next[j] != cache.next[s][j])
            return 0;
         k = j;
         depth = 0;
         while (k != ROOT && ++depth <= NODES)
            k = cache.parent[s][k];
         if (k != ROOT)
            return 0;
      }
   }
   return 1;
}
static void native_writable(uint32_t address, uint32_t size)
{
   uint32_t first = address & ~0xFFFu;
   uint32_t end = (address + size + 0xFFFu) & ~0xFFFu;
   lrps2_ttt_pose_write_range(first, end - first);
}
uint32_t lrps2_ttt_pose_service(uint32_t pc, uint32_t code, unsigned char *ram,
                                size_t size)
{
   uint32_t target, fallback;
#ifdef POSE_NATIVE_SSE
   unsigned csr;
#endif
#ifdef POSE_NATIVE_NEON
   uint64_t fpsr, fpcr, nearest;
#endif
   if (!pose_supported || !ram || size < 0x2000000u)
      return 0;
   if (pc == TTT_POSE_NATIVE_ENTRY + 4u && code == pose_entry_marker())
   {
      target = 0xF8410u;
      fallback = TTT_POSE_ENTRY;
   }
   else if (pc == TTT_POSE_NATIVE_POST + 4u && code == pose_post_marker())
   {
      target = pose_region == 4 ? 0x39B760u : pose_region == 3 ? 0x357B38u : pose_region == 1 ? 0x357B78u : 0x357BD0u;
      fallback = TTT_POSE_POST;
   }
   else
      return 0;
   pose_native_ram = ram;
   if (U32(TTT_POSE_NATIVE_ENTRY) != pose_entry_marker() ||
       U32(TTT_POSE_NATIVE_POST) != pose_post_marker() ||
       U32(0xF8424u) != 0x3C040009u ||
       (U32(0xF8478u) != 0x2403005Au && U32(0xF8478u) != 0x24030078u &&
        (pose_region != 2 || U32(0xF8478u) != 0x2403003Cu)))
      return 0;
   if (!pose_enabled || !lrps2_ttt_pose_write_range)
      return fallback;
   /* Native stores obey the same self-modifying-code protection contract as
    * DMA writes. A state may have executed the guest fallback on these pages.
    */
   native_writable(TTT_POSE_COUNTS, TTT_POSE_STATE_END - TTT_POSE_COUNTS);
   native_writable(OLD0, 64u * 48u);
   native_writable(POSE0, (NODES + 1u) * 48u);
   if (target != 0xF8410u)
   {
      native_writable(fighter(0) + 0x560u, 0x8730u - 0x560u);
      native_writable(fighter(1) + 0x560u, 0x8730u - 0x560u);
   }
#ifdef POSE_NATIVE_SSE
   csr = _mm_getcsr();
   /* Presentation C math has its own deterministic IEEE rounding. */
   _mm_setcsr((csr | 0x1F80u) & ~0x6000u);
#endif
#ifdef POSE_NATIVE_NEON
#ifdef _MSC_VER
   fpsr = _ReadStatusReg(ARM64_FPSR);
   fpcr = _ReadStatusReg(ARM64_FPCR);
   nearest = fpcr & ~(((uint64_t)3u << 22) | 0x9F00u);
   _WriteStatusReg(ARM64_FPCR, nearest);
#else
   __asm__ __volatile__("mrs %0, fpsr" : "=r"(fpsr));
   __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
   nearest = fpcr & ~(((uint64_t)3u << 22) | 0x9F00u);
   __asm__ __volatile__("msr fpcr, %0" : : "r"(nearest) : "memory");
#endif
#endif
   if (target == 0xF8410u)
      ttt_pose_prepare();
   else if (native_cache_valid())
      ttt_pose_apply();
   else
      cache.magic = 0;
#ifdef POSE_NATIVE_SSE
   _mm_setcsr(csr);
#endif
#ifdef POSE_NATIVE_NEON
#ifdef _MSC_VER
   _WriteStatusReg(ARM64_FPCR, fpcr);
   _WriteStatusReg(ARM64_FPSR, fpsr);
#else
   __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr) : "memory");
   __asm__ __volatile__("msr fpsr, %0" : : "r"(fpsr));
#endif
#endif
   return target;
}
