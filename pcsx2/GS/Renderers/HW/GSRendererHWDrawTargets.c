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

/* A draw's targets (the fourth part of GSRendererHW::Draw, as it was in
 * C++): a scaled sprite's edges snapped to the native pixels, the size of
 * the targets estimated, the scale drawn at (down, up, kept, native for a
 * palette drawn), and the colour and depth targets looked up or made, a
 * clear with no target done in local memory. tests/gshwdrawtargets
 * holds this to that C++. */

#include "common/Pcsx2Defs.h"
#include <stdlib.h>
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCCreate.h"
#include "GSTCDisplay.h"
#include "GSTCLookup.h"
#include "GSTCSurface.h"
#include "../../GSDepthAddress.h"
#include "../../GSDrawQuery.h"
#include "../../GSPCRTC.h"
#include "../../GSPsm.h"
#include "../../gs_cvt.h"
#include "../../../../patch_manager/patch_manager.h"

/* GSVector4i::rintersect: each edge moved inside r */
static void hwtg_rintersect(int v[4], const int r[4])
{
	int i;
	for (i = 0; i < 4; i++)
	{
		const int lo = r[i & 1], hi = r[2 + (i & 1)];
		v[i] = v[i] > lo ? v[i] : lo;
		v[i] = v[i] < hi ? v[i] : hi;
	}
}

/* GSTextureCache::UpdateTargetCtx: a sub-target brought up to date */
static void hwtg_update_target(void* ctx, gs_tc_target* t)
{
	(void)ctx;
	gs_tc_target_update(t, false);
}

/* GSTextureCache::LookupTarget and CreateTarget, every argument given */
static gs_tc_target* hwtg_lookup(GIFRegTEX0 TEX0, gs_point size, float scale, int type, bool used, u32 fbmask, bool preload,
	bool preserve_rgb, bool preserve_alpha, const int draw_rect[4], bool is_shuffle, bool possible_clear, bool preserve_scale,
	const gs_tc_target* keep, const gs_tc_target* in_use, u32 physical_bp)
{
	gs_tc_lookup_args a;
	a.TEX0 = TEX0;
	a.base_block = physical_bp;
	a.vm_bytes = g_tc->host.mem->m_vm_bytes;
	a.size[0] = size.x;
	a.size[1] = size.y;
	a.scale = scale;
	a.type = type;
	a.used = used;
	a.fbmask = fbmask;
	a.is_frame = false;
	a.preload = preload;
	a.preserve_rgb = preserve_rgb;
	a.preserve_alpha = preserve_alpha;
	memcpy(a.draw_rect, draw_rect, sizeof(a.draw_rect));
	a.is_shuffle = is_shuffle;
	a.possible_clear = possible_clear;
	a.preserve_scale = preserve_scale;
	a.keep = keep;
	a.in_use = in_use;
	return gs_tc_find_target(gs_tc_lookup_env_of(g_tc), &a);
}
static gs_tc_target* hwtg_create(GIFRegTEX0 TEX0, gs_point size, const int valid_size[2], float scale, int type, u32 fbmask,
	bool preload, bool preserve_target, const int draw_rect[4], gs_tc_source* src, u32 physical_bp)
{
	int s[2];
	s[0] = size.x;
	s[1] = size.y;
	if (g_tc->host.mem->m_vm_bytes == 2u * VM_SIZE)
		return gs_tc_new_target_at(gs_tc_create_env_of(g_tc), TEX0, s, valid_size, scale, type, true, fbmask, false, preload,
			preserve_target, draw_rect, src, physical_bp, g_tc->host.mem->m_vm_bytes);
	return gs_tc_new_target(gs_tc_create_env_of(g_tc), TEX0, s, valid_size, scale, type, true, fbmask, false, preload,
		preserve_target, draw_rect, src);
}

/* A scaled sprite covers the native pixels the GS covers: snapped, but
 * for a shuffle, a target read under the Normal or Special half-pixel
 * offsets, and 16-bit on 16-bit */
