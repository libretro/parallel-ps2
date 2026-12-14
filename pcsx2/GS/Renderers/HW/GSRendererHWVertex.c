/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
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

/* The hardware renderer's per-vertex passes over a draw, before it goes to
 * the GPU (GSRendererHW::Lines2Sprites, ExpandLineIndices,
 * RoundSpriteOffset, SnapSpriteEdges, as they were in C++):
 * - lines or sprites as quads: two triangles a sprite, six indices;
 * - line indices as the quads the GPU draws lines with;
 * - sprite texture coordinates moved inside the texels the GS samples;
 * - sprite edges moved onto the native pixel boundaries the GS covers.
 * tests/gshwvertex holds each to that C++ on random draws. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include <limits.h>
#include <string.h>

#include "GSRendererHWState.h"
#include "../Common/GSSpriteGrid.h"
#include "GSSpriteSnap.h"
#include "../../gs_vector.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"
#include "../../GSDrawQuery.h"

/* (a trace vertex's four floats, as the other C views them) */
#define HWV_V4F(v) ((gs_rectf*)&(v))
/* (bit 3 of the trace's filter: what IsLinear() reads) */
#define HWV_LINEAR(r) (((r)->gs.m_vt.m_filter.value >> 3) & 1u)

/* --- Lines2Sprites ------------------------------------------------------ */

void gs_hw_lines_to_sprites(gs_renderer_hw* r)
{
	struct gs_state* s = &r->gs;
	/* Each sprite made a quad takes twice the space: a draw of lines or
	 * sprites flushes at a quarter or half of what the buffer holds.
	 * The vertices are packed and indexed in order. */
	const int predivide_q = s->PRIM->TME && !s->PRIM->FST && s->m_vt.m_accurate_stq;

	if (s->m_vertex.next >= 2)
	{
		const u32 count = s->m_vertex.next;
		int i = (int)count * 2 - 4;
		const union gs_vertex* sv = &s->m_vertex.buff[count - 2];
		union gs_vertex* q        = &s->m_vertex.buff[count * 2 - 4];
		u16* RESTRICT index       = &s->m_index.buff[count * 3 - 6];
		/* Sprites are flat shaded: the provoking vertex is no matter. */
		const gs_vec4i indices = gs_v4i_set16(0, 1, 2, 1, 2, 3, 0, 0);
		const gs_vec4i one     = gs_v4i_fset(1.0f);

		for (; i >= 0; i -= 4, sv -= 2, q -= 4, index -= 6)
		{
			/* Each vertex is two vectors, m[0] = [S T | RGBA Q] and
			 * m[1] = [XY Z | UV FOG] (X word 0 of m[1], U word 4, S dword 0
			 * of m[0]): the field merges and the X / S / U swaps are blends. */
			const gs_vec4i a0 = sv[0].m[0];
			const gs_vec4i a1 = sv[0].m[1];
			const gs_vec4i b0 = sv[1].m[0];
			const gs_vec4i b1 = sv[1].m[1];
			gs_vec4i A0, B0, A1, B1, this_indices;
			int high;

			if (predivide_q)
			{
				const gs_vec4i Q   = GS_V4I_SHUFFLE32(b0, 0xff);
				const gs_vec4i st  = gs_v4i_fdiv(gs_v4i_upl64v(a0, b0), Q);
				/* v1 keeps its RGBA; both vertices get Q = 1.0f */
				const gs_vec4i bq1 = GS_V4I_BLEND32(b0, one, 8);
				A0 = GS_V4I_BLEND32(st, bq1, 12);
				B0 = GS_V4I_BLEND32(GS_V4I_SHUFFLE32(st, 0xee), bq1, 12);
			}
			else
			{
				A0 = GS_V4I_BLEND32(a0, b0, 12); /* v0 takes v1's RGBAQ */
				B0 = b0;
			}
			A1 = GS_V4I_BLEND32(a1, b1, 10); /* v0 takes v1's Z and FOG */
			B1 = b1;

			q[0].m[0] = A0; /* q[0] = v0 */
			q[0].m[1] = A1;
			q[1].m[0] = GS_V4I_BLEND32(A0, B0, 1);    /* q[1] = v0 with v1's S... */
			q[1].m[1] = GS_V4I_BLEND16(A1, B1, 0x11); /* ...X and U */
			q[2].m[0] = GS_V4I_BLEND32(B0, A0, 1);    /* q[2] = v1 with v0's S... */
			q[2].m[1] = GS_V4I_BLEND16(B1, A1, 0x11); /* ...X and U */
			q[3].m[0] = B0; /* q[3] = v1 */
			q[3].m[1] = B1;

			this_indices = gs_v4i_add16(gs_v4i_set16(i, i, i, i, i, i, i, i), indices);
			high         = GS_V4I_EXTRACT32(this_indices, 2);
			gs_v4i_storel(index, this_indices);
			memcpy(&index[4], &high, sizeof(high));
		}

		s->m_vertex.head = s->m_vertex.tail = s->m_vertex.next = count * 2;
		s->m_index.tail  = count * 3;
	}
}

