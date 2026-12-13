/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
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

/* The hardware renderer's draws on the CPU: small sprites copied straight
 * into local memory (SwSpriteRender), and whole draws through the
 * software rasterizer of the tier the CPU takes (GSRendererHWMultiISA.c). */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <memalign.h>

#include "GSRendererHWState.h"
#include "GSHWLowBankSprites.h"
#include "../../GSPsm.h"
#include "../../gs_vector.h"
#include "../SW/GSRasterizer.h"
#include "common/CpuFeatures.h"

/* How far the sprite's texture coordinates may be off its texture's size
 * and its own for SwSpriteRender, in texels */
#define SSR_UV_TOLERANCE 1.0f

void gs_renderer_hw_cpu_init(gs_renderer_hw* r)
{
	gs_hw_state* hw = &r->hw;
	size_t i;

#ifdef MULTI_ISA_SHARED_COMPILATION
	if (CPU_HAS_AVX2)
	{
		hw->SwPrimRender = gs_renderer_hw_sw_prim_render_isa_avx2;
		gs_renderer_hw_sw_rasterizer_make_isa_avx2(r);
	}
	else if (CPU_HAS_AVX)
	{
		hw->SwPrimRender = gs_renderer_hw_sw_prim_render_isa_avx;
		gs_renderer_hw_sw_rasterizer_make_isa_avx(r);
	}
	else
	{
		hw->SwPrimRender = gs_renderer_hw_sw_prim_render_isa_sse4;
		gs_renderer_hw_sw_rasterizer_make_isa_sse4(r);
	}
#else
	hw->SwPrimRender = gs_renderer_hw_sw_prim_render_isa_native;
	gs_renderer_hw_sw_rasterizer_make_isa_native(r);
#endif

	/* the largest draw: every vertex the state holds, rounded up to the
	 * pair the conversion writes */
	hw->m_sw_vertex_capacity = (GS_STATE_VERTEX_CAPACITY + 1) & ~1u;
	hw->m_sw_vertex_buffer = (GSVertexSW*)memalign_alloc(32, sizeof(GSVertexSW) * hw->m_sw_vertex_capacity);
	if (!hw->m_sw_vertex_buffer)
		hw->m_sw_vertex_capacity = 0;

	gs_sw_texture_room_acquire();
	hw->m_sw_room = true;
	for (i = 0; i < C89_ARRAY_SIZE(hw->m_sw_texture); i++)
		hw->m_sw_texture[i] = gs_sw_texture_new_empty();
}

bool gs_renderer_hw_sw_prim_render(gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer)
{
	return r->hw.SwPrimRender(r, invalidate_tc, add_ee_transfer);
}

bool gs_renderer_hw_is_low_bank_sprite_data(const gs_renderer_hw* r)
{
#ifdef ARCH_ARM64
	/* The hardware renderer's software vertex conversion is x86-only. */
	(void)r;
	return false;
#else
	const struct gs_state* s = &r->gs;
	const gs_drawing_context* c = s->m_context;
	int left = 2048, top = 2048, right = 0, bottom = 0;
	union gs_v4i_view clip;
	unsigned i;
	if (!r->hw.m_low_bank_sprites_ready || s->m_vt.m_primclass != GS_SPRITE_CLASS || !s->m_vertex.next ||
		!gs_hw_low_bank_sprite_bounds(GS_STATE_LM(s)->m_vm_bytes, c->FRAME.U64,
			s->PRIM->U64, c->TEST.U64, c->ZBUF.U64, s->m_draw_env->SCANMSK.U64,
			0, 0, 64, 1))
		return false;
	/* m_r belongs to the previous draw at the early CPU dispatch point.
	 * Derive a conservative footprint from this draw's actual vertices. */
	for (i = 0; i < s->m_vertex.next; i++)
	{
		const union gs_vertex* v = &s->m_vertex.buff[i];
		const int x = (int)v->f.XYZ.X - (int)c->XYOFFSET.OFX;
		const int y = (int)v->f.XYZ.Y - (int)c->XYOFFSET.OFY;
		const int x0 = x >= 0 ? x / 16 : -((-x + 15) / 16);
		const int y0 = y >= 0 ? y / 16 : -((-y + 15) / 16);
		const int x1 = x >= 0 ? (x + 15) / 16 : -((-x) / 16);
		const int y1 = y >= 0 ? (y + 15) / 16 : -((-y) / 16);
		if (x0 < left) left = x0;
		if (x1 > right) right = x1;
		if (y0 < top) top = y0;
		if (y1 > bottom) bottom = y1;
	}
	clip.v = c->scissor.in;
	if (left < clip.i32[0]) left = clip.i32[0];
	if (top < clip.i32[1]) top = clip.i32[1];
	if (right > clip.i32[2]) right = clip.i32[2];
	if (bottom > clip.i32[3]) bottom = clip.i32[3];
	return gs_hw_low_bank_sprite_bounds(GS_STATE_LM(s)->m_vm_bytes, c->FRAME.U64,
		s->PRIM->U64, c->TEST.U64, c->ZBUF.U64, s->m_draw_env->SCANMSK.U64,
		left, top, right, bottom) != 0;
#endif
}

