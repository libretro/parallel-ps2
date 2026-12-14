/* SSE2 forms of the SSSE3 and SSE4.1 instructions GSVector4i and GSVector4
 * use, each giving what the instruction gives, bit for bit: the classes'
 * operations on a CPU without SSE4.1 (GSVector.h selects them below
 * _M_SSE 0x401; at or above it the classes use the instructions, as they
 * always have). The forms are defined on every x86 build so that
 * tests/gsvec/gs_vector_sse2.c, built for SSE4.1, can hold each to its
 * instruction. Functions where the operands are values, macros where one
 * is an immediate.
 *
 * Plain C89, as gs_vector.h. */

#ifndef GS_VECTOR_SSE2_H
#define GS_VECTOR_SSE2_H

/* x86 only: on any other target the header is empty */
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)

#if defined(_MSC_VER)
#include <intrin.h>
#define GS_SSE2_INLINE static __forceinline
#else
#include <emmintrin.h>
#define GS_SSE2_INLINE static __inline__ __attribute__((always_inline))
#endif

/* ---- select, abs, min and max ---- */

GS_SSE2_INLINE __m128i gs_sse2_select(__m128i mask, __m128i a, __m128i b) /* mask ? b : a */
{
	return _mm_or_si128(_mm_and_si128(mask, b), _mm_andnot_si128(mask, a));
}

GS_SSE2_INLINE __m128i gs_sse2_abs_epi32(__m128i a)
{
	const __m128i s = _mm_srai_epi32(a, 31);
	return _mm_sub_epi32(_mm_xor_si128(a, s), s);
}

GS_SSE2_INLINE __m128i gs_sse2_min_epi8(__m128i a, __m128i b) { return gs_sse2_select(_mm_cmpgt_epi8(a, b), a, b); }
GS_SSE2_INLINE __m128i gs_sse2_max_epi8(__m128i a, __m128i b) { return gs_sse2_select(_mm_cmpgt_epi8(b, a), a, b); }
GS_SSE2_INLINE __m128i gs_sse2_min_epi32(__m128i a, __m128i b) { return gs_sse2_select(_mm_cmpgt_epi32(a, b), a, b); }
GS_SSE2_INLINE __m128i gs_sse2_max_epi32(__m128i a, __m128i b) { return gs_sse2_select(_mm_cmpgt_epi32(b, a), a, b); }

/* unsigned 16: a - (a -sat b) is the smaller, b + (a -sat b) the larger */
GS_SSE2_INLINE __m128i gs_sse2_min_epu16(__m128i a, __m128i b) { return _mm_sub_epi16(a, _mm_subs_epu16(a, b)); }
GS_SSE2_INLINE __m128i gs_sse2_max_epu16(__m128i a, __m128i b) { return _mm_add_epi16(b, _mm_subs_epu16(a, b)); }

/* unsigned 32: compared signed with the top bits flipped */
GS_SSE2_INLINE __m128i gs_sse2_gt_epu32(__m128i a, __m128i b)
{
	const __m128i bias = _mm_set1_epi32((int)0x80000000u);
	return _mm_cmpgt_epi32(_mm_xor_si128(a, bias), _mm_xor_si128(b, bias));
}
GS_SSE2_INLINE __m128i gs_sse2_min_epu32(__m128i a, __m128i b) { return gs_sse2_select(gs_sse2_gt_epu32(a, b), a, b); }
GS_SSE2_INLINE __m128i gs_sse2_max_epu32(__m128i a, __m128i b) { return gs_sse2_select(gs_sse2_gt_epu32(b, a), a, b); }

/* ---- blends ---- */

GS_SSE2_INLINE __m128i gs_sse2_blendv_epi8(__m128i a, __m128i b, __m128i mask)
{
	return gs_sse2_select(_mm_cmplt_epi8(mask, _mm_setzero_si128()), a, b);
}

#define GS_SSE2_BLEND_EPI16(a, b, imm) \
	gs_sse2_select(_mm_set_epi16( \
		((imm) & 0x80) ? -1 : 0, ((imm) & 0x40) ? -1 : 0, ((imm) & 0x20) ? -1 : 0, ((imm) & 0x10) ? -1 : 0, \
		((imm) & 0x08) ? -1 : 0, ((imm) & 0x04) ? -1 : 0, ((imm) & 0x02) ? -1 : 0, ((imm) & 0x01) ? -1 : 0), (a), (b))

GS_SSE2_INLINE __m128 gs_sse2_select_ps(__m128 mask, __m128 a, __m128 b)
{
	return _mm_or_ps(_mm_and_ps(mask, b), _mm_andnot_ps(mask, a));
}

