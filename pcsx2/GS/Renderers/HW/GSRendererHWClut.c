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

/* Whether a draw makes a CLUT (GSRendererHW::HasEEUpload, PossibleCLUTDraw
 * and PossibleCLUTDrawAggressive, as they were in C++): a small flat draw
 * of a palette's size and format, near the next CLUT, drawn on the CPU so
 * local memory has the palette, or on the GPU where a clean target has
 * the texture it reads. tests/gshwclut holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "GSTCTargetOps.h"
#include "GSTCTranslate.h"
#include "../Common/GSDirtyRect.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"

#define HWC_V4F(v) ((const gs_rectf*)(const void*)&(v))
/* the vertex trace's bits, as the C++ unions name them */
#define HWC_EQ_Z              (1u << 18)
#define HWC_FILTER_OPT_LINEAR (1u << 3)

/* GSVector4i::rintersect(r).eq(r): v with each edge moved inside r, r */
static int hwc_clamp(int v, int lo, int hi)
{
	v = v > lo ? v : lo;
	return v < hi ? v : hi;
}
static bool hwc_covers(const int v[4], const int r[4])
{
	return hwc_clamp(v[0], r[0], r[2]) == r[0] && hwc_clamp(v[1], r[1], r[3]) == r[1] && hwc_clamp(v[2], r[0], r[2]) == r[2]
		&& hwc_clamp(v[3], r[1], r[3]) == r[3];
}
/* ... and !rintersect(r).rempty() */
static bool hwc_meets(const int v[4], const int r[4])
{
	return hwc_clamp(v[0], r[0], r[2]) < hwc_clamp(v[2], r[0], r[2]) && hwc_clamp(v[1], r[1], r[3]) < hwc_clamp(v[3], r[1], r[3]);
}

bool gs_hw_has_ee_upload(gs_renderer_hw* r, const int rc[4])
{
	struct gs_state* const gs              = &r->gs;
	const GIFRegTEX0* const T              = &r->hw.m_cached_ctx.TEX0;
	const gs_upload_queue* const transfers = gs_state_draw_transfers(gs);
	u32 n;

	for (n = 0; n < (u32)gs->m_draw_transfers.count; n++)
	{
		const gs_upload_queue* const iter = &transfers[n];
		if (iter->draw == (gs_state_n - 1) && iter->blit.DBP == T->TBP0 && gs_util_has_shared_bits(iter->blit.DPSM, T->PSM))
		{
			int rect[4];
			memcpy(rect, rc, sizeof(rect));
			if (!gs_util_has_compatible_bits(iter->blit.DPSM, T->PSM))
			{
				const gs_recti* const ir = (const gs_recti*)(const void*)&iter->rect;
				gs_tc_area a, b;
				gs_tc_surface_offset so;
				a.psm     = iter->blit.DPSM;
				a.bp      = iter->blit.DBP;
				a.bw      = iter->blit.DBW;
				a.rect[0] = ir->x;
				a.rect[1] = ir->y;
				a.rect[2] = ir->z;
				a.rect[3] = ir->w;
				b.psm     = T->PSM;
				b.bp      = T->TBP0;
				b.bw      = T->TBW;
				memcpy(b.rect, rc, sizeof(b.rect));
				so = gs_tc_surface_offset_find(&g_tc->offsets, &a, &b);
				memcpy(rect, so.b2a, sizeof(rect));
			}
			if (hwc_covers(rect, rc))
				return true;
		}
	}
	return false;
}

/* GIFRegTEST::GetAFAIL: RGB only is FB only on a frame not 32 bits */
static u32 hwc_afail(const GIFRegTEST* t, u32 fpsm)
{
	return (t->AFAIL == AFAIL_RGB_ONLY && (fpsm & 0xF) != 0) ? (u32)AFAIL_FB_ONLY : t->AFAIL;
}

