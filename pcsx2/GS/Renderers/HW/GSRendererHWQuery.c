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

/* What the hardware renderer asks of the draw in hand before it draws it
 * (GSRendererHW's IsRTWritten, IsDepthAlwaysPassing, IsUsingCsInBlend,
 * IsUsingAsInBlend, ChannelsSharedTEX0FRAME, IsTBPFrameOrZ,
 * AreAnyPixelsDiscarded, IsDiscardingDst{Color,RGB,Alpha},
 * IsConstantDirectWriteMemClear, GetConstantDirectWriteMemClear{Color,
 * Depth} and IsReallyDithered, as they were in C++). Each only reads the
 * state, but for the alpha range the draw's vertices have, which the
 * first to need it works out (as GetAlphaMinMax did).
 * tests/gshwquery holds each to that C++ on random draws. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"

#include "GSRendererHWState.h"
#include "../../GSDrawQuery.h"
#include "../../GSUtil.h"
#include "../../gs_rect.h"

extern gs_lm_psm gs_lm_psm_table[64];
#define HWQ_PSM(psm) (&gs_lm_psm_table[(psm)].attr)

/* The draw's alpha range (GetAlphaMinMax): worked out once, kept in the
 * trace until the next draw */
const struct gs_vt_alpha* gs_hw_alpha_min_max(gs_renderer_hw* r)
{
	if (!r->gs.m_vt.m_alpha.valid)
	{
		const gs_draw_query q = gs_state_draw_query(&r->gs);
		gs_draw_calc_alpha_min_max(&q, 0, GS_INVALID_ALPHA_MINMAX);
	}
	return &r->gs.m_vt.m_alpha;
}

/* The most a depth of the format holds */
static u32 hwq_max_z(const gs_renderer_hw* r)
{
	return 0xFFFFFFFFu >> (HWQ_PSM(r->hw.m_cached_ctx.ZBUF.PSM)->fmt * 8);
}

/* The bits of a 32-bit pixel the frame's format covers */
static u32 hwq_frame_fmsk(const gs_renderer_hw* r)
{
	return HWQ_PSM(r->hw.m_cached_ctx.FRAME.PSM)->fmsk;
}

bool gs_hw_is_rt_written(gs_renderer_hw* r)
{
	const GIFRegTEST TEST   = r->hw.m_cached_ctx.TEST;
	const GIFRegALPHA ALPHA = r->gs.m_context->ALPHA;
	u32 written_bits;

	if (TEST.ATE && TEST.ATST == ATST_NEVER && TEST.AFAIL == AFAIL_ZB_ONLY)
		return false; /* only Z written */

	written_bits = (~r->hw.m_cached_ctx.FRAME.FBMSK & hwq_frame_fmsk(r));
	return (written_bits & 0xFF000000u) != 0 /* A not masked */
		|| ((written_bits & 0x00FFFFFFu) != 0 /* RGB not all masked */
			/* and RGB written without blending, or the blend not zero */
			&& (!r->gs.PRIM->ABE
				|| ALPHA.D != 1 /* added to Cs */
				|| (ALPHA.A != ALPHA.B /* the left side not zero */
					&& (ALPHA.C == 1 /* times Ad */
						|| (ALPHA.C == 2 && ALPHA.FIX != 0) /* times FIX */
						|| (ALPHA.C == 0 && gs_hw_alpha_min_max(r)->max != 0)))));
}

bool gs_hw_is_depth_always_passing(const gs_renderer_hw* r)
{
	const u32 max_z         = hwq_max_z(r);
	const int check_index   = r->gs.m_vt.m_primclass == GS_SPRITE_CLASS ? 1 : 0;
	const GIFRegTEST TEST   = r->hw.m_cached_ctx.TEST;
	/* depth always passes or fails (no read) and writes are dropped, or
	 * the test passes at every depth the draw has */
	return (!TEST.ZTE || TEST.ZTST <= ZTST_ALWAYS)
		|| (TEST.ZTST == ZTST_GEQUAL && (r->gs.m_vt.m_eq.value & GS_VT_EQ_Z)
			&& pcsx2_min_u(r->gs.m_vertex.buff[check_index].f.XYZ.Z, max_z) == max_z);
}

bool gs_hw_is_using_cs_in_blend(gs_renderer_hw* r)
{
	const GIFRegALPHA ALPHA = r->gs.m_context->ALPHA;
	const bool blend_zero   = (ALPHA.A == ALPHA.B || (ALPHA.C == 2 && ALPHA.FIX == 0)
		|| (ALPHA.C == 0 && gs_hw_alpha_min_max(r)->max == 0));
	return r->gs.PRIM->ABE && ((gs_alpha_is_using_cs(&ALPHA) && !blend_zero) || ALPHA.D == 0);
}

