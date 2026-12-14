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

/* Draws that go page by page (GSRendererHW::TryToResolveSinglePageFramebuffer,
 * IsSplitClearActive, IsStartingSplitClear, ContinueSplitClear,
 * CheckNextDrawForSplitClear, FinishSplitClear and HandleManualDeswizzle,
 * as they were in C++): the width a one page wide frame really has, a
 * clear split over many draws gathered into one, and a deswizzle done by
 * hand one page quadrant a sprite made one sprite. tests/gshwsplitclear
 * holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include <math.h>
#include <stdlib.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCDisplay.h"
#include "GSTCTargetFind.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../GSPCRTC.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"

#define HWS_RECT(v) ((const gs_recti*)(const void*)&(v))
#define HWS_V4F(v)  ((const gs_rectf*)(const void*)&(v))
/* the vertex trace's bits, as the C++ unions name them */
#define HWS_EQ_RGBA 0xFFFFu
#define HWS_EQ_Z    (1u << 18)

bool gs_hw_try_to_resolve_single_page_framebuffer(gs_renderer_hw* r, GIFRegFRAME* FRAME, bool only_next_draw)
{
	struct gs_state* const gs = &r->gs;
	const u32 vm_bytes        = gs->m_mem.lm.m_vm_bytes;
	const u32 start_bp        = gs_frame_block_for_memory(FRAME, vm_bytes);
	u32 new_bw                = FRAME->FBW;
	u32 new_psm               = FRAME->PSM;

	if (gs->m_backed_up_ctx >= 0)
	{
		const gs_drawing_context* const next_ctx = &gs->m_env.CTXT[gs->m_backed_up_ctx];
		if (next_ctx->FRAME.FBW != new_bw)
		{
			/* used as a target or Z next (Superman Returns) */
			if (start_bp == gs_frame_block_for_memory(&next_ctx->FRAME, vm_bytes))
			{
				new_bw  = next_ctx->FRAME.FBW;
				new_psm = next_ctx->FRAME.PSM;
			}
			else if (start_bp == gs_zbuf_block_for_memory(&next_ctx->ZBUF, vm_bytes))
				new_bw = next_ctx->FRAME.FBW;
		}

		/* maybe a texture next (NARC) */
		if (new_bw <= 1 && next_ctx->TEX0.TBP0 == start_bp && new_bw != next_ctx->TEX0.TBW)
		{
			new_bw  = next_ctx->TEX0.TBW;
			new_psm = next_ctx->TEX0.PSM;
		}
	}

	if (!only_next_draw)
	{
		gs_point fb_size;

		/* a target already at the start (Tom & Jerry), colour or Z */
		if (new_bw <= 1)
		{
			gs_tc_target* tgt = gs_tc_target_with_shared_bits(g_tc->lists, start_bp, new_psm);
			if (!tgt)
				tgt = gs_tc_target_with_shared_bits(g_tc->lists, start_bp, new_psm ^ 0x30);
			if (tgt && ((start_bp + (r->hw.m_split_clear_pages * GS_BLOCKS_PER_PAGE)) - 1) <= tgt->m_end_block)
			{
				new_bw  = tgt->m_TEX0.TBW;
				new_psm = tgt->m_TEX0.PSM;
			}
		}

		/* Still one page: the display's resolution, where it has a height
		 * (Brave). A 32 bit write read later as 16 bits is twice as wide. */
		fb_size = gs_pcrtc_framebuffer_size(&gs->PCRTCDisplays, -1);
		if (new_bw <= 1 && fb_size.y > 0)
		{
			const bool double_width = gs_psm[new_psm].bpp == 32 && gs_pcrtc_framebuffer_bit_depth(&gs->PCRTCDisplays) == 16;
			u32 width = (u32)(gs_ceilf((float)(r->hw.m_split_clear_pages * gs_psm[new_psm].pgs.y) / fb_size.y) * 64);
			width  = pcsx2_max_u((width * (double_width ? 2 : 1)), (u32)fb_size.x);
			new_bw = (width + 63) / 64;
		}
	}

	if (new_bw <= 1)
		return false;

	FRAME->FBW = new_bw;
	FRAME->PSM = new_psm;
	return true;
}

bool gs_hw_is_split_clear_active(const gs_renderer_hw* r)
{
	return r->hw.m_split_clear_pages != 0;
}

/* What the draw's clear does to the targets at its start: a clear that
 * keeps nothing of them drops them */
static void hws_drop_targets_at_start(gs_renderer_hw* r)
{
	if (gs_hw_is_discarding_dst_color(r))
	{
		const u32 bp = gs_frame_block_for_memory(&r->hw.m_cached_ctx.FRAME, r->gs.m_mem.lm.m_vm_bytes);
		gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), GS_TC_RENDER_TARGET, bp, r->hw.m_cached_ctx.FRAME.PSM, 0, false, NULL);
		gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), GS_TC_DEPTH_STENCIL, bp, r->hw.m_cached_ctx.FRAME.PSM, 0, false, NULL);
	}
}