int gs_hw_possible_clut_draw(gs_renderer_hw* r)
{
	struct gs_state* const gs     = &r->gs;
	const gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	const u32 vm_bytes            = gs->m_mem.lm.m_vm_bytes;
	const u32 frame_bp            = gs_frame_block_for_memory(&cc->FRAME, vm_bytes);
	const gs_clut* const clut     = &gs->m_mem.m_clut.m_c;
	const gs_rectf* const pn      = HWC_V4F(gs->m_vt.m_min.p);
	const gs_rectf* const px      = HWC_V4F(gs->m_vt.m_max.p);
	const gs_psm_attr* psm;
	float page_width, page_height, draw_width, draw_height;
	bool fb_only, draw_divider_match, valid_size;
	u32 disp0, disp1;
	int i;
	static const int hwc_valid_sizes[4] = {8, 16, 32, 64};

	/* no shuffles */
	if (gs->m_channel_shuffle || r->hw.m_texture_shuffle_info.type != GS_HW_TS_NONE)
		return GS_HW_CLUT_DRAW_NONE;

	/* Simple draws: no alpha testing but of a frame only write, no Z
	 * writes but for points (a palette with Z left on), flat Z, no
	 * mipmapping */
	fb_only = cc->TEST.ATE && hwc_afail(&cc->TEST, cc->FRAME.PSM) == AFAIL_FB_ONLY && cc->TEST.ATST == ATST_NEVER;
	if (!cc->ZBUF.ZMSK && !fb_only && !(gs->m_vt.m_primclass == GS_POINT_CLASS))
		return GS_HW_CLUT_DRAW_NONE;
	if (((gs->m_vt.m_eq.value & HWC_EQ_Z) != 0) != 1)
		return GS_HW_CLUT_DRAW_NONE;
	if (gs->m_context->TEX1.MXL)
		return GS_HW_CLUT_DRAW_NONE;

	/* Not a picture being shown (which stops NFS HP2 Busted's screens, a
	 * shuffle with a mask, glitchy anyway) */
	disp0 = gs->m_regs->DISP[0].DISPFB.FBP << 5;
	disp1 = gs->m_regs->DISP[1].DISPFB.FBP << 5;
	if (disp0 == frame_bp || disp1 == frame_bp
		|| (gs->m_process_texture && (disp0 == cc->TEX0.TBP0 || disp1 == cc->TEX0.TBP0) && !(clut->write.dirty & 2)))
		return GS_HW_CLUT_DRAW_NONE;

	/* no large targets: within a page's width */
	if (gs->m_process_texture && (cc->FRAME.FBW != 1 && cc->TEX0.TBW == cc->FRAME.FBW))
		return GS_HW_CLUT_DRAW_NONE;

	/* a CLUT drawn with a CLUT is most likely a channel shuffle */
	if (gs->m_process_texture && gs_psm[cc->TEX0.PSM].pal > 0)
		return GS_HW_CLUT_DRAW_NONE;

	/* the CLUT's format and the frame's the same size */
	psm = &gs_psm[cc->FRAME.PSM];
	if (gs_psm[clut->write.TEX0.CPSM].bpp != psm->bpp)
		return GS_HW_CLUT_DRAW_NONE;

	/* starting within the page */
	page_width  = (float)psm->pgs.x;
	page_height = (float)psm->pgs.y;
	if (gs_floorf(pn->x) < 0 || gs_floorf(pn->y) < 0 || gs_floorf(pn->x) > page_width || gs_floorf(pn->y) > page_height)
		return GS_HW_CLUT_DRAW_NONE;

	/* Widths of 8 to 64 in steps of a power of two: points 0-7
	 * inclusive, sprites 0-16 exclusive (AC5 misdetected otherwise) */
	draw_divider_match = false;
	for (i = 0; i < 4; i++)
	{
		draw_divider_match = (gs->m_vt.m_primclass == GS_POINT_CLASS) ? ((gs_f2i(px->x + 1) & ~1) == hwc_valid_sizes[i])
																	   : (gs_f2i(px->x) == hwc_valid_sizes[i]);
		if (draw_divider_match)
			break;
	}

	/* CLUT sized, at least: a line at a time (Guitar Hero - Metallica),
	 * many at once in 64x256 (Driver Parallel Lines) */
	draw_width  = px->x - pn->x;
	draw_height = px->y - pn->y;
	valid_size  = (draw_width >= 7.0f || draw_height >= 1.0f)
		&& (((draw_width < page_width && draw_height <= page_height) || (draw_width == page_width)) && draw_divider_match);
	if (!valid_size)
		return GS_HW_CLUT_DRAW_NONE;

	if (gs->m_process_texture)
	{
		/* What the draw reads, which the GPU must write back first */
		const gs_draw_query q = gs_state_draw_query(gs);
		const gs_tex_minmax tmm = gs_draw_texture_min_max(&q, cc->TEX0, cc->CLAMP, (gs->m_vt.m_filter.value & HWC_FILTER_OPT_LINEAR) != 0, false);
		const int* const rc = (const int*)(const void*)&tmm.coverage;
		gs_tc_target* tgt;

		/* A palette the GPU draws from a target is read back from the
		 * GPU: the draw stays there rather than download the target to
		 * run on the CPU. */
		if (gs_hw_has_ee_upload(r, rc))
			return GS_HW_CLUT_DRAW_CPU;

		tgt = gs_tc_find_overlapping_range(g_tc->lists, cc->TEX0.TBP0,
			gs_psm_end_block_unwrapped(cc->TEX0.TBP0, cc->TEX0.TBW, cc->TEX0.PSM, rc[2], rc[3]));
		if (tgt)
		{
			size_t k;
			bool is_dirty = false;
			gs_tc_target_rt_alpha(tgt, false);
			for (k = 0; k < tgt->m_dirty.count; k++)
			{
				const gs_vec4i d = gs_dirty_rect_get(&tgt->m_dirty.items[k], cc->TEX0.PSM, false);
				int dr[4];
				memcpy(dr, &d, sizeof(dr));
				if (hwc_meets(dr, rc))
				{
					is_dirty = true;
					break;
				}
			}
			if (!is_dirty)
				return GS_HW_CLUT_DRAW_GPU;
		}

		/* On the CPU the draw reads local memory, which needs the
		 * target's data first. */
		if (GSConfig.UserHacks_CPUCLUTRender > 0)
		{
			GIFRegBITBLTBUF BITBLTBUF;
			memset(&BITBLTBUF, 0, sizeof(BITBLTBUF));
			BITBLTBUF.SBP  = cc->TEX0.TBP0;
			BITBLTBUF.SBW  = cc->TEX0.TBW;
			BITBLTBUF.SPSM = cc->TEX0.PSM;
			gs_hw_invalidate_local_mem(r, &BITBLTBUF, rc, false);
		}
	}

	return GS_HW_CLUT_DRAW_CPU;
}

