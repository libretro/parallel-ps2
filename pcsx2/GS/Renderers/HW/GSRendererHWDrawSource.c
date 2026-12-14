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

/* A draw's source fitted to its targets (the fifth part of
 * GSRendererHW::Draw, as it was in C++): texture shuffles detected, a
 * split one left for later, a channel shuffle found and its source made
 * the target, a repeat the source cannot do moved to a clamp or the
 * shader, the mip levels uploaded, and the targets' 32-bit flags.
 * tests/gshwdrawsource holds this to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCInvalidate.h"
#include "GSTCSourceUpdate.h"
#include "GSTCSurface.h"
#include "../Common/GSTextureBase.h"
#include "../../GSDepthAddress.h"
#include "../../GSDrawQuery.h"
#include "../../GSOffset.h"
#include "../../GSPsm.h"

/* A channel shuffle reading the target it draws: the source made the
 * target's own, and the shuffle's range kept, for the draws repeating it */
static void hwds_channel_shuffle(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_source* src)
{
	struct gs_state* const gs = &r->gs;
	gs_hw_state* const h      = &r->hw;

	if (!src->m_target)
	{
		gs_tc_replace_source_texture(g_tc, src, rt->m_texture, rt->m_scale, rt->m_unscaled_size.x, rt->m_unscaled_size.y,
			NULL, true);
		src->m_from_target = rt;
		src->m_from_target_TEX0 = rt->m_TEX0;
		src->m_from_target_base_block = rt->m_base_block;
		src->m_target = true;
		src->m_target_direct = true;
		src->m_valid_rect = rt->m_valid;
		src->m_alpha_minmax.min = (u8)rt->m_alpha_min;
		src->m_alpha_minmax.max = (u8)rt->m_alpha_max;
	}

	gs->m_channel_shuffle = true;
	h->m_channel_shuffle_partial = false;
	h->m_channel_shuffle_page_copy = false;
	h->m_last_channel_shuffle_fbmsk = gs->m_context->FRAME.FBMSK;
	if (rt)
	{
		const gs_int2 pgs = gs_psm[rt->m_TEX0.PSM].pgs;
		h->m_last_channel_shuffle_fbp = rt->m_base_block;
		h->m_last_channel_shuffle_tbw = rt->m_TEX0.TBW;
		h->m_last_channel_shuffle_pgs.x = pgs.x;
		h->m_last_channel_shuffle_pgs.y = pgs.y;
		/* Urban Chaos goes from Z16 to C32: the target's own end block */
		if (!src->m_from_target || gs_psm[src->m_from_target_TEX0.PSM].bpp != gs_psm[rt->m_TEX0.PSM].bpp)
			h->m_last_channel_shuffle_end_block = rt->m_end_block;
		else
			h->m_last_channel_shuffle_end_block = rt->m_base_block + (src->m_from_target->m_end_block - src->m_from_target_TEX0.TBP0);

		if (h->m_last_channel_shuffle_end_block < rt->m_base_block)
			h->m_last_channel_shuffle_end_block += gs_depth_block_mask(gs->m_mem.lm.m_vm_bytes) + 1u;

		/* the target's, if it reaches further */
		if (h->m_last_channel_shuffle_end_block < rt->m_end_block)
			h->m_last_channel_shuffle_end_block = rt->m_end_block;
	}
}

/* A source from a target not the texture's size samples its edges
 * otherwise: a repeat the game makes of what it has is clamped, one that
 * wraps back onto good data repeated in the shader. (Garbage beyond the
 * target the game would have read anyway.) */
static void hwds_repeat(gs_renderer_hw* r, bool u, int size, int t_size, float tmin, float tmax)
{
	GIFRegCLAMP* const C = &r->hw.m_cached_ctx.CLAMP;
	/* (the shader's region repeat does not upscale: avoided where it can
	 * be) */
	if (size < t_size && tmin > (float)-(t_size - size) && tmax < (float)t_size)
	{
		/* only into data not there, never round onto good: a clamp */
		if (u)
			C->WMS = CLAMP_CLAMP;
		else
			C->WMT = CLAMP_CLAMP;
	}
	else if (u)
	{
		C->WMS = CLAMP_REGION_REPEAT;
		C->MINU = (1u << r->hw.m_cached_ctx.TEX0.TW) - 1u;
		C->MAXU = 0;
	}
	else
	{
		C->WMT = CLAMP_REGION_REPEAT;
		C->MINV = (1u << r->hw.m_cached_ctx.TEX0.TH) - 1u;
		C->MAXV = 0;
	}
}

/* The source's mip levels past the one drawn, uploaded from local memory:
 * none generated after */
