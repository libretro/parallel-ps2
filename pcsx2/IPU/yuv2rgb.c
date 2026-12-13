/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2016  PCSX2 Dev Team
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

/* IPU-correct yuv conversions by Pseudonym */
/* SSE2 Implementation by Pseudonym */

#include "../../common/VectorIntrin.h"

#include "ipu_macroblock.h"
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

/* The IPU's colour space conversion conforms to ITU-R Recommendation BT.601 if anyone wants to make a */
/* faster or "more accurate" implementation, but this is the precise documented integer method used by */
/* the hardware and is fast enough with SSE2. */
/*
 * Per pixel, with Y, Cb, Cr the 8-bit samples:
 *
 *   lum = (0x95  * (Y  - 16))  / 64      no clamp of Y - 16 at zero
 *   rcr = (0xcc  * (Cr - 128)) / 64      every / 64 truncates toward
 *   gcr = (-0x68 * (Cr - 128)) / 64      zero, so a negative term
 *   gcb = (-0x32 * (Cb - 128)) / 64      rounds up
 *   bcb = (0x102 * (Cb - 128)) / 64
 *   R = clamp((lum + rcr + 1) >> 1), G = clamp((lum + gcr + gcb + 1) >> 1),
 *   B = clamp((lum + bcb + 1) >> 1)
 *
 * The no-clamp and truncation are what the hardware does (PCSX2/pcsx2#15315,
 * with readings taken on a PS2); flooring and clamping Y - 16 were off by
 * one in dark and desaturated areas.
 *
 * The vector paths:
 *  - Chroma: multiply |(C - 128) << 8| as u16 and put the sign back after,
 *    which truncates. C = 0 gives -32768, whose magnitude only fits as
 *    u16. The green coefficients are negative: their magnitudes are used
 *    and the green term is subtracted from luma.
 *  - Luma: the same unsigned multiply of Y << 8 the old code used, but
 *    with IPU_Y_ROUND (83) in the low byte rather than 0, which adds
 *    83 * 596 / 65536 = 0.7548 before the floor:
 *        t = floor(149 * Y / 64 + 0.7548)
 *    149 * Y / 64 moves in steps of 1/64, so that is floor(149 * Y / 64 +
 *    0.75) = floor(149 * (Y - 16) / 64) + 1 + 37, the + 1 being the
 *    final rounding's. For Y >= 16 that floor is the truncation; for
 *    Y < 16 the quotient is never whole (|Y - 16| < 64, 149 odd), so
 *    truncation is one more, and t <= 35 exactly there (t is 35 at
 *    Y = 15, 38 at Y = 16). So lum + 1 = t - 37 + (t < 37), and the
 *    - 37 is folded into the chroma terms, once per two rows.
 *  - Pixels stay in order: Y is widened low/high half rather than
 *    split even/odd, and each chroma term is doubled across its pixel
 *    pair once per two rows, so nothing has to be re-interleaved.
 *
 * The CSC's alpha thresholds and sign flip are applied here too, on the
 * R, G, B byte vectors before they are interleaved, rather than as
 * separate passes over the finished macroblock. Per pixel, in order:
 *   max(R, G, B) < TH0          -> R = G = B = A = 0
 *   else max(R, G, B) < TH1     -> A = 0x40
 *   sgn                         -> R, G, B ^= 0x80
 * TH0/TH1 are 9 bits; 0 never matches and 256 or more always does.
 *
 * For RGB16 output the dither and 5:5:5:1 pack happen here as well, so
 * the 1 KiB RGB32 macroblock is never written just to be read back:
 *   R, G, B += the 4x4 matrix entry for the pixel (-4..3), clamped
 *   RGB16 = R >> 3 | (G >> 3) << 5 | (B >> 3) << 10 | (A == 0x40) << 15
 * ipu_dither() stays for PACK, whose RGB32 comes from the bitstream.
 */

