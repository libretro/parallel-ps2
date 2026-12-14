/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWVertex.c replaces, as GSRendererHW.cpp had it
 * (Lines2Sprites, ExpandLineIndices, RoundSpriteOffset with its helpers,
 * SnapSpriteEdges), kept as it was: the bodies are the class's, made free
 * functions of the C state, their members its fields. */
#include "common/Pcsx2Defs.h"
#include <limits.h>
#include <string.h>
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSSpriteSnap.h"

#define m_vertex (r->gs.m_vertex)
#define m_index (r->gs.m_index)
#define PRIM (r->gs.PRIM)
#define m_vt (r->gs.m_vt)
#define m_context (r->gs.m_context)
#define m_r (r->gs.m_r)
#define m_cached_ctx (r->hw.m_cached_ctx)
#define m_field_rows (r->hw.m_field_rows)
#define m_sprite_edges_snapped (r->hw.m_sprite_edges_snapped)

static u16 Interpolate_UV(float alpha, int t0, int t1)
{
	const float t = (1.0f - alpha) * t0 + alpha * t1;
	/* alpha comes from alpha0/alpha1, which divide by the sprite's width
	 * or height; a degenerate sprite makes that zero and alpha infinite or
	 * NaN. Narrowing straight to u16 is undefined then, and unsigned makes
	 * it worse than the signed case -- the hosts disagree not only on an
	 * infinity (0 against 0xffff) but on a small negative t, which a float
	 * represents perfectly well and u16 cannot (0xffff against 0). */
	return static_cast<u16>(f32_to_s32_sat(t)) & ~0xF; // cheap rounding
}

static float alpha0(int L, int X0, int X1)
{
	const int x = (X0 + 15) & ~0xF; // Round up
	return static_cast<float>(x - X0) / static_cast<float>(L);
}

static float alpha1(int L, int X0, int X1)
{
	const int x = (X1 - 1) & ~0xF; // Round down. Note -1 because right pixel isn't included in primitive so 0x100 must return 0.
	return static_cast<float>(x - X0) / static_cast<float>(L);
}

extern "C" void ref_lines_to_sprites(gs_renderer_hw* r)
{
	/* Each sprite made a quad takes twice the space: a draw of lines or
	 * sprites flushes at a quarter or half of what the buffer holds. */

	// assume vertices are tightly packed and sequentially indexed (it should be the case)
	const bool predivide_q = PRIM->TME && !PRIM->FST && m_vt.m_accurate_stq;

	if (m_vertex.next >= 2)
	{
		const u32 count = m_vertex.next;

		int i = static_cast<int>(count) * 2 - 4;
		GSVertex* s = &m_vertex.buff[count - 2];
		GSVertex* q = &m_vertex.buff[count * 2 - 4];
		u16* RESTRICT index = &m_index.buff[count * 3 - 6];

		// Sprites are flat shaded, so the provoking vertex doesn't matter here.
		constexpr GSVector4i indices = GSVector4i::cxpr16(0, 1, 2, 1, 2, 3, 0, 0);

		for (; i >= 0; i -= 4, s -= 2, q -= 4, index -= 6)
		{
			// Keep all four vertex halves in vector registers and express the
			// field merges and the X/S/U swaps as dword/word blends. The
			// previous field-by-field form mutated two stack copies of
			// GSVertex through mixed u16/float accesses, forcing ~50 stack
			// spill ops per iteration of this per-primitive loop.
			//
			// Layout reminder: m[0] = [S T | RGBA Q], m[1] = [XY Z | UV FOG];
			// X is word 0 of m[1], U is word 4, S is dword 0 of m[0].
			const GSVector4i a0(s[0].m[0]);
			const GSVector4i a1(s[0].m[1]);
			const GSVector4i b0(s[1].m[0]);
			const GSVector4i b1(s[1].m[1]);

			GSVector4i A0, B0;
			if (predivide_q)
			{
				const GSVector4 Q = GSVector4::cast(b0).wwww();
				const GSVector4 st = GSVector4::cast(a0).upld(GSVector4::cast(b0)) / Q;
				// v1 keeps its RGBA; both vertices get Q = 1.0f
				const GSVector4i bq1 = b0.blend32<8>(GSVector4i::cast(GSVector4(1.0f)));
				A0 = GSVector4i::cast(st).blend32<12>(bq1);
				B0 = GSVector4i::cast(st.zwzw()).blend32<12>(bq1);
			}
			else
			{
				A0 = a0.blend32<12>(b0); // v0 takes v1's RGBAQ
				B0 = b0;
			}
			const GSVector4i A1 = a1.blend32<10>(b1); // v0 takes v1's Z and FOG
			const GSVector4i B1 = b1;

			GSVector4i* RESTRICT qv = (GSVector4i*)q;
			qv[0] = A0;                    // q[0] = v0
			qv[1] = A1;
			qv[2] = A0.blend32<1>(B0);     // q[1] = v0 with v1's S...
			qv[3] = A1.blend16<0x11>(B1);  // ...X and U
			qv[4] = B0.blend32<1>(A0);     // q[2] = v1 with v0's S...
			qv[5] = B1.blend16<0x11>(A1);  // ...X and U
			qv[6] = B0;                    // q[3] = v1
			qv[7] = B1;

			const GSVector4i this_indices = GSVector4i::broadcast16(i).add16(indices);
			const int high = this_indices.extract32<2>();
			GSVector4i::storel(index, this_indices);
			memcpy(&index[4], &high, sizeof(high));
		}

		m_vertex.head = m_vertex.tail = m_vertex.next = count * 2;
		m_index.tail = count * 3;
	}
}