void gs_renderer_hw_sw_release(gs_renderer_hw* r)
{
	gs_hw_state* hw = &r->hw;
	size_t i;

	memalign_free(hw->m_sw_vertex_buffer);
	hw->m_sw_vertex_buffer = NULL;
	hw->m_sw_vertex_capacity = 0;
	for (i = 0; i < C89_ARRAY_SIZE(hw->m_sw_texture); i++)
	{
		gs_sw_texture_free(hw->m_sw_texture[i]);
		hw->m_sw_texture[i] = NULL;
	}
	if (hw->m_sw_room)
		gs_sw_texture_room_release();
	hw->m_sw_room = false;
	if (hw->m_sw_rasterizer)
		hw->m_sw_rasterizer_destroy(hw->m_sw_rasterizer);
	hw->m_sw_rasterizer = NULL;
}

/* -------------------------------------------------------------------------- */
/* Small sprites                                                              */
/* -------------------------------------------------------------------------- */

/* A vector's lanes (the core builds without strict aliasing) */
#define V4I(v) ((gs_recti*)&(v))
#define V4F(v) ((gs_rectf*)&(v))

/* (the vertex trace's equal flags, as the C++ union names them) */
#define VT_EQ_Q(vt) (((vt)->m_eq.value >> 22) & 1)

bool gs_renderer_hw_can_use_sw_sprite_render(gs_renderer_hw* r)
{
	const struct gs_state* s = &r->gs;
	const gs_hw_cached_ctx* ctx = &r->hw.m_cached_ctx;
	const struct gs_vertex_trace* vt = &s->m_vt;
	const GIFRegPRIM* PRIM = s->PRIM;
	const gs_recti* rr = V4I(s->m_r);
	const int w = rr->z - rr->x;
	const int h = rr->w - rr->y;

	if (rr->x % 2 != 0 || rr->y % 2 != 0)
		return false; /* Even offset. */
	if (w % 2 != 0 || h % 2 != 0)
		return false; /* Even size. */
	if (w > 64 || h > 64)
		return false; /* Small draw. */
	if (PRIM->PRIM != GS_SPRITE &&
		((PRIM->IIP && (vt->m_eq.value & GS_VT_EQ_RGBA) != 0xffff) || (PRIM->TME && !PRIM->FST && !VT_EQ_Q(vt)) ||
			!(vt->m_eq.value & GS_VT_EQ_Z))) /* No rasterization */
		return false;
	if (vt->m_primclass != GS_TRIANGLE_CLASS && vt->m_primclass != GS_SPRITE_CLASS) /* Triangle or sprite class prims */
		return false;
	if (PRIM->PRIM != GS_TRIANGLESTRIP && PRIM->PRIM != GS_SPRITE) /* Triangle strip or sprite draw */
		return false;
	/* If triangle class, strip draw with 4 vertices (two prims, emulating single sprite prim) */
	if (vt->m_primclass == GS_TRIANGLE_CLASS && (PRIM->PRIM != GS_TRIANGLESTRIP || s->m_vertex.tail != 4))
		return false;
	/* TODO If GS_TRIANGLESTRIP draw, check that the draw is axis aligned */
	/* If sprite class, sprite draw with 2 vertices (one prim) */
	if (vt->m_primclass == GS_SPRITE_CLASS && (PRIM->PRIM != GS_SPRITE || s->m_vertex.tail != 2))
		return false;
	if (gs_hw_ctx_depth_read(ctx) || gs_hw_ctx_depth_write(ctx)) /* No depth handling */
		return false;
	if (ctx->FRAME.PSM != PSMCT32) /* Frame buffer format is 32 bit color */
		return false;
	if (PRIM->TME)
	{
		/* Texture mapping enabled */
		const gs_draw_query q = gs_state_draw_query(s);
		const gs_rectf* tmin = V4F(vt->m_min.t);
		const gs_rectf* tmax = V4F(vt->m_max.t);
		int tw, th;
		float meas_tw, meas_th;

		if (ctx->TEX0.PSM != PSMCT32) /* Input texture format is 32 bit color */
			return false;
		if (gs_draw_is_mipmap_draw(&q)) /* No mipmapping. */
			return false;
		tw = 1 << ctx->TEX0.TW;
		th = 1 << ctx->TEX0.TH;
		meas_tw = tmax->x - tmin->x;
		meas_th = tmax->y - tmin->y;
		if (fabs(tmin->x) > SSR_UV_TOLERANCE || fabs(tmin->y) > SSR_UV_TOLERANCE ||
			fabs(meas_tw - (float)tw) > SSR_UV_TOLERANCE || fabs(meas_th - (float)th) > SSR_UV_TOLERANCE) /* No UV wrapping. */
			return false;
		/* No texture width or height mag/min. */
		if (fabs(meas_tw - (float)w) > SSR_UV_TOLERANCE || fabs(meas_th - (float)h) > SSR_UV_TOLERANCE)
			return false;
	}

	/* A good candidate for drawing on the CPU, but SwSpriteRender may not
	 * support every attribute yet: a bug it shows is either a condition
	 * to add here or a feature to add to it. */
	return true;
}

