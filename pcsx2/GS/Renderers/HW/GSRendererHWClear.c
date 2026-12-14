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

/* The hardware renderer's clear detection, as it was in C++
 * (GSRendererHW::SetNewFRAME, SetNewZBUF, DetectStripedDoubleClear,
 * DetectDoubleHalfClear, DetectRedundantBufferClear): games clearing
 * colour and depth with one draw, the depth written through the frame or
 * the frame through the depth, made one clear of the one buffer kept;
 * and a clear done in GS local memory itself (TryGSMemClear,
 * ClearGSLocalMemory).
 * tests/gshwclear holds each to that C++ on random draws. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include <stdlib.h>
#include <string.h>

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCDisplay.h"
#include "GSTCInvalidate.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "../../GSLocalMemory.h"
#include "../../gs_rect.h"
#include "../../GSUtil.h"
#include "../../GSPsm.h"
#include "../../GSOffset.h"
#include "../../gs_vector.h"

extern gs_lm_psm gs_lm_psm_table[64];
#define HWC_PSM(psm) (&gs_lm_psm_table[(psm)].attr)
/* (the draw's rect, as the other C views it) */
#define HWC_R(r) ((gs_recti*)&(r)->gs.m_r)

void gs_hw_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm)
{
	GIFRegFRAME* f = &r->hw.m_cached_ctx.FRAME;
	gs_frame_set_page_for_memory(f, bp >> 5, GS_STATE_LM(&r->gs)->m_vm_bytes);
	f->FBW = bw;
	f->PSM = psm;
	r->gs.m_context->offset.fb = gs_offset_make(&HWC_PSM(psm)->info, bp, bw, psm);
}

void gs_hw_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm)
{
	GIFRegZBUF* z = &r->hw.m_cached_ctx.ZBUF;
	gs_zbuf_set_page_for_memory(z, bp >> 5, GS_STATE_LM(&r->gs)->m_vm_bytes);
	z->PSM = psm;
	r->gs.m_context->offset.zb = gs_offset_make(&HWC_PSM(psm)->info, bp, r->hw.m_cached_ctx.FRAME.FBW, psm);
}

bool gs_hw_detect_striped_double_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds)
{
	gs_hw_cached_ctx* c    = &r->hw.m_cached_ctx;
	const struct gs_state* s = &r->gs;
	const u32 vm           = GS_STATE_LM(&r->gs)->m_vm_bytes;
	const u32 zbp          = gs_zbuf_page_for_memory(&c->ZBUF, vm);
	gs_recti* rr           = HWC_R(r);
	bool single_page_offset, same_format, same_bits, z_is_frame;
	u32 frame_bits, value_mask, i;
	int strip_size, vertex_offset, last_vertex;
	gs_point one;

	if (vm == 2u * VM_SIZE && zbp >= 512u)
		return false;

	single_page_offset = abs((int)c->FRAME.FBP - (int)zbp) == 1;
	/* The colour and the Z write the same bits of a word: the same
	 * format, or a 32-bit colour with its alpha masked under a 24-bit Z,
	 * both of which write the low three bytes and leave the fourth. */
	frame_bits  = HWC_PSM(c->FRAME.PSM)->fmsk & ~c->FRAME.FBMSK;
	same_format = (c->FRAME.PSM & 0xF) == (c->ZBUF.PSM & 0xF);
	same_bits   = same_format || ((c->ZBUF.PSM & 0xF) == PSMCT24 && frame_bits == 0x00FFFFFFu);
	value_mask  = same_format ? 0xFFFFFFFFu : 0x00FFFFFFu;
	z_is_frame  = (c->FRAME.FBP == zbp || (c->FRAME.FBW > 1 && single_page_offset)) /* GT4O Public Beta */
		&& !c->ZBUF.ZMSK
		&& (c->FRAME.PSM & 0x30) != (c->ZBUF.PSM & 0x30)
		&& same_bits && (s->m_vt.m_eq.value & GS_VT_EQ_Z)
		&& (s->m_vertex.buff[1].f.XYZ.Z & value_mask) == (s->m_vertex.buff[1].w[2] & value_mask);

	/* Z and colour constant and the same, drawn in strips */
	if (!z_is_frame || (s->m_vt.m_eq.value & GS_VT_EQ_RGBA) != 0xFFFFu)
		return false;

	strip_size = single_page_offset ? HWC_PSM(c->FRAME.PSM)->pgs.x : (HWC_PSM(c->FRAME.PSM)->pgs.x / 2);

	/* The biggest step between vertices: most games draw plain strips,
	 * Lord of the Rings - The Third Age draws them 8x8 a sprite up to
	 * 32x8, then the next 32x8 below; the step that matches confirms. */
	vertex_offset = 0;
	last_vertex   = s->m_vertex.buff[0].f.XYZ.X;
	for (i = 1; i < s->m_vertex.tail; i++)
	{
		vertex_offset = pcsx2_max_i((int)((s->m_vertex.buff[i].f.XYZ.X - last_vertex) >> 4), vertex_offset);
		last_vertex   = s->m_vertex.buff[i].f.XYZ.X;
		/* a much bigger gap: not strips */
		if (vertex_offset > strip_size)
			break;
	}
	if (vertex_offset != strip_size)
		return false;

	/* Half a page more width is written through Z: back by it when the
	 * frame is at or below the Z (and not at the left edge), else on */
	if (c->FRAME.FBP < zbp || rr->x == 0)
		rr->z += vertex_offset;
	else
		rr->x -= vertex_offset;

	/* one sprite over the whole of it */
	one.x = 1;
	one.y = 1;
	gs_hw_replace_vertices_with_sprite(r, rr, &one);

	/* Z dropped: written through the colour */
	c->ZBUF.ZMSK = 1;
	*no_rt       = false;
	*no_ds       = true;
	return true;
}