/* --- ExpandLineIndices -------------------------------------------------- */

/* Each line's two indices, times four, become the six of its quad: the
 * eight indices a0 b0 a1 b1 a2 b2 a3 b3 of four lines make
 *   a0 a0+1 b0+2 a0+1 b0+2 b0+3  a1 ...
 * SSSE3 does it with a byte shuffle (and NEON with tbl). The core outside
 * its tiers is built for SSE2, where the shuffle would be a loop: there it
 * is chosen from the CPU at each call, between the SSSE3 shuffle built for
 * it alone and SSE2's word shuffles. */
static const u8 hwv_line_mask0[16] = { 0, 1, 0, 1, 2, 3, 0, 1, 2, 3, 2, 3, 4, 5, 4, 5 };
static const u8 hwv_line_mask1[16] = { 6, 7, 4, 5, 6, 7, 6, 7, 8, 9, 8, 9, 10, 11, 8, 9 };
static const u8 hwv_line_mask2[16] = { 10, 11, 10, 11, 12, 13, 12, 13, 14, 15, 12, 13, 14, 15, 14, 15 };

#if defined(GS_VEC_X86) && !defined(GS_VEC_CAN_SSE41) && !defined(__SSSE3__)
#if defined(__GNUC__) || defined(__clang__)
#include <tmmintrin.h>
#define HWV_SSSE3_FN __attribute__((target("ssse3")))
#define HWV_HAVE_SSSE3_FN 1
#elif defined(_MSC_VER)
/* (MSVC takes SSSE3 intrinsics without /arch) */
#define HWV_SSSE3_FN
#define HWV_HAVE_SSSE3_FN 1
#endif
#include "common/CpuFeatures.h"
#define HWV_LINES_SSE2 1
#endif

#define HWV_LINE_LOWS                                                      \
	const gs_vec4i low0 = gs_v4i_set16(0, 1, 2, 1, 2, 3, 0, 1);            \
	const gs_vec4i low1 = gs_v4i_set16(2, 1, 2, 3, 0, 1, 2, 1);            \
	const gs_vec4i low2 = gs_v4i_set16(2, 3, 0, 1, 2, 1, 2, 3)

#ifdef HWV_LINES_SSE2
/* in: a0 b0 a1 b1 | a2 b2 a3 b3, each 16 bits */
static void hwv_expand_lines_sse2(const u16* end, const u16* read, u16* write)
{
	HWV_LINE_LOWS;

	while (read > end)
	{
		__m128i in, o0, o1, o2;
		read -= 8;
		write -= 8 * 3;

		in = _mm_slli_epi16(_mm_load_si128((const __m128i*)read), 2);
		/* a0 a0 b0 a0 | b0 b0 a1 a1 */
		o0 = _mm_unpacklo_epi64(_mm_shufflelo_epi16(in, _MM_SHUFFLE(0, 1, 0, 0)),
		                        _mm_shufflelo_epi16(in, _MM_SHUFFLE(2, 2, 1, 1)));
		/* b1 a1 b1 b1 | a2 a2 b2 a2 */
		o1 = _mm_shufflehi_epi16(_mm_shufflelo_epi16(in, _MM_SHUFFLE(3, 3, 2, 3)),
		                         _MM_SHUFFLE(0, 1, 0, 0));
		/* b2 b2 a3 a3 | b3 a3 b3 b3 */
		o2 = _mm_unpackhi_epi64(_mm_shufflehi_epi16(in, _MM_SHUFFLE(2, 2, 1, 1)),
		                        _mm_shufflehi_epi16(in, _MM_SHUFFLE(3, 3, 2, 3)));
		gs_v4i_store(write + 0, gs_v4i_or(o0, low0));
		gs_v4i_store(write + 8, gs_v4i_or(o1, low1));
		gs_v4i_store(write + 16, gs_v4i_or(o2, low2));
	}
}
#endif

