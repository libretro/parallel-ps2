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

/* A draw prepared, after its start and before its texture (the second
 * part of GSRendererHW::Draw, as it was in C++): the clears found (double
 * half, striped, redundant), whether a texture is read, what of the
 * targets has to be kept, a palette drawn on the CPU, a channel shuffle
 * found, a split clear carried on, the draw moved onto the target that
 * owns its page, a split texture shuffle laid over its pages, and the
 * clears done in local memory without a target. tests/gshwdrawprepare
 * holds this to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCRelayout.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "GSTCTargets.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../gs_rect.h"

/* a.rintersect(b).eq(b): a, each edge moved inside b, is b */
static bool hwpp_rintersect_is(const int a[4], const int b[4])
{
	int c[4], i;
	for (i = 0; i < 4; i++)
	{
		const int lo = b[i & 1], hi = b[2 + (i & 1)];
		c[i] = a[i] > lo ? a[i] : lo;
		c[i] = c[i] < hi ? c[i] : hi;
	}
	return c[0] == b[0] && c[1] == b[1] && c[2] == b[2] && c[3] == b[3];
}

/* ceil(log2(n)) for n up to 1024: the smallest power of two not below n */
static u32 hwpp_ceil_log2(int n)
{
	u32 k = 0;
	while ((1 << k) < n)
		k++;
	return k;
}

/* A draw on a page inside a target of the same width goes on that
 * target's rows, at the page's position, rather than into a target of
 * its own that the buffer never sees; a depth buffer goes along when it
 * is a page of a target the same way */
static void hwpp_page_owner(gs_renderer_hw* r, bool no_ds)
{
	struct gs_state* const gs  = &r->gs;
	gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	const u32 vm_bytes         = gs->m_mem.lm.m_vm_bytes;
	int* const mr              = (int*)(void*)&gs->m_r;
	const gs_int2 fpgs         = gs_psm[cc->FRAME.PSM].pgs;
	int page_x = 0, page_y = 0, page_in_draw = -1;
	gs_tc_target* owner;
	u32 blocks;
	bool move_depth;

	/* The draw's page, when it stays within one: its index in the draw's
	 * own layout, and where that page starts. A shuffle keeps its
	 * addressing: it is told by it, and fetches by position. */
	if (gs_hw_draw_within_page(r, cc->FRAME.PSM) && !gs_hw_is_possible_channel_shuffle(r))
		page_in_draw = (mr[1] / fpgs.y) * pcsx2_max_i(cc->FRAME.FBW, 1) + mr[0] / fpgs.x;
	owner = gs_tc_page_owner(g_tc, gs_frame_block_for_memory(&cc->FRAME, vm_bytes), cc->FRAME.FBW, cc->FRAME.PSM, &page_x,
		&page_y, page_in_draw);
	if (owner && page_in_draw >= 0)
	{
		page_x -= (mr[0] / fpgs.x) * fpgs.x;
		page_y -= (mr[1] / fpgs.y) * fpgs.y;
	}
	/* on the owner's pages past its width, within its buffer width: it
	 * widens there */
	if (owner && mr[0] >= 0 && mr[1] >= 0 && page_x + mr[2] > owner->m_unscaled_size.x
		&& page_y + mr[3] <= owner->m_unscaled_size.y)
		gs_tc_widen_target(owner, page_x + mr[2]);
	if (owner
		&& (mr[0] < 0 || mr[1] < 0 || page_x + mr[2] > owner->m_unscaled_size.x || page_y + mr[3] > owner->m_unscaled_size.y))
		owner = NULL;
	blocks = owner ? (gs_frame_block_for_memory(&cc->FRAME, vm_bytes) - owner->m_base_block) : 0;
	move_depth = owner && !no_ds;
	if (move_depth
		&& (gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes) < blocks
			|| !gs_tc_has_target_at(g_tc->lists, gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes) - blocks, owner->m_TEX0.TBW)))
		owner = NULL;
	if (owner && (page_x != 0 || page_y != 0 || owner->m_TEX0.TBW != cc->FRAME.FBW))
	{
		int* const ns = (int*)(void*)&gs->m_r_no_scissor;
		int* const sc = (int*)(void*)&gs->m_context->scissor.in;
		float* const mn = (float*)(void*)&gs->m_vt.m_min.p;
		float* const mx = (float*)(void*)&gs->m_vt.m_max.p;
		gs_hw_offset_draw(r, 0, 0, page_x, page_y);
		gs_hw_set_new_frame(r, owner->m_base_block, owner->m_TEX0.TBW, cc->FRAME.PSM);
		if (move_depth)
			gs_hw_set_new_zbuf(r, gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes) - blocks, cc->ZBUF.PSM);
		mr[0] += page_x;
		mr[1] += page_y;
		mr[2] += page_x;
		mr[3] += page_y;
		ns[0] += page_x;
		ns[1] += page_y;
		ns[2] += page_x;
		ns[3] += page_y;
		sc[0] += page_x;
		sc[1] += page_y;
		sc[2] += page_x;
		sc[3] += page_y;
		/* (z and w get 0 added too: a -0 becomes 0) */
		mn[0] += (float)page_x;
		mn[1] += (float)page_y;
		mn[2] += 0.0f;
		mn[3] += 0.0f;
		mx[0] += (float)page_x;
		mx[1] += (float)page_y;
		mx[2] += 0.0f;
		mx[3] += 0.0f;
		r->hw.m_scissor_moved = gs->m_context;
	}
}