bool gs_hw_detect_redundant_buffer_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds, u32 fm_mask)
{
	/* FRAME and ZBUF at the same page, both writing the same bits: Flatout
	 * 2, DMC3, Ratchet & Clank, Gundam, Superman */
	gs_hw_cached_ctx* c = &r->hw.m_cached_ctx;
	const u32 vm        = GS_STATE_LM(&r->gs)->m_vm_bytes;
	const gs_recti* rr  = HWC_R(r);
	u32 frame_bits_written, z_bits_written;
	const gs_tc_target* ztgt;
	bool keep_z;

	if (gs_frame_page_for_memory(&c->FRAME, vm) != gs_zbuf_page_for_memory(&c->ZBUF, vm) || c->ZBUF.ZMSK)
		return false;

	/* The frame and Z write no bits in common (some games draw a C32
	 * FRAME with Z24 and no FBMSK, so not the same mask exactly) */
	if (((~c->FRAME.FBMSK & fm_mask) & HWC_PSM(c->ZBUF.PSM)->fmsk) == 0)
		return false;

	/* Page-aligned width, or powerdrome-style clears, Z writing the right
	 * of a page, break; not the size, Ratchet clears 256x127 (Devil May
	 * Cry 3, Tom & Jerry) */
	if ((rr->x & 63) != 0 || (rr->z & 63) != 0)
		return false;

	/* The bits written through FRAME (FBMSK contiguous) */
	frame_bits_written = 32 - count_leading_zero((s32)(~c->FRAME.FBMSK & fm_mask));

	/* Z kept when a target there has it already, or it writes more bits */
	z_bits_written = HWC_PSM(c->ZBUF.PSM)->trbpp;
	ztgt           = gs_tc_target_with_shared_bits(g_tc->lists, gs_zbuf_block_for_memory(&c->ZBUF, vm), c->ZBUF.PSM);
	keep_z         = (ztgt && ztgt->m_valid_rgb && z_bits_written >= frame_bits_written) || (z_bits_written > frame_bits_written);
	if (keep_z)
	{
		c->FRAME.FBMSK = 0xFFFFFFFFu;
		*no_rt         = true;
		*no_ds         = false;
	}
	else
	{
		c->ZBUF.ZMSK = 1;
		*no_ds       = true;
		*no_rt       = false;
	}
	return true;
}

/* A target's alpha valid, in either half */
static INLINE bool hwc_has_valid_alpha(const gs_tc_target* t)
{
	return (t->m_valid_alpha_low | t->m_valid_alpha_high) != 0;
}