#if !defined(HWV_LINES_SSE2) || defined(HWV_HAVE_SSSE3_FN)
#ifdef HWV_LINES_SSE2
/* (named for its instruction set: built for it alone, called when the CPU
 * has it; tests/sse2baseline holds the rest of the shared build to SSE2) */
#define hwv_expand_lines_shuffle8 hwv_expand_lines_ssse3
#define HWV_SHUFFLE8(v, m) _mm_shuffle_epi8((v), (m))
HWV_SSSE3_FN
#else
#define HWV_SHUFFLE8(v, m) gs_v4i_shuffle8((v), (m))
#endif
static void hwv_expand_lines_shuffle8(const u16* end, const u16* read, u16* write)
{
	const gs_vec4i mask0 = gs_v4i_loadu(hwv_line_mask0);
	const gs_vec4i mask1 = gs_v4i_loadu(hwv_line_mask1);
	const gs_vec4i mask2 = gs_v4i_loadu(hwv_line_mask2);
	HWV_LINE_LOWS;

	while (read > end)
	{
		gs_vec4i in;
		read -= 8;
		write -= 8 * 3;

		in = GS_V4I_SLL16(gs_v4i_load(read), 2);
		gs_v4i_store(write + 0, gs_v4i_or(HWV_SHUFFLE8(in, mask0), low0));
		gs_v4i_store(write + 8, gs_v4i_or(HWV_SHUFFLE8(in, mask1), low1));
		gs_v4i_store(write + 16, gs_v4i_or(HWV_SHUFFLE8(in, mask2), low2));
	}
}
#undef HWV_SHUFFLE8
#endif

void gs_hw_expand_line_indices(gs_renderer_hw* r)
{
	struct gs_state* s           = &r->gs;
	const u32 process_count      = (s->m_index.tail + 7) / 8 * 8;
	const u32 expansion_factor   = 3;
	u16* const end               = s->m_index.buff;
	u16* read                    = s->m_index.buff + process_count;
	u16* write                   = s->m_index.buff + process_count * expansion_factor;

	s->m_index.tail *= expansion_factor;

#if defined(HWV_LINES_SSE2) && defined(HWV_HAVE_SSSE3_FN)
	if (CPU_HAS_SSSE3)
		hwv_expand_lines_shuffle8(end, read, write);
	else
		hwv_expand_lines_sse2(end, read, write);
#elif defined(HWV_LINES_SSE2)
	hwv_expand_lines_sse2(end, read, write);
#else
	hwv_expand_lines_shuffle8(end, read, write);
#endif
}

/* --- RoundSpriteOffset -------------------------------------------------- */

/* The texel coordinate at a fraction alpha of the way from t0 to t1, down
 * to a whole texel. alpha comes from hwv_alpha0 / hwv_alpha1, which divide
 * by the sprite's width or height: a degenerate sprite makes that zero and
 * alpha infinite or NaN, so t is narrowed saturating (MathUtils.h), the same
 * on every host. */
static u16 hwv_interpolate_uv(float alpha, int t0, int t1)
{
	const float t = (1.0f - alpha) * t0 + alpha * t1;
	return (u16)((u16)f32_to_s32_sat(t) & ~0xF); /* cheap rounding */
}

static float hwv_alpha0(int L, int X0)
{
	const int x = (X0 + 15) & ~0xF; /* round up */
	return (float)(x - X0) / (float)L;
}