/* Gaps none: every colour channel constant, Z masked or constant, the
 * rect covered whole */
static bool hws_covers_flat(const gs_renderer_hw* r)
{
	return (r->gs.m_vt.m_eq.value & HWS_EQ_RGBA) == HWS_EQ_RGBA
		&& (r->hw.m_cached_ctx.ZBUF.ZMSK || (r->gs.m_vt.m_eq.value & HWS_EQ_Z))
		&& r->gs.m_primitive_covers_without_gaps == GS_GAPS_FULL_COVER;
}

bool gs_hw_check_next_draw_for_split_clear(const gs_renderer_hw* r, const int rc[4], u32* pages_covered_by_this_draw)
{
	const struct gs_state* const gs = &r->gs;
	const GIFRegFRAME* const F      = &r->hw.m_cached_ctx.FRAME;
	const GIFRegZBUF* const Z       = &r->hw.m_cached_ctx.ZBUF;
	const u32 vm_bytes              = gs->m_mem.lm.m_vm_bytes;
	const u32 frame_bp              = gs_frame_block_for_memory(F, vm_bytes);
	const u32 end_block             = gs_psm_end_block_for_memory(frame_bp, F->FBW, F->PSM, rc[2], rc[3], vm_bytes);
	const gs_drawing_context* const ctx = gs->m_context;
	const gs_drawing_context* next_ctx;

	if (pages_covered_by_this_draw)
	{
		if (end_block < frame_bp)
			*pages_covered_by_this_draw =
				((((gs_depth_block_mask(vm_bytes) + 1u) - end_block) + frame_bp) + (GS_BLOCKS_PER_PAGE)) / GS_BLOCKS_PER_PAGE;
		else
			*pages_covered_by_this_draw = ((end_block - frame_bp) + (GS_BLOCKS_PER_PAGE)) / GS_BLOCKS_PER_PAGE;
	}

	/* must be changing FRAME */
	if (gs->m_backed_up_ctx < 0 || (gs->m_dirty_gs_regs & (1u << GS_DIRTY_REG_FRAME)) == 0)
		return false;

	/* the rect as wide as the frame (page aligned) */
	if ((rc[2] - rc[0]) != (int)F->FBW * 64)
		return false;

	/* the next FBP at the end of the rect, all else the same */
	next_ctx = &gs->m_env.CTXT[gs->m_backed_up_ctx];
	if (gs_frame_block_for_memory(&next_ctx->FRAME, vm_bytes) != ((end_block + 1) & gs_depth_block_mask(vm_bytes))
		|| ctx->TEX0.U64 != next_ctx->TEX0.U64 || ctx->TEX1.U64 != next_ctx->TEX1.U64 || ctx->CLAMP.U64 != next_ctx->CLAMP.U64
		|| ctx->TEST.U64 != next_ctx->TEST.U64 || ((ctx->FRAME.U64 ^ next_ctx->FRAME.U64) & (~(u64)0x1FF)) != 0
		|| ((ctx->ZBUF.U64 ^ next_ctx->ZBUF.U64) & (~(u64)0x1FF)) != 0)
		return false;

	/* the next ZBP too, where Z is written */
	if (!Z->ZMSK && F->FBP != gs_zbuf_page_for_memory(Z, vm_bytes))
	{
		const u32 end_z_block = gs_psm_end_block_for_memory(gs_zbuf_block_for_memory(Z, vm_bytes), F->FBW, Z->PSM, rc[2], rc[3], vm_bytes);
		if (gs_zbuf_block_for_memory(&next_ctx->ZBUF, vm_bytes) != ((end_z_block + 1) & gs_depth_block_mask(vm_bytes)))
			return false;
	}

	return true;
}

bool gs_hw_is_starting_split_clear(gs_renderer_hw* r)
{
	const gs_recti* const mr = HWS_RECT(r->gs.m_r);
	u32 pages_covered;

	if (!hws_covers_flat(r))
		return false;

	/* one page wide, tall draws only: too many false positives otherwise
	 * (NFSU) */
	if (r->gs.m_context->FRAME.FBW > 1 || (mr->w - mr->y) < 1024)
		return false;

	if (!gs_hw_check_next_draw_for_split_clear(r, (const int*)(const void*)mr, &pages_covered))
		return false;

	r->hw.m_split_clear_start   = r->hw.m_cached_ctx.FRAME;
	r->hw.m_split_clear_start_Z = r->hw.m_cached_ctx.ZBUF;
	r->hw.m_split_clear_pages   = pages_covered;
	r->hw.m_split_clear_color   = gs_hw_constant_clear_color(r);

	hws_drop_targets_at_start(r);
	return true;
}

bool gs_hw_continue_split_clear(gs_renderer_hw* r)
{
	u32 pages_covered;
	bool skip;

	/* a clear of memory, with no gaps */
	if (!gs_hw_constant_direct_write_mem_clear(r))
		return false;
	if (!hws_covers_flat(r))
		return false;

	/* the targets at its start, checked with the last draw */
	hws_drop_targets_at_start(r);

	/* The next draw; the end may be found, and this draw still counts. */
	skip = gs_hw_check_next_draw_for_split_clear(r, (const int*)(const void*)HWS_RECT(r->gs.m_r), &pages_covered);
	r->hw.m_split_clear_pages += pages_covered;
	return skip;
}