/* A split texture shuffle: the draw over the pages it covers, from the
 * start of the shuffle */
static void hwpp_split_texture_shuffle(gs_renderer_hw* r, const gs_psm_attr* tex_psm)
{
	struct gs_state* const gs        = &r->gs;
	gs_hw_state* const h             = &r->hw;
	gs_hw_cached_ctx* const cc       = &h->m_cached_ctx;
	gs_drawing_context* const ctx    = gs->m_context;
	int* const mr                    = (int*)(void*)&gs->m_r;

	/* the draw's rect over the new page range, for the frame's height; the
	 * scissor too (wrong if it is in two parts) */
	gs_hw_split_texture_shuffle_draw_rect(r, mr);
	memcpy(&ctx->scissor.in, mr, 4 * sizeof(int));

	/* FRAME and TEX0 at the start of the shuffle (put back at its end) */
	cc->TEX0.TBP0 = h->m_split_texture_shuffle_start_TBP;
	gs_hw_set_new_frame(r, h->m_split_texture_shuffle_start_FBP << 5, ctx->FRAME.FBW, cc->FRAME.PSM);

	/* TEX0 may be a single width with offsets */
	if (h->m_split_texture_shuffle_pages > 1 && !gs_hw_next_draw_matches_shuffle(r))
	{
		float* const mn_p = (float*)(void*)&gs->m_vt.m_min.p;
		float* const mx_p = (float*)(void*)&gs->m_vt.m_max.p;
		float* const mn_t = (float*)(void*)&gs->m_vt.m_min.t;
		float* const mx_t = (float*)(void*)&gs->m_vt.m_max.t;

		if (ctx->FRAME.FBW != h->m_split_texture_shuffle_fbw && cc->TEX0.TBW == 1)
		{
			const gs_int2 fpgs = gs_psm[cc->FRAME.PSM].pgs;
			const int pages = (int)h->m_split_texture_shuffle_pages + 1;
			const int width = (int)h->m_split_texture_shuffle_fbw;
			const int height = (pages >= width) ? (pages / width) : 1;

			/* the final draw of the shuffle: its rect put right */
			if (ctx->FRAME.FBW == 1 && h->m_split_texture_shuffle_fbw != ctx->FRAME.FBW)
			{
				mr[0] = 0; /* (the X offset kept, for the shuffle) */
				mr[2] = (int)(h->m_split_texture_shuffle_fbw * (u32)fpgs.x);
				mr[1] = 0;
				/* at most 1024 (512) shuffled */
				mr[3] = pcsx2_min_i(1024, (int)(h->m_split_texture_shuffle_pages_high * (u32)fpgs.y));

				/* the scissor and frame with it */
				memcpy(&ctx->scissor.in, mr, 4 * sizeof(int));
				gs_hw_set_new_frame(r, h->m_split_texture_shuffle_start_FBP << 5, h->m_split_texture_shuffle_fbw, cc->FRAME.PSM);
			}

			/* the texture's size, likely 64x64, made the shuffle's */
			cc->TEX0.TW = hwpp_ceil_log2(pcsx2_min_i(1024, width * tex_psm->pgs.x));
			cc->TEX0.TH = hwpp_ceil_log2(pcsx2_min_i(1024, height * tex_psm->pgs.y));
			cc->TEX0.TBW = h->m_split_texture_shuffle_fbw;
		}

		mn_p[0] = (float)mr[0];
		mn_p[1] = (float)mr[1];
		mn_t[0] = (float)mr[0];
		mn_t[1] = (float)mr[1];
		mx_p[0] = (float)mr[2];
		mx_p[1] = (float)mr[3];
		mx_t[0] = (float)mr[2];
		mx_t[1] = (float)mr[3];
	}
}

