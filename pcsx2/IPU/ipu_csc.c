/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include "../../common/VectorIntrin.h"

#include "ipu_csc.h"
#include "yuv2rgb.h"

/* The test harness (tests/ipu) builds these kernels with IPU_C_KERNELS to
 * run their plain C branches on x86, the ones a target with neither SSE2
 * nor NEON would build. Nothing else defines it. */
#ifdef IPU_C_KERNELS
#undef _M_SSE
#define _M_SSE 0
#endif

#if (defined(_M_ARM64) || defined(__aarch64__))
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#endif

void ipu_csc(const macroblock_8 *mb8, macroblock_rgb32 *rgb32, int sgn,
             const u16 *thresh)
{
	/* The thresholds and sign flip ride on the conversion's own byte
	 * vectors; see yuv2rgb.c. */
	yuv2rgb_csc(mb8, rgb32, sgn, thresh);
}

void ipu_csc16(const macroblock_8 *mb8, macroblock_rgb16 *rgb16, int sgn,
               const u16 *thresh, int dte)
{
	yuv2rgb_csc16(mb8, rgb16, sgn, thresh, dte);
}

#if _M_SSE >= 0x200 || (defined(_M_ARM64) || defined(__aarch64__))
/* Eight pixels at a time. For each CLUT entry k the key is
 *   distance << 4 | k
 * with distance = dr^2 + dg^2 + db^2 <= 3 * 31^2 = 2883, so the key fits
 * in 16 bits unsigned, and the smallest key over k is the nearest entry
 * with ties going to the lowest index -- the manual's sequential scan
 * (8.6.3) -- with no compare-and-select. The index is its low nibble. */
