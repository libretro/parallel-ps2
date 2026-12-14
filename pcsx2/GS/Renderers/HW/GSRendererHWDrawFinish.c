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

/* A draw finished (the last part of GSRendererHW::Draw, as it was in
 * C++): a clear done on the targets, their dirty areas brought up, the
 * game's hooks, the sprite fixes for upscaling, the draw sent, and what
 * it wrote invalidated in the cache. tests/gshwdrawfinish holds this to
 * that C++. */

#include "common/Pcsx2Defs.h"

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCDisplay.h"
#include "GSTCInvalidate.h"
#include "GSTCSurface.h"
#include "../Common/GSDirtyRect.h"
#include "../../GSOffset.h"
#include "../../GSPsm.h"
#include "../../gs_vector.h"

static bool hwdf_shuffle(const gs_renderer_hw* r) { return r->hw.m_texture_shuffle_info.type != GS_HW_TS_NONE; }

/* Whether t's dirty area reaches into the draw's rect */
static bool hwdf_dirty_in_rect(const gs_tc_target* t, const int mr[4])
{
	int v[4];
	int i;

	if (t->m_dirty.count == 0)
		return false;
	gs_v4i_storeu(v, gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, t->m_TEX0.PSM, t->m_unscaled_size.x,
		t->m_unscaled_size.y));
	/* (rintersect: each edge clamped into the rect) */
	for (i = 0; i < 4; i++)
	{
		const int lo = mr[i & 1], hi = mr[2 + (i & 1)];
		v[i] = v[i] > lo ? v[i] : lo;
		v[i] = v[i] < hi ? v[i] : hi;
	}
	return v[0] < v[2] && v[1] < v[3];
}

/* The upscaling fixes of a sprite draw: half a pixel added where the
 * vertices leave holes (Ace Combat, Tekken), the texture's offsets
 * rounded. Not on a source the sample map reads: its texels come from
 * the coordinates as the game gave them. */
static void hwdf_fix_sprites(gs_renderer_hw* r, const gs_hw_draw_start* d)
{
	struct gs_state* const gs = &r->gs;
	gs_tc_source* const src   = d->draw_src;
	union gs_vertex* const v  = gs->m_vertex.buff;
	const u32 count           = gs->m_vertex.next;

	if (GSConfig.UserHacks_AlignSpriteX)
	{
		/* (the first primitive only, for speed) */
		const int win_position       = v[1].f.XYZ.X - gs->m_context->XYOFFSET.OFX;
		const bool unaligned_position = (win_position & 0xF) == 8;
		const bool unaligned_texture  = (v[1].f.U & 0xF) == 0 && gs->PRIM->FST;
		const bool hole_in_vertex     = count < 4 || v[1].f.XYZ.X != v[2].f.XYZ.X;
		if (hole_in_vertex && unaligned_position && (unaligned_texture || !gs->PRIM->FST))
		{
			/* vertices sit on whole pixels, texels on halves: half a
			 * pixel more of coverage */
			u32 i;
			for (i = 0; i < count; i += 2)
			{
				v[i + 1].f.XYZ.X += 8;
				if (unaligned_texture)
					v[i + 1].f.U += 8;
			}
		}
	}

	if (gs->PRIM->FST && d->draw_sprite_tex && !(src && src->m_scaled_indexed) && !gs_hw_is_sample_map_draw(r, src))
	{
		const bool linear = (gs->m_vt.m_filter.value & (1u << 3)) != 0;
		if (GSConfig.UserHacks_RoundSprite > 1 || (GSConfig.UserHacks_RoundSprite == 1 && !linear))
		{
			if (linear)
				gs_hw_round_sprite_offset_linear(r);
			else
				gs_hw_round_sprite_offset_nearest(r);
		}
	}
}