static float hwv_alpha1(int L, int X0, int X1)
{
	/* round down; -1 because the right pixel is not in the primitive, so
	 * 0x100 gives 0 */
	const int x = (X1 - 1) & ~0xF;
	return (float)(x - X0) / (float)L;
}

#if defined(_MSC_VER)
#define HWV_INLINE static __forceinline
#elif defined(__GNUC__)
#define HWV_INLINE static __inline__ __attribute__((always_inline))
#else
#define HWV_INLINE static
#endif

/* The texture coordinates of each sprite moved inside the texels the GS
 * samples at its first and last pixels (a constant `linear`: each caller
 * below is the template it was) */
HWV_INLINE void hwv_round_sprite_offset(gs_renderer_hw* r, int linear)
{
	struct gs_state* s = &r->gs;
	const u32 count    = s->m_vertex.next;
	union gs_vertex* v = &s->m_vertex.buff[0];
	u32 i;

	for (i = 0; i < count; i += 2)
	{
		/* The first and last texels' coordinates (native, with a linear
		 * filter) */
		const int ox    = s->m_context->XYOFFSET.OFX;
		const int X0    = v[i].f.XYZ.X - ox;
		const int X1    = v[i + 1].f.XYZ.X - ox;
		const int Lx    = (v[i + 1].f.XYZ.X - v[i].f.XYZ.X);
		const float ax0 = hwv_alpha0(Lx, X0);
		const float ax1 = hwv_alpha1(Lx, X0, X1);
		const u16 tx0   = hwv_interpolate_uv(ax0, v[i].f.U, v[i + 1].f.U);
		const u16 tx1   = hwv_interpolate_uv(ax1, v[i].f.U, v[i + 1].f.U);

		const int oy    = s->m_context->XYOFFSET.OFY;
		const int Y0    = v[i].f.XYZ.Y - oy;
		const int Y1    = v[i + 1].f.XYZ.Y - oy;
		const int Ly    = (v[i + 1].f.XYZ.Y - v[i].f.XYZ.Y);
		const float ay0 = hwv_alpha0(Ly, Y0);
		const float ay1 = hwv_alpha1(Ly, Y0, Y1);
		const u16 ty0   = hwv_interpolate_uv(ay0, v[i].f.V, v[i + 1].f.V);
		const u16 ty1   = hwv_interpolate_uv(ay1, v[i].f.V, v[i + 1].f.V);

		/* The rounded new coordinates keep sampling inside the texture.
		 * Bilinear cannot be made right this way (a slight change of the
		 * interpolation can trigger a discard with alpha testing); the
		 * simple correction below fixes the bad cases of a few 2D games. */
		if (linear)
		{
			const int Lu = v[i + 1].f.U - v[i].f.U;
			/* (32 from Taisho Mononoke) */
			if ((Lu > 0) && (Lu <= (Lx + 32)))
				v[i + 1].f.U -= 8;
		}
		else if (tx0 <= tx1)
		{
			v[i].f.U     = tx0;
			v[i + 1].f.U = (u16)(tx1 + 16);
		}
		else
		{
			v[i].f.U     = (u16)(tx0 + 15);
			v[i + 1].f.U = tx1;
		}

		if (linear)
		{
			const int Lv = v[i + 1].f.V - v[i].f.V;
			if ((Lv > 0) && (Lv <= (Ly + 32)))
				v[i + 1].f.V -= 8;
		}
		else if (ty0 <= ty1)
		{
			v[i].f.V     = ty0;
			v[i + 1].f.V = (u16)(ty1 + 16);
		}
		else
		{
			v[i].f.V     = (u16)(ty0 + 15);
			v[i + 1].f.V = ty1;
		}
	}
}

void gs_hw_round_sprite_offset_linear(gs_renderer_hw* r) { hwv_round_sprite_offset(r, 1); }
void gs_hw_round_sprite_offset_nearest(gs_renderer_hw* r) { hwv_round_sprite_offset(r, 0); }

/* --- SnapSpriteEdges ---------------------------------------------------- */