#define GS_SSE2_BLEND_PS(a, b, imm) \
	gs_sse2_select_ps(_mm_castsi128_ps(_mm_set_epi32( \
		((imm) & 8) ? -1 : 0, ((imm) & 4) ? -1 : 0, ((imm) & 2) ? -1 : 0, ((imm) & 1) ? -1 : 0)), (a), (b))

GS_SSE2_INLINE __m128 gs_sse2_blendv_ps(__m128 a, __m128 b, __m128 mask)
{
	return gs_sse2_select_ps(_mm_castsi128_ps(_mm_srai_epi32(_mm_castps_si128(mask), 31)), a, b);
}

/* ---- byte shuffle, align, pack ---- */

/* pshufb: a byte of the result is a's byte at the mask byte's low four
 * bits, or zero where the mask byte's top bit is set */
GS_SSE2_INLINE __m128i gs_sse2_shuffle_epi8(__m128i a, __m128i mask)
{
	union { __m128i v; unsigned char b[16]; } s, m, r;
	int i;
	s.v = a;
	m.v = mask;
	for (i = 0; i < 16; i++)
		r.b[i] = (m.b[i] & 0x80) ? 0 : s.b[m.b[i] & 15];
	return r.v;
}

/* palignr for 0 <= imm <= 16: the 32 bytes hi:lo shifted right imm bytes */
#define GS_SSE2_ALIGNR_EPI8(hi, lo, imm) \
	_mm_or_si128(_mm_slli_si128((hi), 16 - (imm)), _mm_srli_si128((lo), (imm)))

/* packusdw: each signed dword clamped to 0..65535, through packssdw with
 * the range moved down 32768 and back */
GS_SSE2_INLINE __m128i gs_sse2_packus_epi32(__m128i a, __m128i b)
{
	const __m128i zero = _mm_setzero_si128();
	const __m128i top  = _mm_set1_epi32(65535);
	const __m128i half = _mm_set1_epi32(32768);
	a = gs_sse2_min_epi32(gs_sse2_max_epi32(a, zero), top);
	b = gs_sse2_min_epi32(gs_sse2_max_epi32(b, zero), top);
	return _mm_add_epi16(_mm_packs_epi32(_mm_sub_epi32(a, half), _mm_sub_epi32(b, half)), _mm_set1_epi16(-32768));
}

/* ---- widening (pmovsx / pmovzx) ---- */