/* The two pixels' channels, 16 bits each: 0x00AA00BB00GG00RR twice */
static GS_VEC_INLINE gs_vec4i ssr_u8to16(gs_vec4i v)
{
	return gs_v4i_upl8(v);
}

/* clamp(v, 0, 255) */
static GS_VEC_INLINE gs_vec4i ssr_clamp8(gs_vec4i v)
{
	return gs_v4i_upl8(gs_v4i_pu16(v, v));
}

void gs_renderer_hw_sw_sprite_render(gs_renderer_hw* r)
{
	struct gs_state* s = &r->gs;
	const gs_hw_cached_ctx* ctx = &r->hw.m_cached_ctx;
	const gs_drawing_context* context = s->m_context;
	const GIFRegPRIM* PRIM = s->PRIM;
	const bool texture_mapping_enabled = PRIM->TME;
	const gs_recti rr = *V4I(s->m_r);
	const gs_rectf* tmin = V4F(s->m_vt.m_min.t);
	/* (the move's: GSState::Move, TRXPOS.DIR{X,Y} left out, its fields
	 * as wide as TRXPOS and TRXREG hold them; the source rounded down to
	 * the closest even texel) */
	const int sx = ((int)(tmin->x / 2) * 2) & 0x7ff;
	int sy = ((int)(tmin->y / 2) * 2) & 0x7ff;
	const int dx = rr.x & 0x7ff;
	int dy = rr.y & 0x7ff;
	const int w = (rr.z - rr.x) & 0xfff;
	const int h = (rr.w - rr.y) & 0xfff;
	const gs_offset spo = gs_offset_make(&gs_psm[context->TEX0.PSM].info, context->TEX0.TBP0, context->TEX0.TBW,
		context->TEX0.PSM);
	const gs_offset* dpo = &context->offset.fb;
	const bool alpha_blending_enabled = PRIM->ABE;
	const bool fb_mask_enabled = ctx->FRAME.FBMSK != 0x0;
	const u8 tex0_tfx = ctx->TEX0.TFX;
	const u8 tex0_tcc = ctx->TEX0.TCC;
	const u8 alpha_a = context->ALPHA.A;
	const u8 alpha_b = context->ALPHA.B;
	const u8 alpha_c = context->ALPHA.C;
	const u8 alpha_d = context->ALPHA.D;
	const u8 alpha_fix = context->ALPHA.FIX;
	const bool colclamp = s->m_draw_env->COLCLAMP.CLAMP;
	u32* vm = GS_LM_VM32(&s->m_mem.lm);
	gs_vec4i vc, a_mask, fb_mask, c_fix;
	int y;

	{
		/* The last vertex's colour, if any: 0x00AA00BB00GG00RR twice */
		gs_vec4i c = gs_v4i_zero();
		if (s->m_index.tail > 0)
		{
			const union gs_vertex* v = &s->m_vertex.buff[s->m_index.buff[s->m_index.tail - 1]];
			c = gs_v4i_set4(v->f.RGBAQ.R, v->f.RGBAQ.G, v->f.RGBAQ.B, v->f.RGBAQ.A);
		}
		vc = gs_v4i_ps32(c, c);
	}
	a_mask = ssr_u8to16(gs_v4i_set32((int)0xff000000)); /* 0x00FF00000000000000FF000000000000 */
	fb_mask = ssr_u8to16(gs_v4i_set32((int)ctx->FRAME.FBMSK));
	{
		const gs_vec4i f = gs_v4i_set32(alpha_fix);
		c_fix = gs_v4i_ps32(f, f);
	}

	if (texture_mapping_enabled)
	{
		int rc[4];
		rc[0] = sx;
		rc[1] = sy;
		rc[2] = sx + w;
		rc[3] = sy + h;
		gs_tc_invalidate_local_mem(&spo, rc);
	}

	for (y = 0; y < h; y++, ++sy, ++dy)
	{
		gs_pa_helper spa, dpa;
		int x;

		gs_pa_init(&spa, &spo, sx, sy);
		gs_pa_init(&dpa, dpo, dx, dy);

		for (x = 0; x < w; x += 2)
		{
			u32* di = &vm[gs_pa_value(&dpa, x)];
			gs_vec4i sc, dc0, dc;

			if (texture_mapping_enabled)
			{
				const u32* si = &vm[gs_pa_value(&spa, x)];
				/* Read 2 source pixel colors */
				sc = ssr_u8to16(gs_v4i_loadl(si)); /* 0x00AA00BB00GG00RR00aa00bb00gg00rr */

				/* Apply TFX: clamp((sc * vc) >> 7, 0, 255), the 16 bits unsigned */
				if (tex0_tfx == 0)
					sc = ssr_clamp8(GS_V4I_SRL16(gs_v4i_mul16l(sc, vc), 7));

				if (tex0_tcc == 0)
					sc = gs_v4i_select(sc, vc, a_mask);
			}
			else
				sc = vc;

			/* No FOG */

			dc0 = gs_v4i_zero();

			if (alpha_blending_enabled || fb_mask_enabled)
			{
				/* Read 2 destination pixel colors */
				dc0 = ssr_u8to16(gs_v4i_loadl(di)); /* 0x00AA00BB00GG00RR00aa00bb00gg00rr */
			}

			if (alpha_blending_enabled)
			{
				/* Blending: (((A - B) * C) >> 7) + D, sra16 for the signed 16 bits */
				const gs_vec4i A = alpha_a == 0 ? sc : alpha_a == 1 ? dc0 : gs_v4i_zero();
				const gs_vec4i B = alpha_b == 0 ? sc : alpha_b == 1 ? dc0 : gs_v4i_zero();
				const gs_vec4i D = alpha_d == 0 ? sc : alpha_d == 1 ? dc0 : gs_v4i_zero();
				gs_vec4i C;

				if (alpha_c == 2)
					C = c_fix;
				else
				{
					/* the source's or destination's alphas, in every channel */
					C = GS_V4I_SHUFFLE32(alpha_c == 0 ? sc : dc0, 0xf5); /* yyww */
					C = GS_V4I_SRL32(C, 16);
					C = gs_v4i_ps32(C, C);
					C = GS_V4I_SHUFFLE32(C, 0x50); /* xxyy */
				}
				dc = gs_v4i_add16(GS_V4I_SRA16(gs_v4i_mul16l(gs_v4i_sub16(A, B), C), 7), D);
				/* dc alpha channels (dc.u16[3], dc.u16[7]) dirty */
			}
			else
				dc = sc;

			/* No dithering */

			/* Clamping, or the lower 8 bits of each channel */
			if (colclamp)
				dc = ssr_clamp8(dc);
			else
				dc = GS_V4I_SRL16(GS_V4I_SLL16(dc, 8), 8);

			/* No Alpha Correction: the alpha channels valid */
			dc = gs_v4i_select(dc, sc, a_mask);

			/* Frame buffer mask */
			if (fb_mask_enabled)
				dc = gs_v4i_select(dc, dc0, fb_mask);

			/* Store 2 pixel colors: 0x0000000000000000AABBGGRRaabbggrr */
			dc = gs_v4i_pu16(dc, gs_v4i_zero());
			gs_v4i_storel(di, dc);
		}
	}

	{
		int rc[4];
		rc[0] = rr.x;
		rc[1] = rr.y;
		rc[2] = rr.z;
		rc[3] = rr.w;
		gs_tc_invalidate_video_mem(dpo, rc);
	}
}