void ipu_vq(const macroblock_rgb16 *rgb16, u8 *indx4, const rgb16_t *clut)
{
	int i, g, k;
#if _M_SSE >= 0x200
	/* SSE2 has no unsigned 16-bit min: keys biased by -0x8000 order the
	 * same way under the signed one, and the bias rides on the k term. */
	const __m128i mask5 = _mm_set1_epi16(0x1f);
	__m128i clut_r[16], clut_g[16], clut_b[16], key_k[16];

	for (k = 0; k < 16; k++)
	{
		clut_r[k] = _mm_set1_epi16((s16)clut[k].r);
		clut_g[k] = _mm_set1_epi16((s16)clut[k].g);
		clut_b[k] = _mm_set1_epi16((s16)clut[k].b);
		key_k[k]  = _mm_set1_epi16((s16)(k - 0x8000));
	}

	for (i = 0; i < 16; i++)
	{
		__m128i idx[2];
		for (g = 0; g < 2; g++)
		{
			const __m128i px = _mm_loadu_si128((const __m128i *)&rgb16->c[i][g * 8]);
			const __m128i r = _mm_and_si128(px, mask5);
			const __m128i gr = _mm_and_si128(_mm_srli_epi16(px, 5), mask5);
			const __m128i b = _mm_and_si128(_mm_srli_epi16(px, 10), mask5);
			__m128i best = _mm_set1_epi16(0x7fff);

			for (k = 0; k < 16; k++)
			{
				const __m128i dr = _mm_sub_epi16(r, clut_r[k]);
				const __m128i dg = _mm_sub_epi16(gr, clut_g[k]);
				const __m128i db = _mm_sub_epi16(b, clut_b[k]);
				const __m128i d = _mm_add_epi16(_mm_add_epi16(
					_mm_mullo_epi16(dr, dr), _mm_mullo_epi16(dg, dg)),
					_mm_mullo_epi16(db, db));
				best = _mm_min_epi16(best,
					_mm_add_epi16(_mm_slli_epi16(d, 4), key_k[k]));
			}

			/* index in the low nibble; two pixels to a byte, even pixel
			 * low: per 32-bit lane, idx_even | idx_odd << 4 */
			best = _mm_and_si128(best, _mm_set1_epi16(0x0f));
			best = _mm_or_si128(best, _mm_srli_epi32(best, 12));
			idx[g] = _mm_and_si128(best, _mm_set1_epi32(0xff));
		}
		_mm_storel_epi64((__m128i *)&indx4[i * 8],
			_mm_packus_epi16(_mm_packs_epi32(idx[0], idx[1]), _mm_setzero_si128()));
	}
#else /* NEON */
	const uint16x8_t mask5 = vdupq_n_u16(0x1f);
	uint16x8_t clut_r[16], clut_g[16], clut_b[16], key_k[16];

	for (k = 0; k < 16; k++)
	{
		clut_r[k] = vdupq_n_u16(clut[k].r);
		clut_g[k] = vdupq_n_u16(clut[k].g);
		clut_b[k] = vdupq_n_u16(clut[k].b);
		key_k[k]  = vdupq_n_u16((u16)k);
	}

	for (i = 0; i < 16; i++)
	{
		uint16x4_t pairs[2];
		for (g = 0; g < 2; g++)
		{
			const uint16x8_t px = vld1q_u16((const u16 *)&rgb16->c[i][g * 8]);
			const uint16x8_t r = vandq_u16(px, mask5);
			const uint16x8_t gr = vandq_u16(vshrq_n_u16(px, 5), mask5);
			const uint16x8_t b = vandq_u16(vshrq_n_u16(px, 10), mask5);
			uint16x8_t best = vdupq_n_u16(0xffff);
			uint32x4_t idx32;

			for (k = 0; k < 16; k++)
			{
				const uint16x8_t dr = vabdq_u16(r, clut_r[k]);
				const uint16x8_t dg = vabdq_u16(gr, clut_g[k]);
				const uint16x8_t db = vabdq_u16(b, clut_b[k]);
				uint16x8_t d = vmulq_u16(dr, dr);
				d = vmlaq_u16(d, dg, dg);
				d = vmlaq_u16(d, db, db);
				/* d << 4 with k in the low nibble */
				best = vminq_u16(best, vsliq_n_u16(key_k[k], d, 4));
			}

			/* index in the low nibble; per 32-bit lane (even pixel low,
			 * odd high) idx_even | idx_odd << 4 lands in the low byte */
			idx32 = vreinterpretq_u32_u16(vandq_u16(best, vdupq_n_u16(0x0f)));
			pairs[g] = vmovn_u32(vorrq_u32(idx32, vshrq_n_u32(idx32, 12)));
		}
		vst1_u8(&indx4[i * 8], vmovn_u16(vcombine_u16(pairs[0], pairs[1])));
	}
#endif
}
#else
static u8 closest_index(const macroblock_rgb16 *rgb16, const rgb16_t *clut,
                        int i, int j)
{
	u8 index = 0;
	int min_distance = 0x7fffffff;
	int k;

	for (k = 0; k < 16; k++)
	{
		const int dr = (int)rgb16->c[i][j].r - (int)clut[k].r;
		const int dg = (int)rgb16->c[i][j].g - (int)clut[k].g;
		const int db = (int)rgb16->c[i][j].b - (int)clut[k].b;
		const int distance = dr * dr + dg * dg + db * db;

		/* Ties: the manual (8.6.3) describes a sequential scan
		 * i=0..15 taking the minimum, so the lowest index wins -
		 * which the strict > below implements. */
		if (min_distance > distance)
		{
			index = (u8)k;
			min_distance = distance;
		}
	}

	return index;
}

void ipu_vq(const macroblock_rgb16 *rgb16, u8 *indx4, const rgb16_t *clut)
{
	int i, j;

	for (i = 0; i < 16; i++)
		for (j = 0; j < 8; j++)
			indx4[i * 8 + j] =
				(u8)((closest_index(rgb16, clut, i, 2 * j + 1) << 4)
				   |  closest_index(rgb16, clut, i, 2 * j));
}
#endif