static void hwtg_snap_sprite(gs_renderer_hw* r, const gs_tc_source* src)
{
	struct gs_state* const gs        = &r->gs;
	gs_hw_state* const h             = &r->hw;
	const gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	const int hpo                    = GSConfig.UserHacks_HalfPixelOffset;

	/* A sprite covers the native pixels the GS covers (see
	 * SnapSpriteEdges): a fraction of a native pixel at its edges is a
	 * seam between passes over the screen, and on the game's own art it
	 * shows texels the GS steps over (a sprite minified from its texture,
	 * its edge at a field's half line). The shuffles are told apart by
	 * their sprites' exact shape and keep it; a shuffle reads a target or
	 * the frame itself, so an 8-bit sprite reading the game's own art from
	 * memory is not one, whatever its shape. A read of a target keeps what
	 * the Normal half-pixel offset (moving the draw) and the Special ones
	 * (realigning its coordinates) do for it. A snapped sprite is drawn
	 * without the offsets that move a draw (see SetupIA). */
	if (gs->m_vt.m_primclass == GS_SPRITE_CLASS && GSConfig.UpscaleMultiplier > 1.0f && !GSConfig.UserHacks_MergePPSprite
		&& !((hpo == GS_HPO_NORMAL || hpo == GS_HPO_SPECIAL || hpo == GS_HPO_SPECIAL_AGGRESSIVE) && src && src->m_target)
		&& !(gs_hw_is_possible_channel_shuffle(r)
			&& (!src || src->m_target || gs_frame_block_for_memory(&cc->FRAME, gs->m_mem.lm.m_vm_bytes) == cc->TEX0.TBP0))
		&& !(src && gs_psm[cc->FRAME.PSM].bpp == 16 && gs_psm[cc->TEX0.PSM].bpp == 16))
	{
		const float* const tmin = (const float*)(const void*)&gs->m_vt.m_min.t;
		const float* const tmax = (const float*)(const void*)&gs->m_vt.m_max.t;
		const float* const pmin = (const float*)(const void*)&gs->m_vt.m_min.p;
		const float* const pmax = (const float*)(const void*)&gs->m_vt.m_max.p;
		const bool linear = (gs->m_vt.m_filter.value & (1u << 3)) != 0;
		bool centre_linear, target_copy;

		/* A field shown whole: a sprite taking more texel rows than it has
		 * lines gives the rows between to the lines drawn between the
		 * field's. Its edges sit on half lines, and the sample map takes
		 * native pixels half a line tall, the second row reading what the
		 * field half a line down would. */
		h->m_field_rows = lrps2_patch_fields_shown_whole && gs->PRIM->TME && gs_hw_is_sample_map_draw(r, src)
			&& (tmax[1] - tmin[1]) > 1.5f * (pmax[1] - pmin[1]);
		/* magnifying through the filter, where the shader takes no native
		 * taps (an indexed read takes them magnified too) */
		centre_linear = gs->PRIM->TME && linear && gs_hw_magnifies_texture(r) && !(src && src->m_palette);
		target_copy = src && src->m_target && gs_psm[src->m_TEX0.PSM].fmt < 2;
		gs_hw_snap_sprite_edges(r, centre_linear, target_copy);
		memcpy(&gs->m_r_no_scissor, &gs->m_r, sizeof(gs->m_r));
		hwtg_rintersect((int*)(void*)&gs->m_r, (const int*)(const void*)&gs->m_context->scissor.in);
	}
}

/* The colour target: looked up, or made; a clear with none done in local
 * memory. false: the draw is done. */