bool gs_hw_is_using_as_in_blend(gs_renderer_hw* r)
{
	return r->gs.PRIM->ABE && gs_alpha_is_using_as(&r->gs.m_context->ALPHA) && gs_hw_alpha_min_max(r)->max != 0;
}

bool gs_hw_channels_shared_tex0_frame(gs_renderer_hw* r)
{
	if (!gs_hw_is_rt_written(r) && !r->hw.m_cached_ctx.TEST.DATE)
		return false;
	return (gs_util_channel_mask_fbmsk(r->hw.m_cached_ctx.FRAME.PSM, r->hw.m_cached_ctx.FRAME.FBMSK)
		& gs_util_channel_mask(r->hw.m_cached_ctx.TEX0.PSM)) != 0;
}

bool gs_hw_is_tbp_frame_or_z(gs_renderer_hw* r, u32 tbp, bool frame_only)
{
	const gs_hw_cached_ctx* c = &r->hw.m_cached_ctx;
	const u32 vm              = GS_STATE_LM(&r->gs)->m_vm_bytes;
	const u32 tex_mask        = gs_util_channel_mask(c->TEX0.PSM);
	const bool is_frame       = gs_frame_block_for_memory(&c->FRAME, vm) == tbp && (gs_util_channel_mask(c->FRAME.PSM) & tex_mask);
	const bool is_z           = gs_zbuf_block_for_memory(&c->ZBUF, vm) == tbp && (gs_util_channel_mask(c->ZBUF.PSM) & tex_mask);
	u32 fm, zm, fm_mask, max_z;
	bool no_rt, no_ds;

	if (!is_frame && !is_z)
		return false;

	fm      = c->FRAME.FBMSK;
	zm      = c->ZBUF.ZMSK || c->TEST.ZTE == 0 ? 0xffffffffu : 0;
	fm_mask = hwq_frame_fmsk(r);
	max_z   = hwq_max_z(r);
	no_rt   = (!gs_hw_is_rt_written(r) && !c->TEST.DATE);
	no_ds   = (
		/* depth always passes or fails (no read) and writes are dropped */
		(zm != 0 && c->TEST.ZTST <= ZTST_ALWAYS) ||
		/* the depth test always passes */
		(zm != 0 && c->TEST.ZTST == ZTST_GEQUAL && (r->gs.m_vt.m_eq.value & GS_VT_EQ_Z)
			&& pcsx2_min_u(r->gs.m_vertex.buff[0].f.XYZ.Z, max_z) == max_z) ||
		/* depth written through the frame */
		(!no_rt && c->FRAME.FBP == gs_zbuf_page_for_memory(&c->ZBUF, vm) && !r->gs.PRIM->TME && zm == 0
			&& (fm & fm_mask) == 0 && c->TEST.ZTE)) ||
		/* no colour or depth written */
		(no_rt && zm != 0);

	return (is_frame && !no_rt) || (is_z && !no_ds && !frame_only);
}

bool gs_hw_are_any_pixels_discarded(const gs_renderer_hw* r)
{
	return (r->gs.m_draw_env->SCANMSK.MSK & 2) /* rows skipped */
		|| (r->hw.m_cached_ctx.TEST.ATE && r->hw.m_cached_ctx.TEST.AFAIL != AFAIL_FB_ONLY) /* alpha tested */
		|| r->hw.m_cached_ctx.TEST.DATE; /* destination alpha read */
}

/* GSState::IsOpaque, of the draw in hand */
static bool hwq_is_opaque(const gs_renderer_hw* r)
{
	const gs_draw_query q = gs_state_draw_query(&r->gs);
	return gs_draw_is_opaque(&q);
}

bool gs_hw_is_discarding_dst_color(gs_renderer_hw* r)
{
	/* no blending, or black written; nothing discarded; no channel masked */
	return (!r->gs.PRIM->ABE || hwq_is_opaque(r) || gs_alpha_is_black(&r->gs.m_context->ALPHA))
		&& !gs_hw_are_any_pixels_discarded(r)
		&& (r->hw.m_cached_ctx.FRAME.FBMSK & hwq_frame_fmsk(r)) == 0;
}