/* The target of type at BP, of width BW, exactly; or one that shares bits */
static gs_tc_target* hwc_exact(int type, u32 bp, u32 bw, u32 end_bp)
{
	return gs_tc_get_exact_target(&g_tc->dst[type], bp, bw, end_bp);
}

bool gs_hw_detect_double_half_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds)
{
	struct gs_state* s       = &r->gs;
	gs_hw_cached_ctx* c      = &r->hw.m_cached_ctx;
	const u32 vm             = GS_STATE_LM(s)->m_vm_bytes;
	gs_recti* rr             = HWC_R(r);
	const gs_psm_attr* fpsm  = HWC_PSM(c->FRAME.PSM);
	const gs_psm_attr* zpsm  = HWC_PSM(c->ZBUF.PSM);
	const GSDrawingEnvironment* env = &s->m_env;
	u32 write_color, write_depth, base, half, w_pages, h_pages, written_pages, end_block;
	bool clear_depth, enough_bits, req_valid_alpha, horizontal, possible_next_clear, next_draw_match;
	gs_tc_target* half_point;
	gs_tc_target* tgt;
	int next_ctx;
	gs_point one;

	if (vm == 2u * VM_SIZE && gs_zbuf_page_for_memory(&c->ZBUF, vm) >= 512u)
		return false;
	if (c->TEST.ZTST != ZTST_ALWAYS || c->ZBUF.ZMSK)
		return false;

	/* No bits masked, or too many false positives: Siren clears C32+Z24
	 * with A masked, GTA:LCS C32+Z24 with no FBMSK, half the alpha left */
	if ((c->FRAME.FBMSK & fpsm->fmsk) != 0 && (c->FRAME.FBMSK & zpsm->fmsk) != 0)
	{
		const s32* cmax = (const s32*)&s->m_vt.m_max.c;
		const float pz  = ((const gs_rectf*)&s->m_vt.m_max.p)->z;
		/* only alpha masked, black anyway, Z written into it: Tony Hawk Pro
		 * Skater 4's messy double clear, unless the frame has alpha */
		if ((c->FRAME.FBMSK & fpsm->fmsk) != (0xFF000000u & fpsm->fmsk))
			return false;
		if (fpsm->trbpp == 32 && zpsm->trbpp == 32 && cmax[3] == 0 && pz < 16777216.0f)
		{
			const u32 fb = gs_frame_block_for_memory(&c->FRAME, vm);
			const gs_tc_target* frame = hwc_exact(GS_TC_RENDER_TARGET, fb, c->FRAME.FBW, fb);
			if (frame && frame->m_alpha_max > 0)
				return false;
		}
		else
			return false;
	}

	/* Z and colour constant, the same, both written */
	if ((s->m_vt.m_eq.value & GS_VT_EQ_RGBA) != 0xFFFFu || !(s->m_vt.m_eq.value & GS_VT_EQ_Z) || (*no_ds != *no_rt))
		return false;
	write_color = gs_hw_constant_clear_color(r);
	write_depth = gs_hw_constant_clear_depth(r);
	if (write_color != write_depth)
		return false;

	/* the frame and depth either way round */
	clear_depth = gs_frame_page_for_memory(&c->FRAME, vm) > gs_zbuf_page_for_memory(&c->ZBUF, vm);
	base        = clear_depth ? gs_zbuf_page_for_memory(&c->ZBUF, vm) : c->FRAME.FBP;
	half        = clear_depth ? c->FRAME.FBP : gs_zbuf_page_for_memory(&c->ZBUF, vm);
	enough_bits = fpsm->trbpp == zpsm->trbpp;

	/* the draw's size, in pages */
	w_pages       = (u32)((rr->z + (fpsm->pgs.x - 1)) / fpsm->pgs.x);
	h_pages       = (u32)((rr->w + (fpsm->pgs.y - 1)) / fpsm->pgs.y);
	written_pages = w_pages * h_pages;

	/* the two side by side: a fast clear to come */
	if (half > (base + written_pages) || half <= base)
		return false;

	/* CoD: World at War draws a shadow map, RGB masked, at the depth
	 * buffer's page, double-half cleared: targets without the bits drawn
	 * are left out */
	req_valid_alpha = ((fpsm->fmsk & zpsm->fmsk) & 0xFF000000u) != 0;
	half_point = hwc_exact(clear_depth ? GS_TC_RENDER_TARGET : GS_TC_DEPTH_STENCIL, half << 5, c->FRAME.FBW, half << 5);
	half_point = (half_point && half_point->m_valid_rgb && hwc_has_valid_alpha(half_point) == req_valid_alpha) ? half_point : NULL;
	if (half_point && half_point->m_age <= 1)
		return false;

	/* Not with FRAME and Z writing different bits (GTA: LCS and others);
	 * a black clear is cleared as the two it is, and both invalidated,
	 * rather than make 1024-high targets of a misdetection */
	if ((!enough_bits && fpsm->fmt != zpsm->fmt && c->FRAME.FBMSK != ((zpsm->fmt == 1) ? 0xFF000000u : 0))
		|| !gs_util_has_compatible_bits(c->FRAME.PSM & ~0x30u, c->ZBUF.PSM & ~0x30u)) /* 32 and 16 bits */
	{
		/* Spiderman: Web of Shadows clears 32-bit FRAME with 24-bit Z: the
		 * depth buffer goes, and the memory clear writes FRAME and Z with
		 * their masks; black only, against false positives */
		if (write_color == 0)
		{
			const gs_tc_target* base_tgt = hwc_exact(clear_depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET,
				base * GS_BLOCKS_PER_PAGE, c->FRAME.FBW,
				gs_psm_end_block_for_memory(half * GS_BLOCKS_PER_PAGE, c->FRAME.FBW, c->FRAME.PSM, rr->z, rr->w, vm));
			if (base_tgt)
			{
				const gs_tc_drop_env* e = gs_tc_drop_env_of(g_tc);
				gs_tc_invalidate_type(e, GS_TC_RENDER_TARGET, base * GS_BLOCKS_PER_PAGE, PSMCT32, 0, false, NULL);
				gs_tc_invalidate_type(e, GS_TC_RENDER_TARGET, half * GS_BLOCKS_PER_PAGE, PSMCT32, 0, false, NULL);
				gs_tc_invalidate_type(e, GS_TC_DEPTH_STENCIL, base * GS_BLOCKS_PER_PAGE, PSMCT32, 0, false, NULL);
				gs_tc_invalidate_type(e, GS_TC_DEPTH_STENCIL, half * GS_BLOCKS_PER_PAGE, PSMCT32, 0, false, NULL);
			}
		}
		return false;
	}

	/* clearing Z: a CLUT flush is not reading it */
	if (s->m_state_flush_reason == GS_FLUSH_CLUTCHANGE && clear_depth)
		return false;

	next_ctx = (s->m_state_flush_reason == GS_FLUSH_CONTEXTCHANGE) ? (int)env->PRIM.CTXT : (int)(1 - env->PRIM.CTXT);

	/* A full screen, likely, when the next draw uses this frame and the
	 * height fills its scissor */
	if (env->CTXT[next_ctx].FRAME.FBP == c->FRAME.FBP && env->CTXT[next_ctx].FRAME.FBW == c->FRAME.FBW
		&& (rr->z - rr->x) == (int)(c->FRAME.FBW * 64)
		&& (rr->w - rr->y) >= (int)(env->CTXT[next_ctx].SCISSOR.SCAY1 + 1))
		return false;

	/* A look at the next draw tells a normal clear, the two buffers
	 * merely side by side, from a double half clear; both contexts, God
	 * of War 2 sets TRXDIR between them, which flushes */
	horizontal          = false;
	possible_next_clear = !env->PRIM.TME && !(env->SCANMSK.MSK & 2) && !env->CTXT[next_ctx].TEST.ATE
		&& !env->CTXT[next_ctx].TEST.DATE
		&& (!env->CTXT[next_ctx].TEST.ZTE || env->CTXT[next_ctx].TEST.ZTST == ZTST_ALWAYS);
	next_draw_match = env->CTXT[next_ctx].FRAME.FBP == c->FRAME.FBP
		&& gs_zbuf_page_for_memory(&env->CTXT[next_ctx].ZBUF, vm) == gs_zbuf_page_for_memory(&c->ZBUF, vm);

	/* the next draw the same and not a clear: a misdetection */
	if (next_draw_match && !possible_next_clear)
		return false;

	/* a target at the start, in Z or FRAME */
	tgt = gs_tc_target_with_shared_bits(g_tc->lists, base * GS_BLOCKS_PER_PAGE, clear_depth ? c->ZBUF.PSM : c->FRAME.PSM);
	tgt = (tgt && tgt->m_valid_rgb && hwc_has_valid_alpha(tgt) == req_valid_alpha) ? tgt : NULL;
	if (!tgt)
	{
		tgt = gs_tc_target_with_shared_bits(g_tc->lists, base * GS_BLOCKS_PER_PAGE, clear_depth ? c->FRAME.PSM : c->ZBUF.PSM);
		tgt = (tgt && tgt->m_valid_rgb && hwc_has_valid_alpha(tgt) == req_valid_alpha) ? tgt : NULL;
	}

	end_block = ((half + written_pages) * GS_BLOCKS_PER_PAGE) - 1;
	if (tgt && tgt->m_age <= 1)
	{
		/* Half clears write whole pages: half the target rounded up to a
		 * page edge (Dropship: halves 128 high of a 224 buffer) */
		const gs_recti* valid = (const gs_recti*)&tgt->m_valid;
		int tw = tgt->m_unscaled_size.x;
		int th = tgt->m_unscaled_size.y;
		float vz, vw;
		if ((th / 2) & (fpsm->pgs.y - 1))
		{
			th = ((th / 2) + (fpsm->pgs.y - 1)) & ~(fpsm->pgs.y - 1);
			th *= 2;
		}
		/* an odd full width done as half (FF7 DoC, 7 to 4) */
		if ((c->FRAME.FBW * 2) == (tgt->m_TEX0.TBW + 1))
			end_block = gs_psm_end_block_unwrapped_for_memory(tgt->m_base_block, tgt->m_TEX0.TBW + 1, tgt->m_TEX0.PSM, tw, th, vm);
		else
			end_block = gs_psm_end_block_unwrapped_for_memory(tgt->m_base_block,
				(c->FRAME.FBW == (tgt->m_TEX0.TBW / 2)) ? tgt->m_TEX0.TBW : c->FRAME.FBW, tgt->m_TEX0.PSM, tw, th, vm);

		/* Siren double half clears horizontally, half FBW, not vertically:
		 * the draw's far edges clamped into the valid rect, over its own
		 * (GSVector4i::rintersect, lanes z and w) */
		vz = (float)pcsx2_min_i(pcsx2_max_i(rr->z, valid->x), valid->z) / (float)valid->z;
		vw = (float)pcsx2_min_i(pcsx2_max_i(rr->w, valid->y), valid->w) / (float)valid->w;
		horizontal = vz < vw;
	}
	else if (((env->CTXT[next_ctx].FRAME.FBW + 1) & ~1u) == c->FRAME.FBW * 2)
		horizontal = true;

	/* clearing over the middle of this target */
	if ((((half + written_pages) * GS_BLOCKS_PER_PAGE) - 1) > end_block)
		return false;

	/* the clear rect doubled */
	if (horizontal)
	{
		const int width = rr->z - rr->x;
		rr->z = (int)(w_pages * (u32)fpsm->pgs.x);
		rr->z += rr->x + width;
		if ((u32)((rr->z + 63) / 64) > c->FRAME.FBW)
			c->FRAME.FBW *= 2;
	}
	else
	{
		const int height = rr->w - rr->y;
		/* (FBW a raw register field, zero legal: read through the clamp) */
		rr->w = (int)(((half - base) / pcsx2_max_u(c->FRAME.FBW, 1u)) * (u32)fpsm->pgs.y);
		rr->w += rr->y + height;
	}
	one.x = 1;
	one.y = 1;
	gs_hw_replace_vertices_with_sprite(r, rr, &one);

	/* the target being blown away not looked up or made */
	if (fpsm->trbpp >= zpsm->trbpp)
	{
		gs_hw_set_new_frame(r, base * GS_BLOCKS_PER_PAGE, c->FRAME.FBW, c->FRAME.PSM);
		c->ZBUF.ZMSK = 1;
		*no_rt       = false;
		*no_ds       = true;
	}
	else
	{
		gs_hw_set_new_zbuf(r, base * GS_BLOCKS_PER_PAGE, c->ZBUF.PSM);
		c->FRAME.FBMSK = 0xFFFFFFFFu;
		*no_rt         = true;
		*no_ds         = false;
	}

	/* the targets at the half point overwritten */
	{
		const gs_tc_drop_env* e = gs_tc_drop_env_of(g_tc);
		gs_tc_invalidate_type(e, GS_TC_RENDER_TARGET, half * GS_BLOCKS_PER_PAGE, PSMCT32, 0, false, NULL);
		gs_tc_invalidate_type(e, GS_TC_DEPTH_STENCIL, half * GS_BLOCKS_PER_PAGE, PSMCT32, 0, false, NULL);
	}
	return true;
}