extern "C" void ref_expand_line_indices(gs_renderer_hw* r)
{
	const u32 process_count = (m_index.tail + 7) / 8 * 8;
	const u32 expansion_factor = 3;
	m_index.tail *= expansion_factor;
	GSVector4i* end = reinterpret_cast<GSVector4i*>(m_index.buff);
	GSVector4i* read = reinterpret_cast<GSVector4i*>(m_index.buff + process_count);
	GSVector4i* write = reinterpret_cast<GSVector4i*>(m_index.buff + process_count * expansion_factor);

	constexpr GSVector4i mask0 = GSVector4i::cxpr8(0, 1, 0, 1, 2, 3, 0, 1, 2, 3, 2, 3, 4, 5, 4, 5);
	constexpr GSVector4i mask1 = GSVector4i::cxpr8(6, 7, 4, 5, 6, 7, 6, 7, 8, 9, 8, 9, 10, 11, 8, 9);
	constexpr GSVector4i mask2 = GSVector4i::cxpr8(10, 11, 10, 11, 12, 13, 12, 13, 14, 15, 12, 13, 14, 15, 14, 15);

	constexpr GSVector4i low0 = GSVector4i::cxpr16(0, 1, 2, 1, 2, 3, 0, 1);
	constexpr GSVector4i low1 = GSVector4i::cxpr16(2, 1, 2, 3, 0, 1, 2, 1);
	constexpr GSVector4i low2 = GSVector4i::cxpr16(2, 3, 0, 1, 2, 1, 2, 3);

	while (read > end)
	{
		read -= 1;
		write -= expansion_factor;

		const GSVector4i in = read->sll16<2>();
		write[0] = in.shuffle8(mask0) | low0;
		write[1] = in.shuffle8(mask1) | low1;
		write[2] = in.shuffle8(mask2) | low2;
	}
}