/* A sprite covers the native pixels whose positions its edges enclose
 * (rows ceil(y0) to ceil(y1) - 1), with its texture coordinates taken at
 * those positions; drawn scaled, its fragments would cover from the
 * scaled edges instead, leaving part of a native pixel out or in at each
 * edge. The edges move to the native pixel boundary the GS covers from,
 * the coordinates along the sprite's own line (carried as floats, since a
 * sixteenth of a texel would not hold the shifted value), so every
 * fragment samples where the GS does and the draw's extent is the GS's. */
void gs_hw_snap_sprite_edges(gs_renderer_hw* r, bool centre_linear, bool target_copy)
{
	struct gs_state* s  = &r->gs;
	const u32 count     = s->m_vertex.next & ~1u;
	union gs_vertex* v  = s->m_vertex.buff;
	const int ox        = s->m_context->XYOFFSET.OFX;
	const int oy        = s->m_context->XYOFFSET.OFY;
	const float tw      = (float)(16 << r->hw.m_cached_ctx.TEX0.TW);
	const float th      = (float)(16 << r->hw.m_cached_ctx.TEX0.TH);
	const int tme       = s->PRIM->TME;
	const int fst       = s->PRIM->FST;
	const int nearest   = tme && !HWV_LINEAR(r);
	gs_vec4i lo         = gs_v4i_set32(INT_MAX);
	gs_vec4i hi         = gs_v4i_set32(INT_MIN);
	u32 i;

	/* Independent native-pixel snapping breaks a continuous enlarged copy
	 * grid's texture phase. Keep the original edges and draw ordering. */
	if (target_copy && fst && !r->hw.m_field_rows && count == s->m_vertex.next && s->m_vertex.tail == s->m_vertex.next &&
		s->m_index.tail == s->m_vertex.next && gs_sprite_grid(v, s->m_index.buff, count))
		return;

	for (i = 0; i < count; i += 2)
	{
		union gs_vertex* a = &v[i];
		union gs_vertex* b = &v[i + 1];
		float s0, s1, t0, t1, q0, q1;
		const int x0  = (int)a->f.XYZ.X - ox;
		const int x1  = (int)b->f.XYZ.X - ox;
		const int nx0 = gs_sprite_snap_edge(a->f.XYZ.X, ox) - ox;
		const int nx1 = gs_sprite_snap_edge(b->f.XYZ.X, ox) - ox;
		int y0, y1, ny0, ny1;

		if (fst)
		{
			s0 = (float)a->f.U;
			s1 = (float)b->f.U;
			t0 = (float)a->f.V;
			t1 = (float)b->f.V;
			q0 = q1 = 1.0f;
		}
		else
		{
			s0 = a->f.ST.S;
			s1 = b->f.ST.S;
			t0 = a->f.ST.T;
			t1 = b->f.ST.T;
			q0 = a->f.RGBAQ.Q;
			q1 = b->f.RGBAQ.Q;
		}

		if (x0 != x1)
		{
			const float f0 = (float)(nx0 - x0) / (float)(x1 - x0);
			const float f1 = (float)(nx1 - x1) / (float)(x1 - x0);
			const float ds = s1 - s0;
			const float dq = q1 - q0;
			s0 += f0 * ds;
			s1 += f1 * ds;
			q0 += f0 * dq;
			q1 += f1 * dq;
			a->f.XYZ.X = (u16)(nx0 + ox);
			b->f.XYZ.X = (u16)(nx1 + ox);
		}

		y0 = (int)a->f.XYZ.Y - oy;
		y1 = (int)b->f.XYZ.Y - oy;
		if (r->hw.m_field_rows)
		{
			ny0 = gs_sprite_snap_edge_half(a->f.XYZ.Y, oy) - oy;
			ny1 = gs_sprite_snap_edge_half(b->f.XYZ.Y, oy) - oy;
		}
		else
		{
			ny0 = gs_sprite_snap_edge(a->f.XYZ.Y, oy) - oy;
			ny1 = gs_sprite_snap_edge(b->f.XYZ.Y, oy) - oy;
		}
		if (y0 != y1)
		{
			const float f0 = (float)(ny0 - y0) / (float)(y1 - y0);
			const float f1 = (float)(ny1 - y1) / (float)(y1 - y0);
			const float dt = t1 - t0;
			const float dq = q1 - q0;
			t0 += f0 * dt;
			t1 += f1 * dt;
			q0 += f0 * dq;
			q1 += f1 * dq;
			a->f.XYZ.Y = (u16)(ny0 + oy);
			b->f.XYZ.Y = (u16)(ny1 + oy);
		}

		/* Sampled nearest, the texel boundaries move onto the pixel
		 * boundaries where the sprite steps whole texels (GSSpriteSnap.c). */
		if (nearest && q0 == q1)
		{
			/* Texels a unit of the coordinate: 1/16 texel with UV, the
			 * texture's size with ST over Q. */
			const float ku = fst ? (1.0f / 16.0f) : (tw / 16.0f) / q0;
			const float kv = fst ? (1.0f / 16.0f) : (th / 16.0f) / q0;
			const float dx = (nx0 < nx1) ? gs_sprite_fit_nearest(s0 * ku, s1 * ku, nx0, nx1)
			                             : gs_sprite_fit_nearest(s1 * ku, s0 * ku, nx1, nx0);
			const float dy = (ny0 < ny1) ? gs_sprite_fit_nearest(t0 * kv, t1 * kv, ny0, ny1)
			                             : gs_sprite_fit_nearest(t1 * kv, t0 * kv, ny1, ny0);
			s0 += dx / ku;
			s1 += dx / ku;
			t0 += dy / kv;
			t1 += dy / kv;
		}

		/* Magnified through the filter, each pixel's fragments centre on
		 * the pixel's position (GSSpriteSnap.c). */
		if (centre_linear && q0 == q1)
		{
			const float ds = gs_sprite_centre_linear(s0, s1, nx0, nx1);
			const float dt = gs_sprite_centre_linear(t0, t1, ny0, ny1);
			s0 += ds;
			s1 += ds;
			t0 += dt;
			t1 += dt;
		}

		if (tme)
		{
			if (fst)
			{
				s0 /= tw;
				s1 /= tw;
				t0 /= th;
				t1 /= th;
			}
			a->f.ST.S    = s0;
			a->f.ST.T    = t0;
			a->f.RGBAQ.Q = q0;
			b->f.ST.S    = s1;
			b->f.ST.T    = t1;
			b->f.RGBAQ.Q = q1;
		}

		{
			const gs_vec4i p0 = gs_v4i_set4(nx0, ny0, nx0, ny0);
			const gs_vec4i p1 = gs_v4i_set4(nx1, ny1, nx1, ny1);
			lo = gs_v4i_min_i32(gs_v4i_min_i32(lo, p0), p1);
			hi = gs_v4i_max_i32(gs_v4i_max_i32(hi, p0), p1);
		}
	}

	if (count == 0)
		return;

	/* The extent the draw now has: from the first native pixel to the one
	 * before the far edge. */
	{
		const gs_vec4i box = gs_v4i_upl64v(lo, hi);
		int b[4];
		gs_vec4i rr;
		gs_v4i_storeu(b, box);
		HWV_V4F(s->m_vt.m_min.p)->x = (float)b[0] * (1.0f / 16.0f);
		HWV_V4F(s->m_vt.m_min.p)->y = (float)b[1] * (1.0f / 16.0f);
		HWV_V4F(s->m_vt.m_max.p)->x = (float)b[2] * (1.0f / 16.0f);
		HWV_V4F(s->m_vt.m_max.p)->y = (float)b[3] * (1.0f / 16.0f);
		rr = GS_V4I_SRA32(box, 4);
		/* an empty extent grows by one, so it is not empty */
		s->m_r = gs_v4i_blend8(rr, gs_v4i_add32(rr, gs_v4i_set4(0, 0, 1, 1)),
			gs_v4i_eq32(GS_V4I_SHUFFLE32(rr, 0x44), GS_V4I_SHUFFLE32(rr, 0xee)));
	}
	r->hw.m_sprite_edges_snapped = true;
}