void gs_hw_draw_finish(gs_renderer_hw* r, gs_hw_draw_start* d)
{
	struct gs_state* const gs  = &r->gs;
	gs_hw_state* const h       = &r->hw;
	gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	gs_tc_target* const rt     = d->draw_rt;
	gs_tc_target* const ds     = d->draw_ds;
	gs_tc_source* const src    = d->draw_src;
	const u32 vm_bytes         = gs->m_mem.lm.m_vm_bytes;
	const int* const mr        = (const int*)(const void*)&gs->m_r;
	bool skip_draw             = false;
	int real_rect[4];

	if (!GSConfig.UserHacks_DisableSafeFeatures && d->draw_mem_clear)
		skip_draw = gs_hw_try_target_clear(r, rt, ds, d->draw_preserve_rt_color, d->draw_preserve_depth);

	/* the preloaded data brought up: the targets marked drawn by now */
	if (rt)
	{
		if (rt->m_last_draw >= gs_state_n || hwdf_shuffle(r) || gs->m_channel_shuffle || hwdf_dirty_in_rect(rt, mr))
		{
			const u32 alpha      = cc->FRAME.FBMSK >> 24;
			const u32 alpha_mask = gs_psm[cc->FRAME.PSM].fmsk >> 24;
			gs_tc_target_update(rt, hwdf_shuffle(r) || (alpha != 0 && (alpha & alpha_mask) != alpha_mask)
				|| (!alpha && gs_hw_alpha_min_max(r)->max > 128));
		}
		else
			rt->m_age = 0;
	}
	if (ds)
	{
		if (ds->m_last_draw >= gs_state_n || hwdf_shuffle(r) || gs->m_channel_shuffle || hwdf_dirty_in_rect(ds, mr))
			gs_tc_target_update(ds, false);
		else
			ds->m_age = 0;
	}

	/* the target under a shared source changed texture */
	if (src && src->m_shared_texture && src->m_texture != src->m_from_target->m_texture)
		src->m_texture = src->m_from_target->m_texture;

	if (h->m_oi && !h->m_oi(r, rt ? rt->m_texture : NULL, ds ? ds->m_texture : NULL, src))
	{
		gs_hw_cleanup_draw(r, true);
		return;
	}
	if (!gs_hw_oi_blit_fmv(r, rt, src, mr))
	{
		gs_hw_cleanup_draw(r, true);
		return;
	}

	/* not on targets drawn small: post-processing gets messy; native
	 * data from memory is fixed all the same (Dragon Quest 8's font) */
	if (gs_hw_can_upscale() && gs->m_vt.m_primclass == GS_SPRITE_CLASS && rt && rt->m_scale > 1.0f)
		hwdf_fix_sprites(r, d);

	real_rect[0] = mr[0];
	real_rect[1] = mr[1];
	real_rect[2] = mr[2];
	real_rect[3] = mr[3];

	if (!skip_draw)
		gs_hw_draw_prims(r, rt, ds, src, &d->draw_tmm);

	/* the temporary source before the rest, or it is freed twice */
	gs_tc_drop_temporary(g_tc);

	/* the old targets a double buffer grew over */
	if (d->draw_old_rt)
		gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), GS_TC_RENDER_TARGET, d->draw_old_rt->m_base_block, PSMCT32, 0, false,
			NULL);
	if (d->draw_old_ds)
		gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), GS_TC_DEPTH_STENCIL, d->draw_old_ds->m_base_block, PSMCT32, 0, false,
			NULL);

	/* (the draw may have changed the shuffle state: read again) */
	if ((d->draw_fm & d->draw_fm_mask) != d->draw_fm_mask && rt)
	{
		const gs_offset* const off = &gs->m_context->offset.fb;
		const bool shuffle         = hwdf_shuffle(r);
		const u32 fbmsk            = shuffle ? gs_hw_texture_shuffle_fbmsk(r) : d->draw_fm;
		/* (no more than twice the display's height: double buffering) */
		gs_tc_target_update_validity(rt, real_rect,
			d->draw_can_update_size || (real_rect[3] <= d->draw_resolution.y * 2 && !shuffle));
		gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), (u32)off->bp, gs_offset_bw(off), (u32)off->psm, real_rect,
			false, NULL, fbmsk);
		/* the depth written over at the frame's base goes */
		gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), GS_TC_DEPTH_STENCIL, gs_frame_block_for_memory(&cc->FRAME, vm_bytes),
			cc->FRAME.PSM, fbmsk, false, ds);
	}

	if (d->draw_zm != 0xffffffffu && ds)
	{
		const gs_offset* const off = &gs->m_context->offset.zb;
		gs_tc_target_update_validity(ds, real_rect,
			d->draw_can_update_size || (real_rect[3] <= d->draw_resolution.y * 2 && !hwdf_shuffle(r)));
		gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), (u32)off->bp, gs_offset_bw(off), (u32)off->psm, real_rect,
			false, NULL, 0);
		/* the colour written over at the depth's base goes */
		gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), GS_TC_RENDER_TARGET, gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes),
			cc->ZBUF.PSM, d->draw_zm, false, rt);
	}

	if (rt)
	{
		rt->m_last_draw      = gs_state_n;
		rt->m_drawn_at_width = cc->FRAME.FBW == rt->m_TEX0.TBW && !hwdf_shuffle(r) && !gs->m_channel_shuffle;
	}
	if (ds)
		ds->m_last_draw = gs_state_n;

	gs_hw_cleanup_draw(r, false);
}