/* A colour as a 16-bit pixel: alpha's top bit, five bits each of RGB */
static INLINE u16 hwc_color16(u32 c)
{
	return (u16)(((c >> 16) & 0x8000u) | ((c >> 9) & 0x7C00u) | ((c >> 6) & 0x7E0u) | ((c >> 3) & 0x1Fu));
}

void gs_hw_clear_gs_local_memory(gs_renderer_hw* r, const gs_offset* off, const gs_recti* rc, u32 vert_color)
{
	struct gs_state* s     = &r->gs;
	u8* const vm8          = GS_STATE_LM(s)->m_vm8;
	/* a 32-bit frame with its alpha masked: written as 24 bits */
	const u32 psm          = ((u32)off->psm == PSMCT32 && r->hw.m_cached_ctx.FRAME.FBMSK == 0xFF000000u) ? (u32)PSMCT24 : (u32)off->psm;
	const int format       = HWC_PSM(psm)->fmt;
	const gs_int2 pgs      = HWC_PSM(psm)->pgs;
	const u32 fbw          = r->hw.m_cached_ctx.FRAME.FBW;
	const u32 pages_wide   = (u32)rc->z / 64u;
	const int left         = rc->x;
	const int right        = rc->z;
	const int bottom       = rc->w;
	int top                = rc->y;
	int x, y;

	/* The whole pages first: they are linear in memory, a vector fill;
	 * then what is left, pixel by pixel. (Not past the frame's width.) */
	if (left == 0 && top == 0 && (right & (pgs.x - 1)) == 0 && pages_wide <= fbw)
	{
		const u32 pixels_per_page     = (u32)(pgs.x * pgs.y);
		const int page_aligned_bottom = bottom & ~(pgs.y - 1);
		u32 current_page              = (u32)off->bp >> 5;

		if (format == GS_PSM_FMT_32 || format == GS_PSM_FMT_24 || format == GS_PSM_FMT_16)
		{
			const u32 vecs = (pages_wide * pixels_per_page) / (format == GS_PSM_FMT_16 ? 8u : 4u);
			const gs_vec4i mask = gs_v4i_set32((int32_t)0xFF000000u);
			const gs_vec4i vcolor = (format == GS_PSM_FMT_32) ? gs_v4i_set32((int32_t)vert_color)
				: (format == GS_PSM_FMT_24) ? gs_v4i_set32((int32_t)(vert_color & 0x00FFFFFFu))
				: gs_v4i_set32((int32_t)(0x00010001u * hwc_color16(vert_color)));
			for (; top < page_aligned_bottom; top += pgs.y, current_page += fbw)
			{
				gs_vec4i* p;
				gs_vec4i* p_end;
				current_page &= (GS_MAX_PAGES - 1);
				p     = (gs_vec4i*)(vm8 + current_page * GS_PAGE_SIZE);
				p_end = p + vecs;
				if (format == GS_PSM_FMT_24)
				{
					/* the alpha byte kept */
					for (; p != p_end; p++)
						gs_v4i_store(p, gs_v4i_or(gs_v4i_and(gs_v4i_load(p), mask), vcolor));
				}
				else
				{
					for (; p != p_end; p++)
						gs_v4i_store(p, vcolor);
				}
			}
		}
	}

	if (format == GS_PSM_FMT_32 || format == GS_PSM_FMT_24)
	{
		/* (as WritePixel32 / WritePixel24; off's own sizes are 32-bit
		 * swizzle's for every format here: GSOffset::assertSizesMatch
		 * changed nothing, and off is read where it is) */
		u32* const vm32      = (u32*)vm8;
		const bool keep_a    = format == GS_PSM_FMT_24;
		const u32 color      = keep_a ? (vert_color & 0x00FFFFFFu) : vert_color;
		for (y = top; y < bottom; y++)
		{
			gs_pa_helper pa;
			gs_pa_init(&pa, off, 0, y);
			for (x = left; x < right; x++)
			{
				u32* const px = &vm32[gs_pa_value(&pa, x)];
				*px = keep_a ? ((*px & 0xFF000000u) | color) : color;
			}
		}
	}
	else if (format == GS_PSM_FMT_16)
	{
		/* (as WritePixel16; off's sizes 16-bit swizzle's, likewise) */
		u16* const vm16      = (u16*)vm8;
		const u16 color      = hwc_color16(vert_color);
		for (y = top; y < bottom; y++)
		{
			gs_pa_helper pa;
			gs_pa_init(&pa, off, 0, y);
			for (x = left; x < right; x++)
				vm16[gs_pa_value(&pa, x)] = color;
		}
	}
}