static bool hwtg_colour_target(gs_renderer_hw* r, gs_hw_draw_start* d, gs_tc_source* src, float* target_scale,
	int scale_draw, const int unclamped_draw_rect[4], gs_tc_target** out_rt)
{
	struct gs_state* const gs        = &r->gs;
	gs_hw_state* const h             = &r->hw;
	const gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	const u32 vm_bytes               = gs->m_mem.lm.m_vm_bytes;
	const int* const mr              = (const int*)(const void*)&gs->m_r;
	const u32 fb                     = gs_frame_block_for_memory(&cc->FRAME, vm_bytes);
	const int mem_clear              = d->draw_mem_clear;
	GIFRegTEX0 FRAME_TEX0;
	bool is_large_rect, is_clear, possible_shuffle, preserve_downscale_draw;
	gs_tc_target* rt;

	/* FBW is wrong for a channel shuffle into a new target: the source's */
	FRAME_TEX0.U64 = 0;
	FRAME_TEX0.TBP0 = fb;
	FRAME_TEX0.TBW = (gs->m_channel_shuffle && !gs_hw_shuffle_keeps_layout(r)) ? src->m_from_target_TEX0.TBW : cc->FRAME.FBW;
	FRAME_TEX0.PSM = cc->FRAME.PSM;

	/* 1024 would match the clear above, but The Godfather draws 1023x1023
	 * (the GS rounding down, it seems): no target for that; a clear not to
	 * black, it would stay and never be invalidated */
	is_large_rect = d->draw_t_size.y >= d->draw_t_size.x && mr[3] >= 1023 && gs->m_primitive_covers_without_gaps == GS_GAPS_FULL_COVER;
	is_clear = mem_clear && is_large_rect;
	possible_shuffle = d->draw_sprite_tex
		&& ((src && src->m_target && src->m_from_target && src->m_from_target->m_32_bits_fmt && gs_psm[cc->TEX0.PSM].bpp == 16
				&& gs_psm[cc->FRAME.PSM].bpp == 16)
			|| gs_hw_is_possible_channel_shuffle(r));

	/* The size of a downscaled target kept: a copy from one, a draw using
	 * one, or a clear drawing to it. A width change or a shuffle passes
	 * it by. */
	preserve_downscale_draw = abs(scale_draw) == 1
		|| (scale_draw == 0 && ((src && src->m_from_target && src->m_from_target->m_downscaled) || mem_clear == GS_HW_CLEAR_WITH_DRAW));

	rt = hwtg_lookup(FRAME_TEX0, d->draw_t_size,
		((src && src->m_scale != 1) && GSConfig.UserHacks_NativeScaling == GS_NATIVE_SCALING_NORMAL && !possible_shuffle)
			? gs_renderer_hw_texture_scale_factor(r) : *target_scale,
		GS_TC_RENDER_TARGET, true, d->draw_fm, d->draw_force_preload, d->draw_preserve_rt_rgb, d->draw_preserve_rt_alpha,
		unclamped_draw_rect, possible_shuffle, mem_clear && FRAME_TEX0.TBP0 != gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes),
		GSConfig.UserHacks_NativeScaling != GS_NATIVE_SCALING_OFF && preserve_downscale_draw && mem_clear != GS_HW_NORMAL_CLEAR,
		NULL, src ? src->m_from_target : NULL, fb);
	if (rt)
		gs_tc_seed_sub_target(&g_tc->dst[GS_TC_RENDER_TARGET], rt, hwtg_update_target, g_tc);

	if (!rt)
	{
		int valid[2];

		/* a clear with no target: done in memory, no draw */
		if (is_clear)
		{
			const bool is_zero_color_clear = gs_hw_constant_clear_color(r) == 0 && !d->draw_preserve_rt_color;
			const bool is_zero_depth_clear = gs_hw_constant_clear_depth(r) == 0 && !d->draw_preserve_depth;
			const u32 rt_end_bp = gs_psm_end_block_unwrapped_for_memory(fb, cc->FRAME.FBW, cc->FRAME.PSM, mr[2], mr[3], vm_bytes);
			const u32 ds_end_bp = gs_psm_end_block_unwrapped_for_memory(gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes),
				cc->FRAME.FBW, cc->ZBUF.PSM, mr[2], mr[3], vm_bytes);
			gs_hw_try_gs_mem_clear(r, d->draw_no_rt, d->draw_preserve_rt_color, is_zero_color_clear, rt_end_bp, d->draw_no_ds,
				d->draw_preserve_depth, is_zero_depth_clear, ds_end_bp);

			gs_hw_cleanup_draw(r, true);
			return false;
		}

		gs_hw_get_valid_size(r, src, valid);
		rt = hwtg_create(FRAME_TEX0, d->draw_t_size, valid,
			(scale_draw < 0 && mem_clear != GS_HW_NORMAL_CLEAR) ? src->m_from_target->m_scale : *target_scale,
			GS_TC_RENDER_TARGET, d->draw_fm, d->draw_force_preload, d->draw_preserve_rt_color || possible_shuffle, mr, src, fb);
		if (!rt)
		{
			gs_hw_cleanup_draw(r, true);
			return false;
		}
	}

	if (src && src->m_from_target && src->m_target_direct && src->m_from_target == rt)
	{
		src->m_texture = rt->m_texture;
		src->m_scale = rt->m_scale;
		src->m_unscaled_size = rt->m_unscaled_size;
	}

	*target_scale = rt->m_scale;

	/* a C32 target with valid alpha drawn as C24: its alpha kept */
	d->draw_preserve_rt_alpha = d->draw_preserve_rt_alpha
		|| (gs_psm[cc->FRAME.PSM].trbpp == 24 && (rt->m_valid_alpha_low | rt->m_valid_alpha_high));
	d->draw_preserve_rt_color = d->draw_preserve_rt_rgb || d->draw_preserve_rt_alpha;

	if (gs->m_channel_shuffle)
	{
		const gs_int2 pgs = gs_psm[rt->m_TEX0.PSM].pgs;
		h->m_last_channel_shuffle_fbp = rt->m_base_block;
		h->m_last_channel_shuffle_tbw = rt->m_TEX0.TBW;
		h->m_last_channel_shuffle_pgs.x = pgs.x;
		h->m_last_channel_shuffle_pgs.y = pgs.y;

		/* A new target, starting on a shuffle: where it ends is unknown, so
		 * every shuffle that follows */
		h->m_last_channel_shuffle_end_block = (rt->m_last_draw >= gs_state_n) ? gs_depth_block_mask(vm_bytes)
			: gs_tc_surface_unwrapped_end((const gs_tc_surface*)(const void*)rt);
	}

	d->draw_FRAME_TEX0 = FRAME_TEX0;
	*out_rt = rt;
	return true;
}