void gs_hw_finish_split_clear(gs_renderer_hw* r)
{
	gs_hw_state* const h = &r->hw;
	gs_recti rect;
	gs_point size;

	/* a tall single page draw: a better width from somewhere */
	if (h->m_split_clear_start.FBW <= 1 && h->m_split_clear_pages >= 16) /* 1024 high */
		gs_hw_try_to_resolve_single_page_framebuffer(r, &h->m_split_clear_start, false);

	gs_hw_set_new_frame(r, gs_frame_block_for_memory(&h->m_split_clear_start, r->gs.m_mem.lm.m_vm_bytes),
		h->m_split_clear_start.FBW, h->m_split_clear_start.PSM);
	gs_hw_set_new_zbuf(r, h->m_split_clear_start_Z.ZBP << 5, h->m_split_clear_start_Z.PSM);
	gs_hw_draw_rect_for_pages(h->m_split_clear_start.FBW, h->m_split_clear_start.PSM, h->m_split_clear_pages, (int*)(void*)&rect);
	size.x = 1;
	size.y = 1;
	gs_hw_replace_vertices_with_sprite(r, &rect, &size);
	h->m_split_clear_start.U64   = 0;
	h->m_split_clear_start_Z.U64 = 0;
	h->m_split_clear_pages       = 0;
	h->m_split_clear_color       = 0;
}

void gs_hw_handle_manual_deswizzle(gs_renderer_hw* r)
{
	struct gs_state* const gs = &r->gs;
	const union gs_vertex* const v = &gs->m_vertex.buff[0];
	const u16* const index         = gs->m_index.buff;
	gs_point page_quadrant;
	gs_recti tex_rect;
	gs_point tex_size;
	u32 i;

	if (!(gs->m_vt.m_eq.value & HWS_EQ_Z))
		return;

	/* A deswizzle by hand draws 32x16 sprites, a page quadrant each:
	 * each sprite must span one (a Z that is not flat is a TODO). */
	page_quadrant.x = gs_psm[r->hw.m_cached_ctx.FRAME.PSM].pgs.x / 2;
	page_quadrant.y = gs_psm[r->hw.m_cached_ctx.FRAME.PSM].pgs.y / 2;

	if (gs->PRIM->FST)
	{
		for (i = 0; i < gs->m_index.tail; i += 2)
		{
			const u32 index_first = index[i];
			const u32 index_last  = index[i + 1];

			if ((abs((v[index_last].f.U) - (v[index_first].f.U)) >> 4) != page_quadrant.x
				|| (abs((v[index_last].f.V) - (v[index_first].f.V)) >> 4) != page_quadrant.y)
				return;
		}
	}
	else
	{
		const float tw = (float)(1 << gs->m_context->TEX0.TW);
		const float th = (float)(1 << gs->m_context->TEX0.TH);
		for (i = 0; i < gs->m_index.tail; i += 2)
		{
			const union gs_vertex* const first = &v[index[i]];
			const union gs_vertex* const last  = &v[index[i + 1]];
			u32 x, y;

			/* No texel delta comes from a Q of zero or NaN: the quadrant
			 * cannot be confirmed, and the deswizzle is not taken. The
			 * distance is taken in float and then saturated: a usable Q
			 * still lets S/Q land past an s32, and the most negative s32
			 * has no absolute value. */
			if (!q_is_usable(first->f.RGBAQ.Q) || !q_is_usable(last->f.RGBAQ.Q))
				return;

			x = (u32)f32_to_s32_sat((float)fabs(((last->f.ST.S / last->f.RGBAQ.Q) * tw) - ((first->f.ST.S / first->f.RGBAQ.Q) * tw)));
			y = (u32)f32_to_s32_sat((float)fabs(((last->f.ST.T / last->f.RGBAQ.Q) * th) - ((first->f.ST.T / first->f.RGBAQ.Q) * th)));

			if (x != (u32)page_quadrant.x || y != (u32)page_quadrant.y)
				return;
		}
	}

	tex_rect.x = gs_f2i(HWS_V4F(gs->m_vt.m_min.t)->x);
	tex_rect.y = gs_f2i(HWS_V4F(gs->m_vt.m_min.t)->y);
	tex_rect.z = gs_f2i(HWS_V4F(gs->m_vt.m_max.t)->x);
	tex_rect.w = gs_f2i(HWS_V4F(gs->m_vt.m_max.t)->y);
	tex_size.x = 1 << r->hw.m_cached_ctx.TEX0.TW;
	tex_size.y = 1 << r->hw.m_cached_ctx.TEX0.TH;
	gs_hw_replace_vertices_with_sprite_uv(r, HWS_RECT(gs->m_r), &tex_rect, &tex_size, HWS_RECT(gs->m_context->scissor.in));
}