#define IPU_Y_BIAS    16
#define IPU_C_BIAS    128
#define IPU_Y_COEFF   0x95	/* 1.1640625 */
#define IPU_GCR_COEFF (-0x68)	/* -0.8125 */
#define IPU_GCB_COEFF (-0x32)	/* -0.390625 */
#define IPU_RCR_COEFF 0xcc	/* 1.59375 */
#define IPU_BCB_COEFF 0x102	/* 2.015625 */
/* Luma's low byte and the bias it leaves for the chroma terms, see above */
#define IPU_Y_ROUND       83
#define IPU_Y_BIAS_FOLDED 37

#if _M_SSE >= 0x200
#elif (defined(_M_ARM64) || defined(__aarch64__))
/* High half of an unsigned 16x16 product, as _mm_mulhi_epu16 */
#define IPU_MULHI_U16(a, b) vuzp2q_u16( \
	vreinterpretq_u16_u32(vmull_u16(vget_low_u16(a), vget_low_u16(b))), \
	vreinterpretq_u16_u32(vmull_high_u16((a), (b))))
/* (m ^ s) - s: negate where s is -1 */
#define IPU_APPLY_SIGN(m, s) vsubq_s16(veorq_s16((m), (s)), (s))
#else
/* p / 64 truncated toward zero; spelled out because C89 leaves the
 * rounding of a negative quotient to the implementation. */
static PCSX2_INLINE s32 ipu_csc_div64(s32 p)
{
	return p < 0 ? -((-p) >> 6) : (p >> 6);
}
#endif

/* Row class y & 3 of the dither matrix, as a saturating add and a
 * saturating subtract per pixel (never both non-zero), repeating every
 * four pixels:
 *   { -4, 0, -3, 1 }, { 2, -2, 3, -1 }, { -3, 1, -4, 0 }, { 3, -1, 2, -2 } */
static const u8 ipu_csc16_dither_add[4][16] = {
	{ 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1 },
	{ 2, 0, 3, 0, 2, 0, 3, 0, 2, 0, 3, 0, 2, 0, 3, 0 },
	{ 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0 },
	{ 3, 0, 2, 0, 3, 0, 2, 0, 3, 0, 2, 0, 3, 0, 2, 0 }
};
static const u8 ipu_csc16_dither_sub[4][16] = {
	{ 4, 0, 3, 0, 4, 0, 3, 0, 4, 0, 3, 0, 4, 0, 3, 0 },
	{ 0, 2, 0, 1, 0, 2, 0, 1, 0, 2, 0, 1, 0, 2, 0, 1 },
	{ 3, 0, 4, 0, 3, 0, 4, 0, 3, 0, 4, 0, 3, 0, 4, 0 },
	{ 0, 1, 0, 2, 0, 1, 0, 2, 0, 1, 0, 2, 0, 1, 0, 2 }
};

/* One of rgb32_out / rgb16_out is set; the two entry points below inline
 * this with a constant, so the per-row choice folds away. */
