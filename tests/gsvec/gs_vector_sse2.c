/* gs_vector_sse2.h's SSE2 forms against the SSSE3 / SSE4.1 instructions
 * they stand in for, bit for bit. Built for SSE4.1, where both exist:
 * random operands and edge values (NaN payloads, signed zeros, Inf,
 * denormals, halves, magnitudes around 2^23 and 2^52), every immediate the
 * forms take, rounding under the default MXCSR and under the emulator's
 * (round toward zero, DAZ, FTZ).
 *
 * Plain C89. Usage: gs_vector_sse2 [iterations] */

#include <smmintrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gs_vector_sse2.h"

static unsigned long s_x = 0x2545F491ul;
static unsigned rnd(void)
{
	s_x ^= (s_x << 13) & 0xfffffffful;
	s_x ^= s_x >> 17;
	s_x ^= (s_x << 5) & 0xfffffffful;
	return (unsigned)(s_x & 0xfffffffful);
}

static long s_total, s_fails;

static void chk(const char* name, int imm, const void* got, const void* want, int bytes)
{
	s_total++;
	if (memcmp(got, want, bytes))
	{
		if (s_fails++ < 20)
		{
			const unsigned char* g = (const unsigned char*)got;
			const unsigned char* w = (const unsigned char*)want;
			int i;
			printf("FAIL %s imm %d\n  got ", name, imm);
			for (i = bytes - 1; i >= 0; i--) printf("%02x", g[i]);
			printf("\n want ");
			for (i = bytes - 1; i >= 0; i--) printf("%02x", w[i]);
			printf("\n");
		}
	}
}

#define CHKI(name, imm, g, w) do { __m128i g_ = (g), w_ = (w); chk(name, imm, &g_, &w_, 16); } while (0)
#define CHKF(name, imm, g, w) do { __m128 g_ = (g), w_ = (w); chk(name, imm, &g_, &w_, 16); } while (0)
#define CHKS(name, imm, g, w) do { long long g_ = (long long)(g), w_ = (long long)(w); chk(name, imm, &g_, &w_, 8); } while (0)

/* a dword: random bits, or an edge value */
static unsigned edge32(void)
{
	static const unsigned e[] = { 0x00000000u, 0x80000000u, 0x7fffffffu, 0xffffffffu, 0x00000001u,
		0x0000ffffu, 0x00010000u, 0xffff0000u, 0x00008000u, 0xffff8000u, 0x7fc00000u, 0xffc00001u,
		0x7f800001u, 0x7f800000u, 0xff800000u, 0x3f000000u, 0xbf000000u, 0x3fc00000u, 0xbfc00000u,
		0x4b000000u, 0xcb000000u, 0x4affffffu, 0x4b000001u, 0x007fffffu, 0x807fffffu, 0x40200000u };
	unsigned r = rnd();
	if ((r & 3) == 0)
		return e[(r >> 2) % (sizeof(e) / sizeof(e[0]))];
	if ((r & 3) == 1)
	{
		/* a float near an integer or a half, within 2^24 */
		float f = (float)((int)(rnd() % 33554433u) - 16777216) / (float)(1 << (rnd() % 5));
		unsigned u;
		memcpy(&u, &f, 4);
		return u;
	}
	return rnd();
}

static __m128i vrand(void)
{
	return _mm_set_epi32((int)edge32(), (int)edge32(), (int)edge32(), (int)edge32());
}

static double drand_edge(void)
{
	static const double e[] = { 0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 4503599627370495.5,
		-4503599627370495.5, 4503599627370496.0, 9007199254740993.0, 1e300, -1e300, 1e-310 };
	unsigned r = rnd();
	double d;
	unsigned long long u;
	if ((r & 3) == 0)
		return e[(r >> 2) % (sizeof(e) / sizeof(e[0]))];
	if ((r & 3) == 1)
		return (double)((long)(rnd() % 2000001u) - 1000000) / (double)(1 << (rnd() % 4));
	u = ((unsigned long long)rnd() << 32) | rnd();
	memcpy(&d, &u, 8);
	return d;
}

#define IMM8_LIST(X) X(0x00) X(0x01) X(0x02) X(0x0f) X(0x10) X(0x33) X(0x55) X(0x5a) X(0x80) \
	X(0xa5) X(0xaa) X(0xcc) X(0xf0) X(0xfe) X(0xff)
#define IMM4_LIST(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15)
#define ALIGN_LIST(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16)
#define B16_LIST(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15)
#define L4_LIST(X) X(0) X(1) X(2) X(3)
#define L2_LIST(X) X(0) X(1)