bool gs_hw_draw_targets(gs_renderer_hw* r, gs_hw_draw_start* d)
{
	struct gs_state* const gs        = &r->gs;
	gs_hw_state* const h             = &r->hw;
	const gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	const gs_drawing_context* ctx    = gs->m_context;
	const u32 vm_bytes               = gs->m_mem.lm.m_vm_bytes;
	gs_tc_source* const src          = d->draw_src;
	int* const mr                    = (int*)(void*)&gs->m_r;
	gs_tc_target* rt                 = NULL;
	gs_tc_target* ds                 = NULL;
	bool output_black, can_expand;
	int unclamped_draw_rect[4], scale_draw;
	float target_scale;
	u32 physical_zbuf_bp;

	hwtg_snap_sprite(r, src);

	/* Urban Reign scissors a draw to a target at 0x0-0x117F to 378x449,
	 * rounded up to 640x480: the buffer grows to about 0x1400 and a later
	 * frame buffer at 0x1180 cannot be made. Not grown for a draw with Z
	 * masked that comes out black anyway. */
	output_black = gs->PRIM->ABE
		&& ((ctx->ALPHA.A == 1 && ctx->ALPHA.B == 0 && gs_hw_alpha_min_max(r)->min >= 128) || gs_alpha_is_black(&ctx->ALPHA))
		&& gs->m_draw_env->COLCLAMP.CLAMP == 1;
	can_expand = !(cc->ZBUF.ZMSK && output_black);

	/* the size, from the scissor and the height cache */
	{
		int sz[2];
		gs_hw_get_target_size(r, src, can_expand, sz);
		d->draw_t_size.x = sz[0];
		d->draw_t_size.y = sz[1];
	}

	/* The draw's rect inside the frame buffer, for the valid area. Not on
	 * a shuffle: the height cache may have the real height. */
	memcpy(unclamped_draw_rect, mr, sizeof(unclamped_draw_rect));
	if (h->m_texture_shuffle_info.type == GS_HW_TS_NONE && h->m_split_texture_shuffle_pages == 0)
	{
		int t_rect[4];
		t_rect[0] = 0;
		t_rect[1] = 0;
		t_rect[2] = d->draw_t_size.x;
		t_rect[3] = d->draw_t_size.y;
		hwtg_rintersect(mr, t_rect);
	}

	target_scale = gs_renderer_hw_texture_scale_factor(r);
	scale_draw = gs_hw_is_scaling_draw(r, src, gs->m_primitive_covers_without_gaps != GS_GAPS_FOUND);
	if (target_scale > 1.0f && scale_draw > 0)
	{
		/* 1: a downscale, the target too; 2: an upscale, likely over the
		 * render target */
		if (scale_draw == 1)
		{
			target_scale = 1.0f;
			gs->m_downscale_source = src->m_from_target->m_scale > 1.0f;
		}
		else
			/* (bad for GTA and Full Spectrum Warrior, good for Sacred Blaze
			 * and Parappa) */
			gs->m_downscale_source = GSConfig.UserHacks_NativeScaling != GS_NATIVE_SCALING_AGGRESSIVE ? false
				: src->m_from_target->m_scale > 1.0f;
	}
	else
	{
		/* A direct copy keeps the scale (Ratchet and Clank: no garbage at
		 * the edges), of small targets, 256 or less */
		if (scale_draw == -1 && src && src->m_from_target && src->m_from_target->m_downscaled
			&& (int)(cc->FRAME.FBW * 64) <= (gs_pcrtc_resolution(&gs->PCRTCDisplays).x >> 1))
		{
			const float* const pmin = (const float*)(const void*)&gs->m_vt.m_min.p;
			const float* const pmax = (const float*)(const void*)&gs->m_vt.m_max.p;
			const float* const tmin = (const float*)(const void*)&gs->m_vt.m_min.t;
			const float* const tmax = (const float*)(const void*)&gs->m_vt.m_max.t;
			if (gs_f2i(pmin[0]) == gs_f2i(tmin[0]) && gs_f2i(pmin[1]) == gs_f2i(tmin[1]) && gs_f2i(pmax[0]) == gs_f2i(tmax[0])
				&& gs_f2i(pmax[1]) == gs_f2i(tmax[1]))
			{
				target_scale = src->m_from_target->m_scale;
				scale_draw = 1;
			}
		}

		gs->m_downscale_source = false;
	}

	if (gs_hw_is_possible_channel_shuffle(r) && src && src->m_from_target && src->m_from_target->m_scale != target_scale)
		target_scale = src->m_from_target->m_scale;

	/* Games that build P8 textures from small C32 sprites and read them as
	 * P8 keep the off-screen textures native, not the render targets
	 * (Crash: Wrath of Cortex) */
	if (d->draw_no_ds && src && !gs->m_channel_shuffle && src->m_from_target
		&& (GSConfig.UserHacks_NativePaletteDraw || (src->m_from_target->m_downscaled && scale_draw <= 1)) && src->m_scale == 1.0f
		&& (src->m_TEX0.PSM == PSMT8 || src->m_base_block == gs_frame_block_for_memory(&cc->FRAME, vm_bytes)))
		target_scale = 1.0f;

	/* No texture after all: the texture is not the target, and what of
	 * the target is kept follows (the C++ worked tex_is_rt out again from
	 * m_process_texture, false here) */
	if (!gs->m_process_texture && d->draw_tex_is_rt)
	{
		d->draw_tex_is_rt = false;
		d->draw_preserve_rt_rgb = !d->draw_no_rt && (!gs_hw_is_discarding_dst_rgb(r) || d->draw_not_writing_to_all);
		d->draw_preserve_rt_alpha = !d->draw_no_rt && (!gs_hw_is_discarding_dst_alpha(r) || d->draw_not_writing_to_all);
		d->draw_preserve_rt_color = d->draw_preserve_rt_rgb || d->draw_preserve_rt_alpha;
	}

	d->draw_FRAME_TEX0.U64 = 0;
	if (!d->draw_no_rt && !hwtg_colour_target(r, d, src, &target_scale, scale_draw, unclamped_draw_rect, &rt))
		return false;

	physical_zbuf_bp = gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes);
	d->draw_ZBUF_TEX0.U64 = 0;
	if (!d->draw_no_ds)
	{
		GIFRegTEX0 ZBUF_TEX0;
		ZBUF_TEX0.U64 = 0;
		ZBUF_TEX0.TBP0 = physical_zbuf_bp;
		ZBUF_TEX0.TBW = (gs->m_channel_shuffle && !gs_hw_shuffle_keeps_layout(r)) ? src->m_from_target_TEX0.TBW : cc->FRAME.FBW;
		ZBUF_TEX0.PSM = cc->ZBUF.PSM;

		ds = hwtg_lookup(ZBUF_TEX0, d->draw_t_size, target_scale, GS_TC_DEPTH_STENCIL, gs_hw_ctx_depth_write(cc), 0,
			d->draw_force_preload, d->draw_preserve_depth, d->draw_preserve_depth, unclamped_draw_rect,
			gs_hw_is_possible_channel_shuffle(r),
			d->draw_mem_clear && physical_zbuf_bp != gs_frame_block_for_memory(&cc->FRAME, vm_bytes), false, rt,
			src ? src->m_from_target : NULL, physical_zbuf_bp);
		if (!ds)
		{
			int valid[2];
			gs_hw_get_valid_size(r, src, valid);
			ds = hwtg_create(ZBUF_TEX0, d->draw_t_size, valid, target_scale, GS_TC_DEPTH_STENCIL, 0, d->draw_force_preload,
				d->draw_preserve_depth, mr, src, physical_zbuf_bp);
			if (!ds)
			{
				gs_hw_cleanup_draw(r, true);
				return false;
			}
		}
		d->draw_ZBUF_TEX0 = ZBUF_TEX0;
	}

	d->draw_rt = rt;
	d->draw_ds = ds;
	d->draw_physical_zbuf_bp = physical_zbuf_bp;
	return true;
}