static __fi void yuv2rgb_kernel(const macroblock_8 *mb8_in,
                                macroblock_rgb32 *rgb32_out,
                                macroblock_rgb16 *rgb16_out,
                                int sgn, const u16 *thresh, int dte)
{
	int n;
	int m;
	const int csc_post = sgn || thresh[0] || thresh[1];
#if _M_SSE >= 0x200 || (defined(_M_ARM64) || defined(__aarch64__))
	/* max(R, G, B) < TH as max(R, G, B) - (TH - 1) == 0, saturating;
	 * the enable byte drops TH = 0 */
	const u8 csc_th0_lim = (u8)(thresh[0] > 0xff ? 0xff : thresh[0] - 1);
	const u8 csc_th1_lim = (u8)(thresh[1] > 0xff ? 0xff : thresh[1] - 1);
	const u8 csc_th0_en  = thresh[0] ? 0xff : 0;
	const u8 csc_th1_en  = thresh[1] ? 0xff : 0;
	const u8 csc_sgn     = sgn ? 0x80 : 0;
#endif
#if _M_SSE >= 0x200 /* SSE2 codepath */
	const __m128i zero = _mm_setzero_si128();
	const __m128i th0_lim = _mm_set1_epi8((s8)csc_th0_lim);
	const __m128i th1_lim = _mm_set1_epi8((s8)csc_th1_lim);
	const __m128i th0_en  = _mm_set1_epi8((s8)csc_th0_en);
	const __m128i th1_en  = _mm_set1_epi8((s8)csc_th1_en);
	const __m128i sgn_bits = _mm_set1_epi8((s8)csc_sgn);
	/* 0x80 ^ 0xc0 = 0x40, the half-transparent alpha */
	const __m128i alpha_th1 = _mm_set1_epi8((s8)0xc0);
	/* RGB16 pack masks, see the store */
	const __m128i pack_1f = _mm_set1_epi8(0x1f);
	const __m128i pack_e0 = _mm_set1_epi8((s8)0xe0);
	const __m128i pack_03 = _mm_set1_epi8(0x03);
	const __m128i pack_7c = _mm_set1_epi8(0x7c);
	const __m128i pack_a40 = _mm_set1_epi8(0x40);
	const __m128i pack_80 = _mm_set1_epi8((s8)0x80);
	const __m128i c_bias = _mm_set1_epi8((s8)(IPU_C_BIAS));
	const __m128i y_round = _mm_set1_epi8(IPU_Y_ROUND);
	const __m128i y_bias_folded = _mm_set1_epi16(IPU_Y_BIAS_FOLDED);
	/* Alpha is 0x80, the same constant as the chroma bias; the
	 * threshold stuff is done later. */
	const __m128i alpha = c_bias;

	const __m128i y_coefficient = _mm_set1_epi16((s16)(IPU_Y_COEFF << 2));
	const __m128i gcr_coefficient = _mm_set1_epi16((s16)((-IPU_GCR_COEFF) << 2));
	const __m128i gcb_coefficient = _mm_set1_epi16((s16)((-IPU_GCB_COEFF) << 2));
	const __m128i rcr_coefficient = _mm_set1_epi16((s16)(IPU_RCR_COEFF << 2));
	const __m128i bcb_coefficient = _mm_set1_epi16((s16)(IPU_BCB_COEFF << 2));

	for (n = 0; n < 8; ++n) {
		__m128i cb = _mm_loadl_epi64((const __m128i *)(&mb8_in->Cb[n][0]));
		__m128i cr = _mm_loadl_epi64((const __m128i *)(&mb8_in->Cr[n][0]));
		__m128i cb_mag, cr_mag, rc, gc, bc, gcr, gcb;
		__m128i rc_lo, rc_hi, gc_lo, gc_hi, bc_lo, bc_hi;
#if _M_SSE < 0x401
		__m128i cb_sign, cr_sign;
#endif

		/* (Cb - 128) << 8, (Cr - 128) << 8 */
		cb = _mm_unpacklo_epi8(zero, _mm_xor_si128(cb, c_bias));
		cr = _mm_unpacklo_epi8(zero, _mm_xor_si128(cr, c_bias));

#if _M_SSE >= 0x401 /* SSSE3 abs/sign */
		cb_mag = _mm_abs_epi16(cb);
		cr_mag = _mm_abs_epi16(cr);
		rc  = _mm_sign_epi16(_mm_mulhi_epu16(cr_mag, rcr_coefficient), cr);
		gcr = _mm_sign_epi16(_mm_mulhi_epu16(cr_mag, gcr_coefficient), cr);
		gcb = _mm_sign_epi16(_mm_mulhi_epu16(cb_mag, gcb_coefficient), cb);
		bc  = _mm_sign_epi16(_mm_mulhi_epu16(cb_mag, bcb_coefficient), cb);
#else
		/* -1 where C < 128; (m ^ s) - s negates there */
		cb_sign = _mm_srai_epi16(cb, 15);
		cr_sign = _mm_srai_epi16(cr, 15);
		cb_mag = _mm_sub_epi16(_mm_xor_si128(cb, cb_sign), cb_sign);
		cr_mag = _mm_sub_epi16(_mm_xor_si128(cr, cr_sign), cr_sign);
		rc  = _mm_mulhi_epu16(cr_mag, rcr_coefficient);
		gcr = _mm_mulhi_epu16(cr_mag, gcr_coefficient);
		gcb = _mm_mulhi_epu16(cb_mag, gcb_coefficient);
		bc  = _mm_mulhi_epu16(cb_mag, bcb_coefficient);
		rc  = _mm_sub_epi16(_mm_xor_si128(rc,  cr_sign), cr_sign);
		gcr = _mm_sub_epi16(_mm_xor_si128(gcr, cr_sign), cr_sign);
		gcb = _mm_sub_epi16(_mm_xor_si128(gcb, cb_sign), cb_sign);
		bc  = _mm_sub_epi16(_mm_xor_si128(bc,  cb_sign), cb_sign);
#endif
		/* the luma bias rides here; gc is minus the green term */
		rc = _mm_sub_epi16(rc, y_bias_folded);
		bc = _mm_sub_epi16(bc, y_bias_folded);
		gc = _mm_add_epi16(_mm_add_epi16(gcr, gcb), y_bias_folded);

		/* one chroma sample per pixel pair */
		rc_lo = _mm_unpacklo_epi16(rc, rc);
		rc_hi = _mm_unpackhi_epi16(rc, rc);
		gc_lo = _mm_unpacklo_epi16(gc, gc);
		gc_hi = _mm_unpackhi_epi16(gc, gc);
		bc_lo = _mm_unpacklo_epi16(bc, bc);
		bc_hi = _mm_unpackhi_epi16(bc, bc);

		for (m = 0; m < 2; ++m) {
			const __m128i y = _mm_load_si128((const __m128i *)(&mb8_in->Y[n * 2 + m][0]));
			__m128i y_lo, y_hi, r, g, b, a, rg, ba;

			/* Y << 8 | IPU_Y_ROUND for pixels 0-7, then 8-15 */
			y_lo = _mm_unpacklo_epi8(y_round, y);
			y_hi = _mm_unpackhi_epi8(y_round, y);

			/* lum + 1 + 37, see the top of the file */
			y_lo = _mm_mulhi_epu16(y_lo, y_coefficient);
			y_hi = _mm_mulhi_epu16(y_hi, y_coefficient);
			y_lo = _mm_sub_epi16(y_lo, _mm_cmplt_epi16(y_lo, y_bias_folded));
			y_hi = _mm_sub_epi16(y_hi, _mm_cmplt_epi16(y_hi, y_bias_folded));

			/* (lum + term + 1) >> 1, clamped by the pack; the sums
			 * stay well inside s16 */
			r = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(y_lo, rc_lo), 1),
			                     _mm_srai_epi16(_mm_add_epi16(y_hi, rc_hi), 1));
			g = _mm_packus_epi16(_mm_srai_epi16(_mm_sub_epi16(y_lo, gc_lo), 1),
			                     _mm_srai_epi16(_mm_sub_epi16(y_hi, gc_hi), 1));
			b = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(y_lo, bc_lo), 1),
			                     _mm_srai_epi16(_mm_add_epi16(y_hi, bc_hi), 1));

			a = alpha;
			if (csc_post)
			{
				const __m128i mx = _mm_max_epu8(_mm_max_epu8(r, g), b);
				const __m128i z = _mm_and_si128(th0_en,
					_mm_cmpeq_epi8(_mm_subs_epu8(mx, th0_lim), zero));
				const __m128i h = _mm_and_si128(th1_en,
					_mm_cmpeq_epi8(_mm_subs_epu8(mx, th1_lim), zero));
				a = _mm_andnot_si128(z, _mm_xor_si128(a, _mm_and_si128(h, alpha_th1)));
				r = _mm_xor_si128(_mm_andnot_si128(z, r), sgn_bits);
				g = _mm_xor_si128(_mm_andnot_si128(z, g), sgn_bits);
				b = _mm_xor_si128(_mm_andnot_si128(z, b), sgn_bits);
			}

			if (rgb16_out)
			{
				__m128i *out = (__m128i *)(&rgb16_out->c[n * 2 + m][0]);
				__m128i lo8, hi8;

				if (dte)
				{
					const int row = (n * 2 + m) & 3;
					const __m128i d_add = _mm_loadu_si128((const __m128i *)ipu_csc16_dither_add[row]);
					const __m128i d_sub = _mm_loadu_si128((const __m128i *)ipu_csc16_dither_sub[row]);
					r = _mm_subs_epu8(_mm_adds_epu8(r, d_add), d_sub);
					g = _mm_subs_epu8(_mm_adds_epu8(g, d_add), d_sub);
					b = _mm_subs_epu8(_mm_adds_epu8(b, d_add), d_sub);
				}

				/* Each pixel's two bytes, built on the byte vectors; the
				 * 16-bit shifts' spill into the neighbouring byte is
				 * masked off every time.
				 *   low:  R >> 3 | (G & 0x38) << 2
				 *   high: G >> 6 | (B & 0xf8) >> 1 | (A == 0x40) << 7 */
				lo8 = _mm_or_si128(_mm_and_si128(_mm_srli_epi16(r, 3), pack_1f),
				                   _mm_and_si128(_mm_slli_epi16(g, 2), pack_e0));
				hi8 = _mm_or_si128(_mm_and_si128(_mm_srli_epi16(g, 6), pack_03),
				                   _mm_and_si128(_mm_srli_epi16(b, 1), pack_7c));
				if (csc_post) /* otherwise A is 0x80 throughout */
					hi8 = _mm_or_si128(hi8, _mm_and_si128(_mm_cmpeq_epi8(a, pack_a40), pack_80));

				_mm_store_si128(out + 0, _mm_unpacklo_epi8(lo8, hi8));
				_mm_store_si128(out + 1, _mm_unpackhi_epi8(lo8, hi8));
			}
			else
			{
				__m128i *out = (__m128i *)(&rgb32_out->c[n * 2 + m][0]);

				/* RGBA quads */
				rg = _mm_unpacklo_epi8(r, g);
				ba = _mm_unpacklo_epi8(b, a);
				_mm_store_si128(out + 0, _mm_unpacklo_epi16(rg, ba));
				_mm_store_si128(out + 1, _mm_unpackhi_epi16(rg, ba));
				rg = _mm_unpackhi_epi8(r, g);
				ba = _mm_unpackhi_epi8(b, a);
				_mm_store_si128(out + 2, _mm_unpacklo_epi16(rg, ba));
				_mm_store_si128(out + 3, _mm_unpackhi_epi16(rg, ba));
			}
		}
	}