template <bool linear>
static void ref_round_sprite_offset_t(gs_renderer_hw* r)
{
	const u32 count = m_vertex.next;
	GSVertex* v = &m_vertex.buff[0];

	for (u32 i = 0; i < count; i += 2)
	{
		// Performance note: if it had any impact on perf, someone would port it to SSE (AKA GSVector)

		// Compute the coordinate of first and last texels (in native with a linear filtering)
		const int ox = m_context->XYOFFSET.OFX;
		const int X0 = v[i].XYZ.X - ox;
		const int X1 = v[i + 1].XYZ.X - ox;
		const int Lx = (v[i + 1].XYZ.X - v[i].XYZ.X);
		const float ax0 = alpha0(Lx, X0, X1);
		const float ax1 = alpha1(Lx, X0, X1);
		const u16 tx0 = Interpolate_UV(ax0, v[i].U, v[i + 1].U);
		const u16 tx1 = Interpolate_UV(ax1, v[i].U, v[i + 1].U);

		const int oy = m_context->XYOFFSET.OFY;
		const int Y0 = v[i].XYZ.Y - oy;
		const int Y1 = v[i + 1].XYZ.Y - oy;
		const int Ly = (v[i + 1].XYZ.Y - v[i].XYZ.Y);
		const float ay0 = alpha0(Ly, Y0, Y1);
		const float ay1 = alpha1(Ly, Y0, Y1);
		const u16 ty0 = Interpolate_UV(ay0, v[i].V, v[i + 1].V);
		const u16 ty1 = Interpolate_UV(ay1, v[i].V, v[i + 1].V);

#if 1
		// Use rounded value of the newly computed texture coordinate. It ensures
		// that sampling will remains inside texture boundary
		//
		// Note for bilinear: by definition it will never work correctly! A sligh modification
		// of interpolation migth trigger a discard (with alpha testing)
		// Let's use something simple that correct really bad case (for a couple of 2D games).
		// I hope it won't create too much glitches.
		if (linear)
		{
			const int Lu = v[i + 1].U - v[i].U;
			// Note 32 is based on taisho-mononoke
			if ((Lu > 0) && (Lu <= (Lx + 32)))
			{
				v[i + 1].U -= 8;
			}
		}
		else
		{
			if (tx0 <= tx1)
			{
				v[i].U = tx0;
				v[i + 1].U = tx1 + 16;
			}
			else
			{
				v[i].U = tx0 + 15;
				v[i + 1].U = tx1;
			}
		}
#endif
#if 1
		if (linear)
		{
			const int Lv = v[i + 1].V - v[i].V;
			if ((Lv > 0) && (Lv <= (Ly + 32)))
			{
				v[i + 1].V -= 8;
			}
		}
		else
		{
			if (ty0 <= ty1)
			{
				v[i].V = ty0;
				v[i + 1].V = ty1 + 16;
			}
			else
			{
				v[i].V = ty0 + 15;
				v[i + 1].V = ty1;
			}
		}
#endif

	}
}