/* More aggressive: anywhere near the CLUT, or points and lines, not too
 * wide. Made for the Sega Model 2 games, which draw a huge gradient and
 * pick lines out of it for a CLUT, about 4000 draws a frame. */
int gs_hw_possible_clut_draw_aggressive(gs_renderer_hw* r)
{
	struct gs_state* const gs        = &r->gs;
	const gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	const u32 cbp_page               = gs->m_mem.m_clut.m_c.write.TEX0.CBP >> 5;

	if (gs->m_channel_shuffle || r->hw.m_texture_shuffle_info.type != GS_HW_TS_NONE)
		return GS_HW_CLUT_DRAW_NONE;

	/* simple draws: no alpha testing, blending, mipmapping or Z writes, a
	 * page wide, flat */
	if (cc->TEST.ATE || gs->PRIM->ABE || gs->m_context->TEX1.MXL || cc->FRAME.FBW != 1 || !cc->ZBUF.ZMSK
		|| ((gs->m_vt.m_eq.value & HWC_EQ_Z) != 0) != 1)
		return GS_HW_CLUT_DRAW_NONE;

	if (!((gs->m_vt.m_primclass == GS_POINT_CLASS || gs->m_vt.m_primclass == GS_LINE_CLASS)
			|| (cbp_page >= cc->FRAME.FBP && (cc->FRAME.FBP + 1U) >= cbp_page && gs->m_vt.m_primclass == GS_SPRITE_CLASS)))
		return GS_HW_CLUT_DRAW_NONE;

	/* nothing invalidated: only kept off the GPU */
	return GS_HW_CLUT_DRAW_CPU;
}