#elif (defined(_M_ARM64) || defined(__aarch64__)) /* ARM64 codepath */
	const int8x8_t c_bias = vdup_n_s8((s8)(IPU_C_BIAS));
	const uint8x16_t y_round = vdupq_n_u8(IPU_Y_ROUND);
	const int16x8_t y_bias_folded = vdupq_n_s16(IPU_Y_BIAS_FOLDED);
	const uint8x16_t alpha = vdupq_n_u8(IPU_C_BIAS);
	const uint8x16_t th0_lim = vdupq_n_u8(csc_th0_lim);
	const uint8x16_t th1_lim = vdupq_n_u8(csc_th1_lim);
	const uint8x16_t th0_en  = vdupq_n_u8(csc_th0_en);
	const uint8x16_t th1_en  = vdupq_n_u8(csc_th1_en);
	const uint8x16_t sgn_bits = vdupq_n_u8(csc_sgn);
	/* 0x80 ^ 0xc0 = 0x40, the half-transparent alpha */
	const uint8x16_t alpha_th1 = vdupq_n_u8(0xc0);
	const uint8x16_t pack_a40 = vdupq_n_u8(0x40);

	const uint16x8_t y_coefficient = vdupq_n_u16((u16)(IPU_Y_COEFF << 2));
	const uint16x8_t gcr_coefficient = vdupq_n_u16((u16)((-IPU_GCR_COEFF) << 2));
	const uint16x8_t gcb_coefficient = vdupq_n_u16((u16)((-IPU_GCB_COEFF) << 2));
	const uint16x8_t rcr_coefficient = vdupq_n_u16((u16)(IPU_RCR_COEFF << 2));
	const uint16x8_t bcb_coefficient = vdupq_n_u16((u16)(IPU_BCB_COEFF << 2));

	for (n = 0; n < 8; ++n)
	{
		int8x8_t cb8, cr8;
		int16x8_t cb, cr, cb_sign, cr_sign;
		uint16x8_t cb_mag, cr_mag;
		int16x8_t rc, gc, bc, gcr, gcb;
		int16x8_t rc_lo, rc_hi, gc_lo, gc_hi, bc_lo, bc_hi;

		/* (Cb - 128) << 8, (Cr - 128) << 8 */
		cb8 = veor_s8(vld1_s8((const s8 *)(&mb8_in->Cb[n][0])), c_bias);
		cr8 = veor_s8(vld1_s8((const s8 *)(&mb8_in->Cr[n][0])), c_bias);
		cb = vshll_n_s8(cb8, 8);
		cr = vshll_n_s8(cr8, 8);

		cb_sign = vshrq_n_s16(cb, 15);
		cr_sign = vshrq_n_s16(cr, 15);
		/* vabsq wraps -32768 to itself, which is 32768 as u16 */
		cb_mag = vreinterpretq_u16_s16(vabsq_s16(cb));
		cr_mag = vreinterpretq_u16_s16(vabsq_s16(cr));

		/* trunc(coeff * (C - 128) / 64), see the top of the file */
		rc  = IPU_APPLY_SIGN(vreinterpretq_s16_u16(IPU_MULHI_U16(cr_mag, rcr_coefficient)), cr_sign);
		gcr = IPU_APPLY_SIGN(vreinterpretq_s16_u16(IPU_MULHI_U16(cr_mag, gcr_coefficient)), cr_sign);
		gcb = IPU_APPLY_SIGN(vreinterpretq_s16_u16(IPU_MULHI_U16(cb_mag, gcb_coefficient)), cb_sign);
		bc  = IPU_APPLY_SIGN(vreinterpretq_s16_u16(IPU_MULHI_U16(cb_mag, bcb_coefficient)), cb_sign);
		/* the luma bias rides here; gc is minus the green term */
		rc  = vsubq_s16(rc, y_bias_folded);
		bc  = vsubq_s16(bc, y_bias_folded);
		gc  = vaddq_s16(vaddq_s16(gcr, gcb), y_bias_folded);

		/* one chroma sample per pixel pair */
		rc_lo = vzip1q_s16(rc, rc);
		rc_hi = vzip2q_s16(rc, rc);
		gc_lo = vzip1q_s16(gc, gc);
		gc_hi = vzip2q_s16(gc, gc);
		bc_lo = vzip1q_s16(bc, bc);
		bc_hi = vzip2q_s16(bc, bc);

		for (m = 0; m < 2; ++m)
		{
			const uint8x16_t y = vld1q_u8(&mb8_in->Y[n * 2 + m][0]);
			int16x8_t y_lo, y_hi;
			uint8x16x4_t rgba;

			/* (Y << 8 | IPU_Y_ROUND) * coeff for pixels 0-7, then 8-15:
			 * lum + 1 + 37, see the top of the file */
			y_lo = vreinterpretq_s16_u16(IPU_MULHI_U16(vreinterpretq_u16_u8(vzip1q_u8(y_round, y)), y_coefficient));
			y_hi = vreinterpretq_s16_u16(IPU_MULHI_U16(vreinterpretq_u16_u8(vzip2q_u8(y_round, y)), y_coefficient));
			y_lo = vsubq_s16(y_lo, vreinterpretq_s16_u16(vcltq_s16(y_lo, y_bias_folded)));
			y_hi = vsubq_s16(y_hi, vreinterpretq_s16_u16(vcltq_s16(y_hi, y_bias_folded)));

			/* (lum + term + 1) >> 1, clamped by the narrow; the sums
			 * stay well inside s16 */
			rgba.val[0] = vcombine_u8(vqshrun_n_s16(vaddq_s16(y_lo, rc_lo), 1),
			                          vqshrun_n_s16(vaddq_s16(y_hi, rc_hi), 1));
			rgba.val[1] = vcombine_u8(vqshrun_n_s16(vsubq_s16(y_lo, gc_lo), 1),
			                          vqshrun_n_s16(vsubq_s16(y_hi, gc_hi), 1));
			rgba.val[2] = vcombine_u8(vqshrun_n_s16(vaddq_s16(y_lo, bc_lo), 1),
			                          vqshrun_n_s16(vaddq_s16(y_hi, bc_hi), 1));
			rgba.val[3] = alpha;
			if (csc_post)
			{
				const uint8x16_t mx = vmaxq_u8(vmaxq_u8(rgba.val[0], rgba.val[1]), rgba.val[2]);
				const uint8x16_t z = vandq_u8(th0_en, vceqzq_u8(vqsubq_u8(mx, th0_lim)));
				const uint8x16_t h = vandq_u8(th1_en, vceqzq_u8(vqsubq_u8(mx, th1_lim)));
				rgba.val[3] = vbicq_u8(veorq_u8(alpha, vandq_u8(h, alpha_th1)), z);
				rgba.val[0] = veorq_u8(vbicq_u8(rgba.val[0], z), sgn_bits);
				rgba.val[1] = veorq_u8(vbicq_u8(rgba.val[1], z), sgn_bits);
				rgba.val[2] = veorq_u8(vbicq_u8(rgba.val[2], z), sgn_bits);
			}

			if (rgb16_out)
			{
				uint8x16x2_t px16;

				if (dte)
				{
					const int row = (n * 2 + m) & 3;
					const uint8x16_t d_add = vld1q_u8(ipu_csc16_dither_add[row]);
					const uint8x16_t d_sub = vld1q_u8(ipu_csc16_dither_sub[row]);
					rgba.val[0] = vqsubq_u8(vqaddq_u8(rgba.val[0], d_add), d_sub);
					rgba.val[1] = vqsubq_u8(vqaddq_u8(rgba.val[1], d_add), d_sub);
					rgba.val[2] = vqsubq_u8(vqaddq_u8(rgba.val[2], d_add), d_sub);
				}

				/* low byte  R >> 3, G >> 3 inserted at bit 5;
				 * high byte G >> 6, B >> 3 inserted at bit 2, then
				 * (A == 0x40) inserted at bit 7 */
				px16.val[0] = vsliq_n_u8(vshrq_n_u8(rgba.val[0], 3), vshrq_n_u8(rgba.val[1], 3), 5);
				px16.val[1] = vsliq_n_u8(vshrq_n_u8(rgba.val[1], 6), vshrq_n_u8(rgba.val[2], 3), 2);
				if (csc_post) /* otherwise A is 0x80 throughout */
					px16.val[1] = vsliq_n_u8(px16.val[1], vceqq_u8(rgba.val[3], pack_a40), 7);

				/* the interleaving store pairs the bytes into pixels */
				vst2q_u8((u8 *)(&rgb16_out->c[n * 2 + m][0]), px16);
			}
			else
			{
				/* the interleaving store writes the RGBA quads */
				vst4q_u8((u8 *)(&rgb32_out->c[n * 2 + m][0]), rgba);
			}
		}
	}