static void hwds_upload_levels(gs_renderer_hw* r, gs_tc_source* src, GIFRegCLAMP MIP_CLAMP, gs_tex_minmax* tmm)
{
	struct gs_state* const gs = &r->gs;
	gs_hw_state* const h      = &r->hw;
	float* const vtmin        = (float*)(void*)&gs->m_vt.m_min.t;
	float* const vtmax        = (float*)(void*)&gs->m_vt.m_max.t;
	const bool linear         = (gs->m_vt.m_filter.value & (1u << 3)) != 0;
	const gs_recti coverage   = tmm->coverage;
	float tmin[4], tmax[4];
	int layer, i;

	memcpy(tmin, vtmin, sizeof(tmin));
	memcpy(tmax, vtmax, sizeof(tmax));

	for (layer = h->m_lod.x + 1; layer <= h->m_lod.y; layer++)
	{
		GIFRegTEX0 MIP_TEX0;
		{
			const gs_draw_query q = gs_state_draw_query(gs);
			MIP_TEX0 = gs_draw_tex0_layer(&q, (u32)layer);
		}

		MIP_CLAMP.MINU >>= 1;
		MIP_CLAMP.MINV >>= 1;
		MIP_CLAMP.MAXU >>= 1;
		MIP_CLAMP.MAXV >>= 1;

		for (i = 0; i < 4; i++)
		{
			vtmin[i] *= 0.5f;
			vtmax[i] *= 0.5f;
		}

		{
			const gs_draw_query q = gs_state_draw_query(gs);
			*tmm = gs_draw_texture_min_max(&q, MIP_TEX0, MIP_CLAMP, linear, false);
		}

		{
			const gs_tc_hash_read rd = gs_tc_hash_read_of(g_tc, NULL);
			gs_tc_source_update_layer(src, &MIP_TEX0, (const int*)(const void*)&tmm->coverage, layer - h->m_lod.x, &rd);
		}
	}

	/* (provided: none to generate) */
	((gs_texture*)src->m_texture)->m_needs_mipmaps_generated = false;
	memcpy(vtmin, tmin, sizeof(tmin));
	memcpy(vtmax, tmax, sizeof(tmax));

	/* the coverage drawn, as it was */
	tmm->coverage = coverage;
}

bool gs_hw_draw_source(gs_renderer_hw* r, gs_hw_draw_start* d)
{
	struct gs_state* const gs  = &r->gs;
	gs_hw_state* const h       = &r->hw;
	gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	const u32 vm_bytes         = gs->m_mem.lm.m_vm_bytes;
	gs_tc_target* const rt     = d->draw_rt;
	gs_tc_target* const ds     = d->draw_ds;
	gs_tc_source* const src    = d->draw_src;

	if (gs->m_process_texture)
	{
		/* (the clamp as the game set it, for the levels: not the repeat
		 * moved below) */
		const GIFRegCLAMP MIP_CLAMP = cc->CLAMP;
		const u32 fb = gs_frame_block_for_memory(&cc->FRAME, vm_bytes);
		int tw, th;
		bool is_shuffle;
		gs_point unscaled_size;

		/* texture shuffles: the draw classified, m_texture_shuffle_info */
		if (rt)
		{
			gs_hw_detect_texture_shuffle(r);
			gs_hw_detect_texture_shuffle_second_pass(r, rt, src);
		}

		if (h->m_texture_shuffle_info.type != GS_HW_TS_NONE && gs_hw_is_split_texture_shuffle(r, rt))
		{
			/* TEX0 at the frame leaves a source in the cache that the draw
			 * would use unsafely: out */
			if (fb == cc->TEX0.TBP0)
			{
				const gs_offset* const off = &gs->m_context->offset.fb;
				gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), (u32)off->bp, gs_offset_bw(off), (u32)off->psm,
					(const int*)(const void*)&gs->m_r, false, NULL, 0);
			}

			gs_hw_cleanup_draw(r, true);
			return false;
		}

		if ((src->m_target || fb == cc->TEX0.TBP0) && gs_hw_is_possible_channel_shuffle(r)
			&& gs_hw_is_channel_shuffle_identity(r, !gs_hw_is_page_copy(r)))
			hwds_channel_shuffle(r, rt, src);
		else
			gs->m_channel_shuffle = false;

		tw = 1 << d->draw_TEX0.TW;
		th = 1 << d->draw_TEX0.TH;
		is_shuffle = gs->m_channel_shuffle || h->m_texture_shuffle_info.type != GS_HW_TS_NONE;

		if (src->m_target)
		{
			int sz[2];
			gs_tc_region_size(src->m_region, src->m_unscaled_size.x, src->m_unscaled_size.y, sz);
			unscaled_size.x = sz[0];
			unscaled_size.y = sz[1];
		}
		else
			unscaled_size = src->m_unscaled_size;

		{
			const float* const tmin = (const float*)(const void*)&gs->m_vt.m_min.t;
			const float* const tmax = (const float*)(const void*)&gs->m_vt.m_max.t;
			if (!is_shuffle && cc->CLAMP.WMS == CLAMP_REPEAT && (d->draw_tmm.uses_boundary & GS_USES_BOUNDARY_U)
				&& unscaled_size.x != tw)
				hwds_repeat(r, true, unscaled_size.x, tw, tmin[0], tmax[0]);
			if (!is_shuffle && cc->CLAMP.WMT == CLAMP_REPEAT && (d->draw_tmm.uses_boundary & GS_USES_BOUNDARY_V)
				&& unscaled_size.y != th)
				hwds_repeat(r, false, unscaled_size.y, th, tmin[1], tmax[1]);
		}

		/* the levels past the one drawn */
		if (d->draw_mipmap_active && !gs_psm[cc->TEX0.PSM].depth && !src->m_from_hash_cache)
			hwds_upload_levels(r, src, MIP_CLAMP, &d->draw_tmm);
	}

	/* The target's texture shuffle flag set or cleared: the cache only
	 * sets it, and a target used as a real 16 bits one must lose it */
	if (rt)
		rt->m_32_bits_fmt = h->m_texture_shuffle_info.type != GS_HW_TS_NONE || gs_psm[cc->FRAME.PSM].bpp != 16;

	/* the depth target's too (Jackie Chan Adventures: C32 to Z16 after a
	 * clear) */
	if (ds)
		ds->m_32_bits_fmt = gs_psm[cc->ZBUF.PSM].bpp != 16;

	return true;
}