static void round_checks(__m128 f)
{
	CHKF("round_ps nearest", 0, gs_sse2_round_ps(f, 0), _mm_round_ps(f, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
	CHKF("round_ps down", 1, gs_sse2_round_ps(f, 1), _mm_round_ps(f, _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC));
	CHKF("round_ps up", 2, gs_sse2_round_ps(f, 2), _mm_round_ps(f, _MM_FROUND_TO_POS_INF | _MM_FROUND_NO_EXC));
	CHKF("round_ps trunc", 3, gs_sse2_round_ps(f, 3), _mm_round_ps(f, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC));
	/* the class's Round_ modes carry bit 3 (exceptions masked) */
	CHKF("round_ps mode 9", 9, gs_sse2_round_ps(f, 9), _mm_round_ps(f, 9));
}

int main(int argc, char** argv)
{
	long n = argc > 1 ? atol(argv[1]) : 200000;
	long k;
	unsigned mxcsr = _mm_getcsr();
	int pass;

	for (pass = 0; pass < 2; pass++)
	{
		/* the second pass under the emulator's MXCSR: chop, DAZ, FTZ */
		_mm_setcsr(pass ? (mxcsr | 0x6000u | 0x8040u) : mxcsr);
		for (k = 0; k < n; k++)
		{
			const __m128i a = vrand(), b = vrand(), c = vrand();
			const __m128 fa = _mm_castsi128_ps(a), fb = _mm_castsi128_ps(b), fc = _mm_castsi128_ps(c);
			const unsigned x32 = edge32();
			const long long x64 = ((long long)edge32() << 32) | edge32();
			const int x8 = (int)(rnd() & 0xff);
			double d;

			if (pass == 0)
			{
				CHKI("abs_epi32", 0, gs_sse2_abs_epi32(a), _mm_abs_epi32(a));
				CHKI("min_epi8", 0, gs_sse2_min_epi8(a, b), _mm_min_epi8(a, b));
				CHKI("max_epi8", 0, gs_sse2_max_epi8(a, b), _mm_max_epi8(a, b));
				CHKI("min_epi32", 0, gs_sse2_min_epi32(a, b), _mm_min_epi32(a, b));
				CHKI("max_epi32", 0, gs_sse2_max_epi32(a, b), _mm_max_epi32(a, b));
				CHKI("min_epu16", 0, gs_sse2_min_epu16(a, b), _mm_min_epu16(a, b));
				CHKI("max_epu16", 0, gs_sse2_max_epu16(a, b), _mm_max_epu16(a, b));
				CHKI("min_epu32", 0, gs_sse2_min_epu32(a, b), _mm_min_epu32(a, b));
				CHKI("max_epu32", 0, gs_sse2_max_epu32(a, b), _mm_max_epu32(a, b));
				CHKI("blendv_epi8", 0, gs_sse2_blendv_epi8(a, b, c), _mm_blendv_epi8(a, b, c));
				CHKF("blendv_ps", 0, gs_sse2_blendv_ps(fa, fb, fc), _mm_blendv_ps(fa, fb, fc));
				CHKI("shuffle_epi8", 0, gs_sse2_shuffle_epi8(a, b), _mm_shuffle_epi8(a, b));
				CHKI("packus_epi32", 0, gs_sse2_packus_epi32(a, b), _mm_packus_epi32(a, b));
				CHKI("hadds_epi16", 0, gs_sse2_hadds_epi16(a, b), _mm_hadds_epi16(a, b));
				CHKI("mulhrs_epi16", 0, gs_sse2_mulhrs_epi16(a, b), _mm_mulhrs_epi16(a, b));
				{
					/* equal quadwords as often as not: a, or a with a bit of b in */
					const __m128i m = _mm_and_si128(b, _mm_set_epi32(0, (int)(rnd() & 1), 0, (int)(rnd() & 1)));
					const __m128i e = (rnd() & 1) ? a : _mm_xor_si128(a, m);
					CHKI("cmpeq_epi64", 0, gs_sse2_cmpeq_epi64(a, e), _mm_cmpeq_epi64(a, e));
					CHKI("cmpeq_epi64 r", 0, gs_sse2_cmpeq_epi64(a, b), _mm_cmpeq_epi64(a, b));
				}
				{
					const __m128i t = (rnd() & 3) ? b : _mm_andnot_si128(a, b);
					CHKS("testz_si128", 0, gs_sse2_testz_si128(a, t), _mm_testz_si128(a, t));
				}
				CHKI("cvtepu8_epi16", 0, gs_sse2_cvtepu8_epi16(a), _mm_cvtepu8_epi16(a));
				CHKI("cvtepi8_epi16", 0, gs_sse2_cvtepi8_epi16(a), _mm_cvtepi8_epi16(a));
				CHKI("cvtepu8_epi32", 0, gs_sse2_cvtepu8_epi32(a), _mm_cvtepu8_epi32(a));
				CHKI("cvtepi8_epi32", 0, gs_sse2_cvtepi8_epi32(a), _mm_cvtepi8_epi32(a));
				CHKI("cvtepu8_epi64", 0, gs_sse2_cvtepu8_epi64(a), _mm_cvtepu8_epi64(a));
				CHKI("cvtepi8_epi64", 0, gs_sse2_cvtepi8_epi64(a), _mm_cvtepi8_epi64(a));
				CHKI("cvtepu16_epi32", 0, gs_sse2_cvtepu16_epi32(a), _mm_cvtepu16_epi32(a));
				CHKI("cvtepi16_epi32", 0, gs_sse2_cvtepi16_epi32(a), _mm_cvtepi16_epi32(a));
				CHKI("cvtepu16_epi64", 0, gs_sse2_cvtepu16_epi64(a), _mm_cvtepu16_epi64(a));
				CHKI("cvtepi16_epi64", 0, gs_sse2_cvtepi16_epi64(a), _mm_cvtepi16_epi64(a));
				CHKI("cvtepu32_epi64", 0, gs_sse2_cvtepu32_epi64(a), _mm_cvtepu32_epi64(a));
				CHKI("cvtepi32_epi64", 0, gs_sse2_cvtepi32_epi64(a), _mm_cvtepi32_epi64(a));

#define T_BLEND16(i) CHKI("blend_epi16", i, GS_SSE2_BLEND_EPI16(a, b, i), _mm_blend_epi16(a, b, i));
				IMM8_LIST(T_BLEND16)
#define T_BLENDPS(i) CHKF("blend_ps", i, GS_SSE2_BLEND_PS(fa, fb, i), _mm_blend_ps(fa, fb, i));
				IMM4_LIST(T_BLENDPS)
#define T_ALIGNR(i) CHKI("alignr_epi8", i, GS_SSE2_ALIGNR_EPI8(a, b, i), _mm_alignr_epi8(a, b, i));
				ALIGN_LIST(T_ALIGNR)
#define T_B8(i) CHKS("extract_epi8", i, GS_SSE2_EXTRACT_EPI8(a, i), _mm_extract_epi8(a, i)); \
				CHKI("insert_epi8", i, GS_SSE2_INSERT_EPI8(a, x8, i), _mm_insert_epi8(a, x8, i));
				B16_LIST(T_B8)
#define T_L32(i) CHKS("extract_epi32", i, GS_SSE2_EXTRACT_EPI32(a, i), _mm_extract_epi32(a, i)); \
				CHKI("insert_epi32", i, GS_SSE2_INSERT_EPI32(a, (int)x32, i), _mm_insert_epi32(a, (int)x32, i)); \
				CHKS("extract_ps", i, GS_SSE2_EXTRACT_PS(fa, i), _mm_extract_ps(fa, i));
				L4_LIST(T_L32)
#define T_INSPS(s, d) CHKF("insert_ps", s * 4 + d, GS_SSE2_INSERT_PS(fa, fb, s, d), _mm_insert_ps(fa, fb, _MM_MK_INSERTPS_NDX(s, d, 0)));
				T_INSPS(0, 0) T_INSPS(0, 1) T_INSPS(0, 2) T_INSPS(0, 3) T_INSPS(1, 0) T_INSPS(1, 1) T_INSPS(1, 2) T_INSPS(1, 3)
				T_INSPS(2, 0) T_INSPS(2, 1) T_INSPS(2, 2) T_INSPS(2, 3) T_INSPS(3, 0) T_INSPS(3, 1) T_INSPS(3, 2) T_INSPS(3, 3)
#define T_L64(i) CHKS("extract_epi64", i, GS_SSE2_EXTRACT_EPI64(a, i), _mm_extract_epi64(a, i)); \
				CHKI("insert_epi64", i, GS_SSE2_INSERT_EPI64(a, x64, i), _mm_insert_epi64(a, x64, i));
				L2_LIST(T_L64)
			}

			{
				double dp;
				memcpy(&dp, &a, 8);
				{
					const __m128d g = gs_sse2_loaddup_pd(&dp), w = _mm_loaddup_pd(&dp);
					chk("loaddup_pd", 0, &g, &w, 16);
				}
			}
			CHKF("hadd_ps", 0, gs_sse2_hadd_ps(fa, fb), _mm_hadd_ps(fa, fb));
			CHKF("hsub_ps", 0, gs_sse2_hsub_ps(fa, fb), _mm_hsub_ps(fa, fb));
			round_checks(fa);
			d = drand_edge();
			{
				const double g = gs_sse2_rint_sd(d);
				const double w = _mm_cvtsd_f64(_mm_round_sd(_mm_setzero_pd(), _mm_set_sd(d), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
				chk("rint_sd", 0, &g, &w, 8);
			}
		}
	}
	_mm_setcsr(mxcsr);
	printf("%s: gs_vector_sse2, %ld comparisons, %ld mismatches\n", s_fails ? "FAIL" : "PASS", s_total, s_fails);
	return s_fails != 0;
}