#else /* Reference C implementation */
	int y, x;
	const macroblock_8 *mb8 = mb8_in;

	(void)n;
	(void)m;

	for (y = 0; y < 16; y++)
		for (x = 0; x < 16; x++)
		{
			s32 lum = ipu_csc_div64(IPU_Y_COEFF * ((s32)mb8->Y[y][x] - IPU_Y_BIAS));
			s32 rcr = ipu_csc_div64(IPU_RCR_COEFF * ((s32)mb8->Cr[y>>1][x>>1] - IPU_C_BIAS));
			s32 gcr = ipu_csc_div64(IPU_GCR_COEFF * ((s32)mb8->Cr[y>>1][x>>1] - IPU_C_BIAS));
			s32 gcb = ipu_csc_div64(IPU_GCB_COEFF * ((s32)mb8->Cb[y>>1][x>>1] - IPU_C_BIAS));
			s32 bcb = ipu_csc_div64(IPU_BCB_COEFF * ((s32)mb8->Cb[y>>1][x>>1] - IPU_C_BIAS));

			s32 r = pcsx2_max_i(0, pcsx2_min_i(255, (lum + rcr + 1) >> 1));
			s32 g = pcsx2_max_i(0, pcsx2_min_i(255, (lum + gcr + gcb + 1) >> 1));
			s32 b = pcsx2_max_i(0, pcsx2_min_i(255, (lum + bcb + 1) >> 1));
			s32 a = 0x80;

			if (csc_post)
			{
				const s32 mx = pcsx2_max_i(r, pcsx2_max_i(g, b));
				if (mx < (s32)thresh[0])
					r = g = b = a = 0;
				else if (mx < (s32)thresh[1])
					a = 0x40;
				if (sgn)
				{
					r ^= 0x80;
					g ^= 0x80;
					b ^= 0x80;
				}
			}

			if (rgb16_out)
			{
				if (dte)
				{
					const s32 d = (s32)ipu_csc16_dither_add[y & 3][x & 3]
					            - (s32)ipu_csc16_dither_sub[y & 3][x & 3];
					r = pcsx2_max_i(0, pcsx2_min_i(255, r + d));
					g = pcsx2_max_i(0, pcsx2_min_i(255, g + d));
					b = pcsx2_max_i(0, pcsx2_min_i(255, b + d));
				}
				rgb16_out->c[y][x].r = (u16)(r >> 3);
				rgb16_out->c[y][x].g = (u16)(g >> 3);
				rgb16_out->c[y][x].b = (u16)(b >> 3);
				rgb16_out->c[y][x].a = (u16)(a == 0x40);
			}
			else
			{
				rgb32_out->c[y][x].r = (u8)r;
				rgb32_out->c[y][x].g = (u8)g;
				rgb32_out->c[y][x].b = (u8)b;
				rgb32_out->c[y][x].a = (u8)a;
			}
		}
#endif
}

void yuv2rgb_csc(const macroblock_8 *mb8, macroblock_rgb32 *rgb32,
                 int sgn, const u16 *thresh)
{
	yuv2rgb_kernel(mb8, rgb32, NULL, sgn, thresh, 0);
}

void yuv2rgb_csc16(const macroblock_8 *mb8, macroblock_rgb16 *rgb16,
                   int sgn, const u16 *thresh, int dte)
{
	yuv2rgb_kernel(mb8, NULL, rgb16, sgn, thresh, dte);
}

void yuv2rgb(const macroblock_8 *mb8, macroblock_rgb32 *rgb32)
{
	static const u16 no_thresh[2] = { 0, 0 };
	yuv2rgb_csc(mb8, rgb32, 0, no_thresh);
}