bool gs_hw_try_gs_mem_clear(gs_renderer_hw* r, bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp,
	bool no_ds, bool preserve_z, bool invalidate_z, u32 ds_end_bp)
{
	struct gs_state* s     = &r->gs;
	gs_hw_cached_ctx* c    = &r->hw.m_cached_ctx;
	const u32 vm           = GS_STATE_LM(s)->m_vm_bytes;
	const gs_recti* rr     = HWC_R(r);

	if (vm == 2u * VM_SIZE && gs_zbuf_page_for_memory(&c->ZBUF, vm) >= 512u)
		return false;
	if (s->m_primitive_covers_without_gaps == GS_GAPS_FOUND)
		return false;
	/* One clear of the whole buffer; some games clear a screen in
	 * columns, which this leaves */
	if ((rr->z - rr->x) < (((int)c->FRAME.FBW - 1) * 64))
		return false;

	if (!no_rt && !preserve_rt)
	{
		const gs_offset* fb = &s->m_context->offset.fb;
		gs_hw_clear_gs_local_memory(r, fb, rr, gs_hw_constant_clear_color(r));
		if (invalidate_rt)
		{
			const u32 fbp = gs_frame_block_for_memory(&c->FRAME, vm);
			gs_upload_queue q;
			gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), (u32)fb->bp, gs_offset_bw(fb), (u32)fb->psm, (const int*)rr, false,
				NULL, 0);
			gs_tc_invalidate_contained_targets(gs_tc_drop_env_of(g_tc),
				gs_psm_start_block_for_memory(fbp, c->FRAME.FBW, c->FRAME.PSM, rr->x, rr->y, vm), rt_end_bp, c->FRAME.PSM);

			/* the clear, for whatever reads the memory before the GPU's
			 * copy of it is written back */
			memset(&q, 0, sizeof(q));
			q.draw          = gs_state_n;
			memcpy(&q.rect, rr, sizeof(*rr));
			q.blit.DBP      = fbp;
			q.blit.DBW      = c->FRAME.FBW;
			q.blit.DPSM     = c->FRAME.PSM;
			q.zero_clear    = true;
			gs_state_push_draw_transfer(s, &q);
		}
	}

	if (!no_ds && !preserve_z)
	{
		const gs_offset* zb = &s->m_context->offset.zb;
		gs_hw_clear_gs_local_memory(r, zb, rr, s->m_vertex.buff[1].f.XYZ.Z);
		if (invalidate_z)
		{
			gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), (u32)zb->bp, gs_offset_bw(zb), (u32)zb->psm, (const int*)rr, false,
				NULL, 0);
			gs_tc_invalidate_contained_targets(gs_tc_drop_env_of(g_tc),
				gs_psm_start_block_for_memory(gs_zbuf_block_for_memory(&c->ZBUF, vm), c->FRAME.FBW, c->ZBUF.PSM, rr->x, rr->y, vm),
				ds_end_bp, c->ZBUF.PSM);
		}
	}

	return (invalidate_rt || no_rt) && (invalidate_z || no_ds);
}