bool gs_hw_is_discarding_dst_rgb(gs_renderer_hw* r)
{
	const GIFRegALPHA* a = &r->gs.m_context->ALPHA;
	/* no blending, black written or Cd not read; RGB not masked */
	return (!r->gs.PRIM->ABE || hwq_is_opaque(r) || gs_alpha_is_black(a) || !gs_alpha_is_cd_in_blend(a))
		&& ((r->hw.m_cached_ctx.FRAME.FBMSK & hwq_frame_fmsk(r)) & 0xFFFFFFu) == 0;
}

bool gs_hw_is_discarding_dst_alpha(const gs_renderer_hw* r)
{
	const gs_hw_cached_ctx* c = &r->hw.m_cached_ctx;
	return (!r->gs.PRIM->ABE || r->gs.m_context->ALPHA.C != 1) /* Ad not used */
		&& ((c->FRAME.FBMSK & hwq_frame_fmsk(r)) & 0xFF000000u) == 0 /* alpha not masked */
		/* no alpha test, or not one that writes RGB only */
		&& (!c->TEST.ATE || !(c->TEST.ATST == ATST_NEVER && c->TEST.AFAIL == AFAIL_RGB_ONLY && c->FRAME.PSM == PSMCT32));
}

int gs_hw_constant_direct_write_mem_clear(gs_renderer_hw* r)
{
	const struct gs_state* s  = &r->gs;
	const gs_hw_cached_ctx* c = &r->hw.m_cached_ctx;
	bool direct_draw          = s->m_vt.m_primclass == GS_SPRITE_CLASS;

	if (!direct_draw && (s->m_index.tail % 6) == 0 && s->m_vt.m_primclass == GS_TRIANGLE_CLASS)
	{
		const gs_draw_query q = gs_state_draw_query(s);
		direct_draw = gs_draw_triangles_are_quads(&q, false);
	}

	/* A constant direct write without texture, test or blending: a GS
	 * memory clear */
	if (direct_draw && !s->PRIM->TME
		&& !(s->m_draw_env->SCANMSK.MSK & 2) && !c->TEST.ATE /* no alpha test */
		&& !c->TEST.DATE /* no destination alpha test */
		&& (!c->TEST.ZTE || c->TEST.ZTST == ZTST_ALWAYS) /* no depth test */
		&& ((s->m_vt.m_eq.value & GS_VT_EQ_RGBA) == 0xFFFF || s->m_vertex.next == 2) /* one colour */
		&& (!s->PRIM->FGE || ((const gs_rectf*)&s->m_vt.m_min.p)->w == 255.0f)) /* no fog */
	{
		if ((s->PRIM->ABE && !gs_alpha_is_opaque(&s->m_context->ALPHA)) || (c->FRAME.FBMSK & hwq_frame_fmsk(r)))
			return GS_HW_CLEAR_WITH_DRAW;
		return GS_HW_NORMAL_CLEAR;
	}
	return GS_HW_NOT_CLEAR;
}

u32 gs_hw_constant_clear_color(const gs_renderer_hw* r)
{
	const struct gs_state* s = &r->gs;
	/* the vertex colour, unless the blend makes it black */
	const u32 vert_index     = (s->m_vt.m_primclass == GS_TRIANGLE_CLASS) ? 2 : 1;
	u32 vert_color           = s->m_vertex.buff[s->m_index.buff[vert_index]].w[2];
	const u32 cfmt           = HWQ_PSM(r->hw.m_cached_ctx.FRAME.PSM)->fmt;

	if (s->PRIM->ABE && gs_alpha_is_black(&s->m_context->ALPHA))
		vert_color &= 0xFF000000u;

	/* 24-bit: no alpha; otherwise FBA sets alpha's high bit */
	if (cfmt == 1)
		vert_color &= 0xFFFFFFu;
	else
		vert_color |= (u32)s->m_context->FBA.FBA << 31;

	/* 16-bit: the bits it keeps */
	if (cfmt == 2)
		vert_color &= 0x80F8F8F8u;

	return vert_color;
}

u32 gs_hw_constant_clear_depth(const gs_renderer_hw* r)
{
	return pcsx2_min_u(r->gs.m_vertex.buff[1].f.XYZ.Z, hwq_max_z(r));
}

bool gs_hw_is_really_dithered(const gs_renderer_hw* r)
{
	const GSDrawingEnvironment* env = r->gs.m_draw_env;
	/* dithering on, not turned off in the settings, and a 16-bit frame */
	if (!env->DTHE.DTHE || GSConfig.Dithering == 0 || HWQ_PSM(r->hw.m_cached_ctx.FRAME.PSM)->fmt != 2)
		return false;
	/* an all-zero matrix has no effect */
	return (env->DIMX.U64 & UINT64_C(0x7777777777777777)) != 0;
}