extern "C" void ref_snap_sprite_edges(gs_renderer_hw* r, bool centre_linear)
{
	const u32 count = m_vertex.next & ~1u;
	GSVertex* v = m_vertex.buff;
	const int ox = m_context->XYOFFSET.OFX;
	const int oy = m_context->XYOFFSET.OFY;
	const float tw = (float)(16 << m_cached_ctx.TEX0.TW);
	const float th = (float)(16 << m_cached_ctx.TEX0.TH);
	const int tme = PRIM->TME;
	const int fst = PRIM->FST;
	const int nearest = tme && !m_vt.IsLinear();
	GSVector4i lo = GSVector4i(INT_MAX);
	GSVector4i hi = GSVector4i(INT_MIN);
	u32 i;

	for (i = 0; i < count; i += 2)
	{
		GSVertex* a = &v[i];
		GSVertex* b = &v[i + 1];
		float s0, s1, t0, t1, q0, q1;
		const int x0 = (int)a->XYZ.X - ox;
		const int x1 = (int)b->XYZ.X - ox;
		const int nx0 = gs_sprite_snap_edge(a->XYZ.X, ox) - ox;
		const int nx1 = gs_sprite_snap_edge(b->XYZ.X, ox) - ox;
		int y0, y1, ny0, ny1;

		if (fst)
		{
			s0 = (float)a->U;
			s1 = (float)b->U;
			t0 = (float)a->V;
			t1 = (float)b->V;
			q0 = q1 = 1.0f;
		}
		else
		{
			s0 = a->ST.S;
			s1 = b->ST.S;
			t0 = a->ST.T;
			t1 = b->ST.T;
			q0 = a->RGBAQ.Q;
			q1 = b->RGBAQ.Q;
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
			a->XYZ.X = (u16)(nx0 + ox);
			b->XYZ.X = (u16)(nx1 + ox);
		}

		y0 = (int)a->XYZ.Y - oy;
		y1 = (int)b->XYZ.Y - oy;
		if (m_field_rows)
		{
			ny0 = gs_sprite_snap_edge_half(a->XYZ.Y, oy) - oy;
			ny1 = gs_sprite_snap_edge_half(b->XYZ.Y, oy) - oy;
		}
		else
		{
			ny0 = gs_sprite_snap_edge(a->XYZ.Y, oy) - oy;
			ny1 = gs_sprite_snap_edge(b->XYZ.Y, oy) - oy;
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
			a->XYZ.Y = (u16)(ny0 + oy);
			b->XYZ.Y = (u16)(ny1 + oy);
		}

		/* Sampled nearest, the texel boundaries move onto the pixel
		 * boundaries where the sprite steps whole texels (GSSpriteSnap.c). */
		if (nearest && q0 == q1)
		{
			/* Texels a unit of the coordinate: 1/16 texel with UV, the
			 * texture's size with ST over Q. */
			const float ku = fst ? (1.0f / 16.0f) : (tw / 16.0f) / q0;
			const float kv = fst ? (1.0f / 16.0f) : (th / 16.0f) / q0;
			const float dx = (nx0 < nx1) ? gs_sprite_fit_nearest(s0 * ku, s1 * ku, nx0, nx1) : gs_sprite_fit_nearest(s1 * ku, s0 * ku, nx1, nx0);
			const float dy = (ny0 < ny1) ? gs_sprite_fit_nearest(t0 * kv, t1 * kv, ny0, ny1) : gs_sprite_fit_nearest(t1 * kv, t0 * kv, ny1, ny0);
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
			a->ST.S = s0;
			a->ST.T = t0;
			a->RGBAQ.Q = q0;
			b->ST.S = s1;
			b->ST.T = t1;
			b->RGBAQ.Q = q1;
		}

		{
			const GSVector4i p0 = GSVector4i(nx0, ny0, nx0, ny0);
			const GSVector4i p1 = GSVector4i(nx1, ny1, nx1, ny1);
			lo = lo.min_i32(p0).min_i32(p1);
			hi = hi.max_i32(p0).max_i32(p1);
		}
	}

	if (count == 0)
		return;

	/* The extent the draw now has: from the first native pixel to the one
	 * before the far edge. */
	{
		const GSVector4i box = lo.upl64(hi);
		m_vt.m_min.p.x = (float)box.x * (1.0f / 16.0f);
		m_vt.m_min.p.y = (float)box.y * (1.0f / 16.0f);
		m_vt.m_max.p.x = (float)box.z * (1.0f / 16.0f);
		m_vt.m_max.p.y = (float)box.w * (1.0f / 16.0f);
		m_r = box.sra32(4);
		m_r = m_r.blend8(m_r + GSVector4i::cxpr(0, 0, 1, 1), (m_r.xyxy() == m_r.zwzw()));
	}
	m_sprite_edges_snapped = true;
}

extern "C" void ref_round_sprite_offset_linear(gs_renderer_hw* r) { ref_round_sprite_offset_t<true>(r); }
extern "C" void ref_round_sprite_offset_nearest(gs_renderer_hw* r) { ref_round_sprite_offset_t<false>(r); }