GS_SSE2_INLINE __m128i gs_sse2_cvtepu8_epi16(__m128i a) { return _mm_unpacklo_epi8(a, _mm_setzero_si128()); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepi8_epi16(__m128i a) { return _mm_srai_epi16(_mm_unpacklo_epi8(a, a), 8); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepu16_epi32(__m128i a) { return _mm_unpacklo_epi16(a, _mm_setzero_si128()); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepi16_epi32(__m128i a) { return _mm_srai_epi32(_mm_unpacklo_epi16(a, a), 16); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepu32_epi64(__m128i a) { return _mm_unpacklo_epi32(a, _mm_setzero_si128()); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepi32_epi64(__m128i a) { return _mm_unpacklo_epi32(a, _mm_srai_epi32(a, 31)); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepu8_epi32(__m128i a) { return gs_sse2_cvtepu16_epi32(gs_sse2_cvtepu8_epi16(a)); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepi8_epi32(__m128i a) { return gs_sse2_cvtepi16_epi32(gs_sse2_cvtepi8_epi16(a)); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepi8_epi64(__m128i a) { return gs_sse2_cvtepi32_epi64(gs_sse2_cvtepi8_epi32(a)); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepu8_epi64(__m128i a) { return gs_sse2_cvtepu32_epi64(gs_sse2_cvtepu8_epi32(a)); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepu16_epi64(__m128i a) { return gs_sse2_cvtepu32_epi64(gs_sse2_cvtepu16_epi32(a)); }
GS_SSE2_INLINE __m128i gs_sse2_cvtepi16_epi64(__m128i a) { return gs_sse2_cvtepi32_epi64(gs_sse2_cvtepi16_epi32(a)); }

/* phaddsw: neighbouring words summed, saturated: each pair's sum taken
 * whole in a dword, then packed with saturation */
GS_SSE2_INLINE __m128i gs_sse2_hadds_epi16(__m128i a, __m128i b)
{
	const __m128i sa = _mm_add_epi32(_mm_srai_epi32(_mm_slli_epi32(a, 16), 16), _mm_srai_epi32(a, 16));
	const __m128i sb = _mm_add_epi32(_mm_srai_epi32(_mm_slli_epi32(b, 16), 16), _mm_srai_epi32(b, 16));
	return _mm_packs_epi32(sa, sb);
}

/* ---- multiply ---- */

/* pmulhrsw: (a * b + 0x4000) >> 15 per word, its low sixteen bits */
GS_SSE2_INLINE __m128i gs_sse2_mulhrs_epi16(__m128i a, __m128i b)
{
	const __m128i lo = _mm_mullo_epi16(a, b);
	const __m128i hi = _mm_mulhi_epi16(a, b);
	const __m128i r  = _mm_set1_epi32(0x4000);
	__m128i p0 = _mm_srai_epi32(_mm_add_epi32(_mm_unpacklo_epi16(lo, hi), r), 15);
	__m128i p1 = _mm_srai_epi32(_mm_add_epi32(_mm_unpackhi_epi16(lo, hi), r), 15);
	/* (only -32768 * -32768 leaves 16 bits: it wraps, as the instruction) */
	p0 = _mm_srai_epi32(_mm_slli_epi32(p0, 16), 16);
	p1 = _mm_srai_epi32(_mm_slli_epi32(p1, 16), 16);
	return _mm_packs_epi32(p0, p1);
}

/* ---- compare, test ---- */

GS_SSE2_INLINE __m128i gs_sse2_cmpeq_epi64(__m128i a, __m128i b)
{
	const __m128i t = _mm_cmpeq_epi32(a, b);
	return _mm_and_si128(t, _mm_shuffle_epi32(t, _MM_SHUFFLE(2, 3, 0, 1)));
}

/* ptest's ZF: 1 when a & b is all zero */
GS_SSE2_INLINE int gs_sse2_testz_si128(__m128i a, __m128i b)
{
	return _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_and_si128(a, b), _mm_setzero_si128())) == 0xffff;
}

/* ---- lanes in and out ---- */

#define GS_SSE2_EXTRACT_EPI32(v, i) _mm_cvtsi128_si32(_mm_shuffle_epi32((v), (i) * 0x55))
#define GS_SSE2_EXTRACT_EPI8(v, i) ((_mm_extract_epi16((v), (i) >> 1) >> (((i) & 1) * 8)) & 0xff)
#define GS_SSE2_INSERT_EPI8(v, x, i) \
	_mm_insert_epi16((v), ((i) & 1) ? ((_mm_extract_epi16((v), (i) >> 1) & 0x00ff) | (((x) & 0xff) << 8)) \
	                                : ((_mm_extract_epi16((v), (i) >> 1) & 0xff00) | ((x) & 0xff)), (i) >> 1)
#define GS_SSE2_INSERT_EPI32(v, x, i) \
	_mm_insert_epi16(_mm_insert_epi16((v), (int)((unsigned)(x) & 0xffff), (i) * 2), (int)((unsigned)(x) >> 16), (i) * 2 + 1)
#define GS_SSE2_EXTRACT_EPI64(v, i) _mm_cvtsi128_si64((i) ? _mm_unpackhi_epi64((v), (v)) : (v))
#define GS_SSE2_INSERT_EPI64(v, x, i) \
	((i) ? _mm_unpacklo_epi64((v), _mm_cvtsi64_si128(x)) \
	     : _mm_castpd_si128(_mm_move_sd(_mm_castsi128_pd(v), _mm_castsi128_pd(_mm_cvtsi64_si128(x)))))
/* extractps: lane i's bits */
#define GS_SSE2_EXTRACT_PS(v, i) _mm_cvtsi128_si32(_mm_shuffle_epi32(_mm_castps_si128(v), (i) * 0x55))
/* insertps without zeroing: lane dst of a takes lane src of b */
#define GS_SSE2_INSERT_PS(a, b, src, dst) \
	GS_SSE2_BLEND_PS((a), _mm_shuffle_ps((b), (b), (src) * 0x55), 1 << (dst))

/* movddup from memory: the double at p in both halves */
GS_SSE2_INLINE __m128d gs_sse2_loaddup_pd(const double* p) { return _mm_load1_pd(p); }

/* ---- float horizontal and rounding ---- */

/* haddps: each pair's even lane plus its odd. With both NaN the
 * instruction returns the first operand's, the even lane's, quieted; C
 * compilers take addition as commutative and may swap the operands, so
 * that case is made explicit (a NaN in the even lane is the result,
 * quieted, whatever the odd lane holds; any other sum is order-free). */
GS_SSE2_INLINE __m128 gs_sse2_hadd_ps(__m128 a, __m128 b)
{
	const __m128 e = _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0));
	const __m128 o = _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1));
	const __m128 enan = _mm_cmpunord_ps(e, e);
	const __m128 equiet = _mm_or_ps(e, _mm_castsi128_ps(_mm_set1_epi32(0x00400000)));
	return gs_sse2_select_ps(enan, _mm_add_ps(e, o), equiet);
}

GS_SSE2_INLINE __m128 gs_sse2_hsub_ps(__m128 a, __m128 b)
{
	return _mm_sub_ps(_mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)), _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));
}

/* roundps with an explicit mode (0 nearest even, 1 down, 2 up, 3 toward
 * zero; bit 2 clear, so not MXCSR's), exceptions masked. Magnitudes of
 * 2^23 and more, Inf and NaN have no fraction and pass through, a
 * signalling NaN quieted; every result keeps the input's sign, so -0.0
 * and the zero a small negative rounds to stay -0.0. */
GS_SSE2_INLINE __m128 gs_sse2_round_ps(__m128 x, int mode)
{
	const __m128 sign = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u));
	const __m128 one  = _mm_set1_ps(1.0f);
	const __m128 ax   = _mm_andnot_ps(sign, x);
	const __m128 big  = _mm_cmpnlt_ps(ax, _mm_set1_ps(8388608.0f));
	const __m128i ti  = _mm_cvttps_epi32(x);
	__m128 t          = _mm_cvtepi32_ps(ti);
	switch (mode & 3)
	{
		case 0: /* nearest, ties to even: away from t by one where |x - t| > 0.5, or = 0.5 and t odd */
		{
			const __m128 d    = _mm_andnot_ps(sign, _mm_sub_ps(x, t));
			const __m128 half = _mm_set1_ps(0.5f);
			const __m128 odd  = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(ti, _mm_set1_epi32(1)), _mm_set1_epi32(1)));
			const __m128 away = _mm_or_ps(_mm_cmpgt_ps(d, half), _mm_and_ps(_mm_cmpeq_ps(d, half), odd));
			t = _mm_add_ps(t, _mm_and_ps(away, _mm_or_ps(one, _mm_and_ps(x, sign))));
			break;
		}
		case 1:
			t = _mm_sub_ps(t, _mm_and_ps(_mm_cmpgt_ps(t, x), one));
			break;
		case 2:
			t = _mm_add_ps(t, _mm_and_ps(_mm_cmplt_ps(t, x), one));
			break;
		default:
			break;
	}
	t = _mm_or_ps(_mm_andnot_ps(sign, t), _mm_and_ps(x, sign));
	return _mm_or_ps(_mm_and_ps(big, _mm_add_ps(x, _mm_setzero_ps())), _mm_andnot_ps(big, t));
}