/* The draw as one sprite over rect (unscaled pixels), its texture
 * coordinates uv_rect (texels; over size when the draw uses STQ), the
 * colour, depth and fog of its last vertex, and the scissor given; the
 * trace and the draw's rect, list and overlap follow it
 * (GSRendererHW::ReplaceVerticesWithSprite) */
void gs_hw_replace_vertices_with_sprite_uv(gs_renderer_hw* r, const gs_recti* rect, const gs_recti* uv_rect,
	const gs_point* size, const gs_recti* scissor)
{
	struct gs_state* s           = &r->gs;
	union gs_vertex* v           = s->m_vertex.buff;
	const GIFRegXYOFFSET* xyof   = &s->m_context->XYOFFSET;
	struct gs_vertex_trace* vt   = &s->m_vt;
	gs_rectf* mn                 = HWV_V4F(vt->m_min.p);
	gs_rectf* mx                 = HWV_V4F(vt->m_max.p);
	gs_rectf* tmn                = HWV_V4F(vt->m_min.t);
	gs_rectf* tmx                = HWV_V4F(vt->m_max.t);
	s32* cmn                     = (s32*)&vt->m_min.c;
	u32 rgba;
	int i;

	/* (positions in 12.4, as the registers have them) */
	v[0].f.XYZ.X = (u16)(xyof->OFX + ((u32)rect->x << 4));
	v[0].f.XYZ.Y = (u16)(xyof->OFY + ((u32)rect->y << 4));
	v[0].f.XYZ.Z = v[1].f.XYZ.Z;
	memcpy(&v[0].f.RGBAQ, &v[1].f.RGBAQ, sizeof(v[0].f.RGBAQ));
	v[0].f.FOG   = v[1].f.FOG;

	v[1].f.XYZ.X = (u16)(xyof->OFX + ((u32)rect->z << 4));
	v[1].f.XYZ.Y = (u16)(xyof->OFY + ((u32)rect->w << 4));

	if (s->PRIM->FST)
	{
		v[0].f.U = (u16)((u32)uv_rect->x << 4);
		v[0].f.V = (u16)((u32)uv_rect->y << 4);
		v[1].f.U = (u16)((u32)uv_rect->z << 4);
		v[1].f.V = (u16)((u32)uv_rect->w << 4);
	}
	else
	{
		v[0].f.ST.S = (float)uv_rect->x / (float)size->x;
		v[0].f.ST.T = (float)uv_rect->y / (float)size->y;
		v[1].f.ST.S = (float)uv_rect->z / (float)size->x;
		v[1].f.ST.T = (float)uv_rect->w / (float)size->y;
	}

	/* the trace, of the sprite */
	mn->x  = (float)rect->x;
	mn->y  = (float)rect->y;
	mn->z  = (float)v[0].f.XYZ.Z;
	mx->x  = (float)rect->z;
	mx->y  = (float)rect->w;
	mx->z  = (float)v[0].f.XYZ.Z;
	tmn->x = (float)uv_rect->x;
	tmn->y = (float)uv_rect->y;
	tmx->x = (float)uv_rect->z;
	tmx->y = (float)uv_rect->w;
	rgba   = v[0].w[2];
	for (i = 0; i < 4; i++)
		cmn[i] = (s32)((rgba >> (i * 8)) & 0xFFu);
	vt->m_max.c = vt->m_min.c;
	/* colour, Z and fog constant */
	vt->m_eq.value |= GS_VT_EQ_RGBA | GS_VT_EQ_Z | (1u << 19);

	s->m_vertex.head = s->m_vertex.tail = s->m_vertex.next = 2;
	s->m_index.tail  = 2;

	memcpy(&s->m_r, rect, sizeof(*rect));
	memcpy(&s->m_context->scissor.in, scissor, sizeof(*scissor));
	vt->m_primclass = GS_SPRITE_CLASS;

	s->m_drawlist.count = 0;
	s->m_prim_overlap   = GS_OVERLAP_NO;
}

void gs_hw_replace_vertices_with_sprite(gs_renderer_hw* r, const gs_recti* rect, const gs_point* size)
{
	/* (rect may be the draw's own: it is read before the draw's rect is
	 * written, and that write is of its own value) */
	gs_hw_replace_vertices_with_sprite_uv(r, rect, rect, size, rect);
}