/* Whether the clear covers all of the target of type at bp, end_bp, if
 * there is one: a partial clear of a larger one cannot drop it, the GPU
 * alone holding the rest (Persona 3's shadows); a width change is a new
 * target */
static bool hwpp_overwrites_whole(const gs_renderer_hw* r, u32 bp, int type, u32 end_bp)
{
	const gs_tc_target* const tgt = gs_tc_get_exact_target(&g_tc->dst[type], bp, r->hw.m_cached_ctx.FRAME.FBW, end_bp);
	return tgt == NULL || hwpp_rintersect_is((const int*)(const void*)&r->gs.m_r, (const int*)(const void*)&tgt->m_valid);
}

/* GSTextureCache::GetTargetSize: the height cache's size for bp */
static void hwpp_target_size(u32 bp, u32 fbw, u32 psm, int min_w, int min_h)
{
	int size[2];
	if (g_tc->host.mem->m_vm_bytes == 2u * VM_SIZE)
		gs_tc_target_size_at(&g_tc->heights, bp, fbw, psm, min_w, min_h, true, size);
	else
		gs_tc_target_size(&g_tc->heights, bp, fbw, psm, min_w, min_h, true, size);
}

bool gs_hw_draw_prepare(gs_renderer_hw* r, gs_hw_draw_start* d)
{
	struct gs_state* const gs                = &r->gs;
	gs_hw_state* const h                     = &r->hw;
	gs_hw_cached_ctx* const cc               = &h->m_cached_ctx;
	const u32 vm_bytes                       = gs->m_mem.lm.m_vm_bytes;
	const gs_psm_attr* const tex_psm      = &gs_psm[cc->TEX0.PSM];
	bool no_rt                               = d->draw_no_rt;
	bool no_ds                               = d->draw_no_ds;
	int is_possible_mem_clear;
	bool not_writing_to_all, preserve_depth, tex_is_rt, preserve_rt_rgb, preserve_rt_alpha, preserve_rt_color, force_preload;
	u32 frame_end_bp;

	/* The context put right for a double half clear, whether or not the
	 * CPU fills it */
	is_possible_mem_clear = gs_hw_constant_direct_write_mem_clear(r);
	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
	{
		if (!gs_hw_detect_striped_double_clear(r, &no_rt, &no_ds))
			if (!gs_hw_detect_double_half_clear(r, &no_rt, &no_ds))
				gs_hw_detect_redundant_buffer_clear(r, &no_rt, &no_ds, d->draw_fm_mask);
	}

	gs->m_process_texture = gs->PRIM->TME && !(gs->PRIM->ABE && gs_alpha_is_black(&gs->m_context->ALPHA) && !cc->TEX0.TCC)
		&& !(no_rt && (!cc->TEST.ATE || cc->TEST.ATST <= ATST_ALWAYS));

	{
		const gs_draw_query q = gs_state_draw_query(gs);
		gs->m_primitive_covers_without_gaps = gs_draw_covers_without_gaps(&q);
	}

	if (gs_hw_write_depth_into_colour_memory(r, no_rt, &no_ds) && no_rt)
		return false;

	not_writing_to_all = gs->m_primitive_covers_without_gaps != GS_GAPS_FULL_COVER || gs_hw_are_any_pixels_discarded(r)
		|| !d->draw_all_depth_tests_pass;
	preserve_depth = not_writing_to_all
		|| (!no_ds && (!d->draw_all_depth_tests_pass || !gs_hw_ctx_depth_write(cc) || cc->TEST.ATE));

	{
		const int* const mr = (const int*)(const void*)&gs->m_r;
		frame_end_bp = gs_psm_end_block_unwrapped_for_memory(gs_frame_block_for_memory(&cc->FRAME, vm_bytes), cc->FRAME.FBW,
			cc->FRAME.PSM, mr[2], mr[3], vm_bytes);
	}

	/* (a first pass, that may be dropped further on) */
	tex_is_rt = gs->m_process_texture && cc->TEX0.TBP0 >= gs_frame_block_for_memory(&cc->FRAME, vm_bytes)
		&& cc->TEX0.TBP0 < frame_end_bp;
	preserve_rt_rgb = !no_rt && (!gs_hw_is_discarding_dst_rgb(r) || not_writing_to_all || tex_is_rt);
	preserve_rt_alpha = !no_rt
		&& (!gs_hw_is_discarding_dst_alpha(r) || not_writing_to_all || (tex_is_rt && gs_psm[cc->TEX0.PSM].trbpp != 24));
	preserve_rt_color = preserve_rt_rgb || preserve_rt_alpha;

	/* The CPU's palette draws. A draw that renders a palette keeps what it
	 * does not cover: the palette is read back from the target it lands
	 * in. */
	force_preload = GSConfig.PreloadFrameWithGSData;
	{
		gs_clut* const clut = GS_STATE_CLUT(gs);
		const int result = (GSConfig.UserHacks_CPUCLUTRender == 2) ? gs_hw_possible_clut_draw_aggressive(r)
			: gs_hw_possible_clut_draw(r);
		if (clut->write.dirty & 2)
			clut->write.dirty = 1;
		if (result == GS_HW_CLUT_DRAW_CPU && GSConfig.UserHacks_CPUCLUTRender > 0)
		{
			if (h->SwPrimRender(r, true, true))
				return false;
		}
		else if (result != GS_HW_CLUT_DRAW_NONE)
		{
			/* what is there is needed: preloaded (NFSMW writes only alpha,
			 * and needs the RGB) */
			force_preload |= preserve_rt_color;
		}
	}

	/* A channel shuffle is drawn as a copy of the channel a sprite reads,
	 * so only a draw whose sprites read the texels under them (or a page
	 * copy's) is one; any other read of the target's bytes is drawn as the
	 * GS does */
	if (!gs->m_channel_shuffle && gs_frame_block_for_memory(&cc->FRAME, vm_bytes) == cc->TEX0.TBP0
		&& gs_hw_is_possible_channel_shuffle(r) && gs_hw_is_channel_shuffle_identity(r, !gs_hw_is_page_copy(r)))
	{
		/* the post-processing effect */
		gs->m_channel_shuffle = true;
		h->m_channel_shuffle_partial = false;
		h->m_channel_shuffle_page_copy = false;
		h->m_last_channel_shuffle_fbmsk = gs->m_context->FRAME.FBMSK;
	}
	else if (gs_hw_is_split_clear_active(r))
	{
		if (gs_hw_continue_split_clear(r))
			return false;
		gs_hw_finish_split_clear(r);
	}

	if (!no_rt)
		hwpp_page_owner(r, no_ds);

	h->m_texture_shuffle_info.type = GS_HW_TS_NONE;

	if (h->m_split_texture_shuffle_pages > 0)
		hwpp_split_texture_shuffle(r, tex_psm);

	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
	{
		const int* const mr = (const int*)(const void*)&gs->m_r;
		bool height_invalid, is_zero_color_clear, is_zero_depth_clear;

		/* (finished later) */
		if (gs_hw_is_starting_split_clear(r))
		{
			gs_hw_cleanup_draw(r, false);
			return false;
		}

		/* large draws one page wide, put right */
		height_invalid = mr[3] >= 1024;
		if (height_invalid && cc->FRAME.FBW <= 1 && gs_hw_try_to_resolve_single_page_framebuffer(r, &cc->FRAME, true))
		{
			const gs_int2 pgs = gs_psm[cc->FRAME.PSM].pgs;
			static const gs_point one = {1, 1};
			gs_recti rect;
			gs_hw_draw_rect_for_pages(cc->FRAME.FBW, cc->FRAME.PSM, (u32)((mr[3] + (pgs.y - 1)) / pgs.y), (int*)(void*)&rect);
			gs_hw_replace_vertices_with_sprite(r, &rect, &one);
			height_invalid = false;
		}

		is_zero_color_clear = gs_hw_constant_clear_color(r) == 0 && !preserve_rt_color;
		is_zero_depth_clear = gs_hw_constant_clear_depth(r) == 0 && !preserve_depth;

		/* An invalid size is cleared on the CPU: no huge targets. A clear
		 * to zero makes no target either: games clear more than they use,
		 * which costs VRAM and bandwidth. */
		if (is_zero_color_clear || is_zero_depth_clear || height_invalid)
		{
			const u32 fb = gs_frame_block_for_memory(&cc->FRAME, vm_bytes);
			const u32 zb = gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes);
			const u32 rt_end_bp = gs_psm_end_block_unwrapped_for_memory(fb, cc->FRAME.FBW, cc->FRAME.PSM, mr[2], mr[3], vm_bytes);
			const u32 ds_end_bp = gs_psm_end_block_unwrapped_for_memory(zb, cc->FRAME.FBW, cc->ZBUF.PSM, mr[2], mr[3], vm_bytes);
			const bool overwriting_whole_rt = no_rt || height_invalid
				|| hwpp_overwrites_whole(r, gs_frame_block_for_memory(&cc->FRAME, vm_bytes), GS_TC_RENDER_TARGET, rt_end_bp);
			const bool overwriting_whole_ds = no_ds || height_invalid
				|| hwpp_overwrites_whole(r, gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes), GS_TC_DEPTH_STENCIL, ds_end_bp);

			if (overwriting_whole_rt && overwriting_whole_ds
				&& gs_hw_try_gs_mem_clear(r, no_rt, preserve_rt_color, is_zero_color_clear, rt_end_bp, no_ds, preserve_depth,
					is_zero_depth_clear, ds_end_bp))
			{
				/* No target made: a first draw to one is not in the height
				 * cache, and a smaller target could be made after. Kept for
				 * moves too (Devil May Cry's subtitles). */
				if (!height_invalid)
				{
					int target_size[2];
					gs_hw_get_valid_size(r, NULL, target_size);
					if (!no_rt && is_zero_color_clear)
						hwpp_target_size(gs_frame_block_for_memory(&cc->FRAME, vm_bytes), cc->FRAME.FBW, cc->FRAME.PSM,
							target_size[0], target_size[1]);
					if (!no_ds && is_zero_depth_clear)
						hwpp_target_size(gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes), cc->FRAME.FBW, cc->ZBUF.PSM,
							target_size[0], target_size[1]);
				}

				gs_hw_cleanup_draw(r, false);
				return false;
			}
		}
	}

	d->draw_no_rt              = no_rt;
	d->draw_no_ds              = no_ds;
	d->draw_mem_clear          = is_possible_mem_clear;
	d->draw_not_writing_to_all = not_writing_to_all;
	d->draw_preserve_depth     = preserve_depth;
	d->draw_frame_end_bp       = frame_end_bp;
	d->draw_tex_is_rt          = tex_is_rt;
	d->draw_preserve_rt_rgb    = preserve_rt_rgb;
	d->draw_preserve_rt_alpha  = preserve_rt_alpha;
	d->draw_preserve_rt_color  = preserve_rt_color;
	d->draw_force_preload      = force_preload;
	return true;
}