#if defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64)
/* roundsd to nearest even, one double: as gs_sse2_round_ps's case 0 on
 * 64-bit integers, magnitudes of 2^52 and more (and Inf, NaN) passing
 * through, the sign kept */
GS_SSE2_INLINE double gs_sse2_rint_sd(double d)
{
	const __m128d x    = _mm_set_sd(d);
	const __m128d sign = _mm_castsi128_pd(_mm_set_epi32(0, 0, (int)0x80000000u, 0));
	const __m128d ax   = _mm_andnot_pd(sign, x);
	long long ti;
	__m128d t, dd, away;
	if (!_mm_comilt_sd(ax, _mm_set_sd(4503599627370496.0)))
		return _mm_cvtsd_f64(_mm_add_sd(x, _mm_setzero_pd()));
	ti   = _mm_cvttsd_si64(x);
	t    = _mm_cvtsi64_sd(_mm_setzero_pd(), ti);
	dd   = _mm_andnot_pd(sign, _mm_sub_sd(x, t));
	away = _mm_or_pd(_mm_cmpgt_sd(dd, _mm_set_sd(0.5)),
		_mm_and_pd(_mm_cmpeq_sd(dd, _mm_set_sd(0.5)), (ti & 1) ? _mm_castsi128_pd(_mm_set1_epi32(-1)) : _mm_setzero_pd()));
	t = _mm_add_sd(t, _mm_and_pd(away, _mm_or_pd(_mm_set_sd(1.0), _mm_and_pd(x, sign))));
	return _mm_cvtsd_f64(_mm_or_pd(_mm_andnot_pd(sign, t), _mm_and_pd(x, sign)));
}
#endif

#endif /* x86 */

#endif
