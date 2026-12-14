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

/* How the draw reads its texture (GSRendererHW::EmulateTextureSampler and
 * HandleTextureHazards, as they were in C++): the texture the target
 * itself read in place or through a copy of just what is read, and the
 * sampler, the shader's texture options and its constants: clamping and
 * regions, palettes and depth, bilinear and the native taps, mipmaps,
 * the sample map and the TC offset hack. tests/gshwsampler holds these to
 * that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSSampleMap.h"
#include "GSTCSurface.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"

/* the vertex trace's bits, as the C++ unions name them */
#define HWS_EQ_RGBA           0xFFFFu
#define HWS_EQ_Q              (1u << 22)
#define HWS_FILTER_OPT_LINEAR (1u << 3)

/* GSVector4i::rintersect: each edge moved inside r */
static int hws_clamp(int v, int lo, int hi)
{
	v = v > lo ? v : lo;
	return v < hi ? v : hi;
}
static void hws_rintersect(int v[4], const int r[4])
{
	v[0] = hws_clamp(v[0], r[0], r[2]);
	v[1] = hws_clamp(v[1], r[1], r[3]);
	v[2] = hws_clamp(v[2], r[0], r[2]);
	v[3] = hws_clamp(v[3], r[1], r[3]);
}

static bool hws_linear(const gs_renderer_hw* r)
{
	return (r->gs.m_vt.m_filter.value & HWS_FILTER_OPT_LINEAR) != 0;
}

/* GSTexture::GenerateMipmapsIfNeeded */
static void hws_generate_mipmaps_if_needed(gs_texture* t)
{
	if (!t->m_needs_mipmaps_generated || t->m_mipmap_levels <= 1 || gs_texture_is_compressed(t->m_format))
		return;
	t->m_needs_mipmaps_generated = 0;
	if (t->m_ops->generate_mipmap)
		t->m_ops->generate_mipmap(t);
}

/* The texture the RT or DS being drawn: read in place, or a copy of what
 * is read made in *src_copy; the region, its use, the size and scale the
 * read then has */
static void hws_handle_texture_hazards(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_target* ds, const gs_tc_source* tex,
	const gs_tex_minmax* tmm, gs_tc_region* source_region, bool* target_region, gs_point* unscaled_size, float* scale,
	GS_TC_TEX** src_copy)
{
	struct gs_state* const gs        = &r->gs;
	gs_hw_state* const h             = &r->hw;
	gs_hw_draw_config* const conf    = &h->m_conf;
	const gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	gs_device* const dev             = g_gs_device_c;
	const gs_tc_target* src_target   = NULL;
	gs_point src_unscaled_size, copy_size, copy_dst_offset, scaled_copy_size;
	int src_bounds[4], copy_range[4];
	gs_texture* src_tex;

	/* a read of the framebuffer, which takes handling of its own */
	h->m_runs_copy.dst = NULL;
	h->m_runs_direct   = false;
	if (rt && (void*)conf->tex == (void*)conf->rt)
	{
		/* Read in place where the samples line up. A batch auto flush let
		 * overlaps through for is one whose primitives each read only
		 * their own pixels: it has to be. */
		if ((gs->m_af_skipped && gs->m_pixel_feedback_ok) || gs_hw_can_use_tex_is_fb(r, rt, tex, tmm))
		{
			conf->tex          = NULL;
			conf->ps.tex_is_fb = 1;
			if (gs->m_prim_overlap == GS_OVERLAP_NO || !dev->m_features.texture_barrier)
				conf->require_one_barrier = true;
			else
				conf->require_full_barrier = true;

			*unscaled_size = rt->m_unscaled_size;
			*scale         = rt->m_scale;
			return;
		}

		/* A batch drawn as runs, on a device that samples its target
		 * anywhere behind a texture barrier: read in place, so nothing is
		 * copied. Every texel read, a texel out for filtering, has to be
		 * inside the texture and the target both, where a sampler bound to
		 * the target reads what one bound to a copy of the texture's size
		 * would. RenderRunsInPlace groups the runs. */
		if (gs->m_af_seg_count && dev->m_features.texture_feedback && !*target_region
			&& h->m_texture_shuffle_info.type == GS_HW_TS_NONE && !gs->m_channel_shuffle && !gs->m_downscale_source)
		{
			const gs_point rt_size = rt->m_unscaled_size;
			const int lim_x        = pcsx2_min_i(1 << cc->TEX0.TW, rt_size.x);
			const int lim_y        = pcsx2_min_i(1 << cc->TEX0.TH, rt_size.y);
			const gs_recti* const c = &tmm->coverage;
			const int m            = hws_linear(r) ? 1 : 0;
			if (c->x >= m && c->y >= m && c->z + m <= lim_x && c->w + m <= lim_y)
			{
				h->m_runs_direct   = true;
				h->m_runs_rt_size  = rt_size;
				h->m_runs_rt_scale = rt->m_scale;
				*unscaled_size     = rt_size;
				*scale             = h->m_runs_rt_scale;
				return;
			}
		}

		src_target = rt;
	}
	/* (a single page channel shuffle from depth that lands elsewhere
	 * cannot read it in place) */
	else if (ds && (void*)conf->tex == (void*)conf->ds
		&& (!gs->m_channel_shuffle || !rt
			|| (int)(gs_frame_block_for_memory(&cc->FRAME, gs->m_mem.lm.m_vm_bytes) - rt->m_base_block)
				== (int)(gs_zbuf_block_for_memory(&cc->ZBUF, gs->m_mem.lm.m_vm_bytes) - ds->m_base_block)))
	{
		/* The current Z buffer: read in place where the device can and it
		 * is not being written (GL, Vulkan in the General layout, not
		 * D3D), else copied. */
		if (dev->m_features.test_and_sample_depth && (cc->ZBUF.ZMSK || cc->TEST.ZTST == ZTST_NEVER))
		{
			*unscaled_size = ds->m_unscaled_size;
			*scale         = ds->m_scale;
			return;
		}
		src_target = ds;
	}
	else if (!gs->m_downscale_source)
		return; /* no hazard */
	else
		src_target = tex->m_from_target;

	/* A copy: of as little of the source as is read. */
	src_unscaled_size = src_target->m_unscaled_size;
	src_bounds[0]     = 0;
	src_bounds[1]     = 0;
	src_bounds[2]     = src_unscaled_size.x;
	src_bounds[3]     = src_unscaled_size.y;

	/* Shuffles take the whole target, already halved; a depth target is
	 * copied whole too (D3D cannot copy part of one; GL and Vulkan read in
	 * place above; Tom and Jerry breaks otherwise). */
	if (gs->m_downscale_source || gs->m_channel_shuffle
		|| ((const gs_texture*)tex->m_texture)->m_type == GS_TEXTYPE_DEPTH_STENCIL)
	{
		memcpy(copy_range, src_bounds, sizeof(copy_range));
		copy_size         = src_unscaled_size;
		copy_dst_offset.x = copy_range[0];
		copy_dst_offset.y = copy_range[1];
	}
	else
	{
		/* sized by TW/TH where they are smaller than the target */
		copy_size.x = pcsx2_min_i(1 << cc->TEX0.TW, src_unscaled_size.x);
		copy_size.y = pcsx2_min_i(1 << cc->TEX0.TH, src_unscaled_size.y);

		/* what is read, unless reinterpreted */
		if (h->m_texture_shuffle_info.type != GS_HW_TS_NONE)
		{
			copy_range[0] = 0;
			copy_range[1] = 0;
			copy_range[2] = copy_size.x;
			copy_range[3] = copy_size.y;
		}
		else
			memcpy(copy_range, &tmm->coverage, sizeof(copy_range));

		/* TW/TH may be too small (Timesplitters 2): extended */
		if (cc->CLAMP.WMS >= CLAMP_REGION_CLAMP && copy_range[2] > copy_size.x)
			copy_size.x = src_unscaled_size.x;
		if (cc->CLAMP.WMT >= CLAMP_REGION_CLAMP && copy_range[3] > copy_size.y)
			copy_size.y = src_unscaled_size.y;

		if (*target_region)
		{
			/* Only the carved out region, which needs no offsetting after.
			 * (The output could shrink to the copy's size, once point
			 * sampling goes by texelFetch.) */
			const int ox = gs_tc_region_min_x(*source_region);
			const int oy = gs_tc_region_min_y(*source_region);
			int region_rect[4], dst_range[4];
			copy_range[0] += ox;
			copy_range[1] += oy;
			copy_range[2] += ox;
			copy_range[3] += oy;
			gs_tc_region_rect(*source_region, src_unscaled_size.x, src_unscaled_size.y, region_rect);
			hws_rintersect(copy_range, region_rect);

			source_region->bits = 0;
			*target_region      = false;

			/* inside the source */
			hws_rintersect(copy_range, src_bounds);

			/* the destination without the region's offset */
			dst_range[0]      = copy_range[0] - ox;
			dst_range[1]      = copy_range[1] - oy;
			dst_range[2]      = copy_range[2] - ox;
			dst_range[3]      = copy_range[3] - oy;
			copy_dst_offset.x = dst_range[0];
			copy_dst_offset.y = dst_range[1];

			/* (the TS2 check above should make this unneeded) */
			copy_size.x = pcsx2_max_i(copy_size.x, dst_range[2]);
			copy_size.y = pcsx2_max_i(copy_size.y, dst_range[3]);
		}
		else
		{
			hws_rintersect(copy_range, src_bounds);
			copy_dst_offset.x = copy_range[0];
			copy_dst_offset.y = copy_range[1];
		}
	}

	if (!(copy_range[0] < copy_range[2] && copy_range[1] < copy_range[3]))
	{
		/* read outside of the RT */
		unscaled_size->x = 1;
		unscaled_size->y = 1;
		*scale           = 1.0f;
		conf->tex        = NULL;
		conf->ps.tfx     = 4;
		return;
	}

	*unscaled_size = copy_size;
	*scale         = gs->m_downscale_source ? 1.0f : src_target->m_scale;

	scaled_copy_size.x = gs_f2i(gs_ceilf((float)copy_size.x * *scale));
	scaled_copy_size.y = gs_f2i(gs_ceilf((float)copy_size.y * *scale));

	/* Both copies below are draws (StretchRect), so the copy is a target:
	 * a plain texture cannot be drawn into on D3D. */
	src_tex = (gs_texture*)src_target->m_texture;
	gs_device_recycle(dev, (gs_texture*)*src_copy);
	*src_copy = (GS_TC_TEX*)(src_tex->m_type == GS_TEXTYPE_DEPTH_STENCIL
			? gs_device_create_depth_stencil(dev, scaled_copy_size.x, scaled_copy_size.y, src_tex->m_format, false)
			: gs_device_create_render_target(dev, scaled_copy_size.x, scaled_copy_size.y, src_tex->m_format, true));
	if (!*src_copy)
	{
		conf->tex    = NULL;
		conf->ps.tfx = 4;
		return;
	}

	if (gs->m_downscale_source)
	{
		/* (no box filtering of depth, or of fractional scales, yet) */
		gs_rectf src_rect, dst_rect;
		src_rect.x = 0.0f;
		src_rect.y = 0.0f;
		src_rect.z = 1.0f;
		src_rect.w = 1.0f;
		dst_rect.x = 0.0f;
		dst_rect.y = 0.0f;
		dst_rect.z = (float)src_unscaled_size.x;
		dst_rect.w = (float)src_unscaled_size.y;
		dev->m_ops->stretch_rect(dev, src_tex, &src_rect, (gs_texture*)*src_copy, &dst_rect,
			src_tex->m_type == GS_TEXTYPE_DEPTH_STENCIL ? GS_SHADER_CONVERT_DEPTH_COPY : GS_SHADER_CONVERT_COPY, false);
	}
	else
	{
		int offset[4];
		gs_rectf src_rect, dst_rect;
		offset[0] = copy_range[0] - copy_dst_offset.x;
		offset[1] = copy_range[1] - copy_dst_offset.y;
		offset[2] = copy_range[2] - copy_dst_offset.x;
		offset[3] = copy_range[3] - copy_dst_offset.y;

		/* a texel more for bilinear, after the offset */
		copy_range[0] -= 1;
		copy_range[1] -= 1;
		copy_range[2] += 1;
		copy_range[3] += 1;
		hws_rintersect(copy_range, src_bounds);

		src_rect.x = (float)copy_range[0] / (float)src_unscaled_size.x;
		src_rect.y = (float)copy_range[1] / (float)src_unscaled_size.y;
		src_rect.z = (float)copy_range[2] / (float)src_unscaled_size.x;
		src_rect.w = (float)copy_range[3] / (float)src_unscaled_size.y;
		dst_rect.x = ((float)copy_range[0] - (float)offset[0]) * *scale;
		dst_rect.y = ((float)copy_range[1] - (float)offset[1]) * *scale;
		dst_rect.z = ((float)copy_range[2] - (float)offset[0]) * *scale;
		dst_rect.w = ((float)copy_range[3] - (float)offset[1]) * *scale;
		dev->m_ops->stretch_rect(dev, src_tex, &src_rect, (gs_texture*)*src_copy, &dst_rect,
			src_tex->m_type == GS_TEXTYPE_DEPTH_STENCIL ? GS_SHADER_CONVERT_DEPTH_COPY : GS_SHADER_CONVERT_COPY, false);
		if (src_target == rt && src_tex->m_type != GS_TEXTYPE_DEPTH_STENCIL)
		{
			h->m_runs_copy.src = src_target->m_texture;
			h->m_runs_copy.dst = *src_copy;
			memcpy(&h->m_runs_copy.range, copy_range, sizeof(copy_range));
			memcpy(&h->m_runs_copy.offset, offset, sizeof(offset));
			h->m_runs_copy.src_size = src_unscaled_size;
			h->m_runs_copy.scale    = *scale;
		}
	}
	conf->tex = (gs_texture*)*src_copy;
}

/* Clamp or repeat set to the texture's size: nothing for the shader */
static bool hws_is_redundant_clamp(u32 clamp, u32 clamp_min, u32 clamp_max, u32 tsize)
{
	const u32 textent = (1u << tsize) - 1u;
	if (clamp == CLAMP_REGION_CLAMP)
		return (clamp_min == 0 && clamp_max >= textent);
	else if (clamp == CLAMP_REGION_REPEAT)
		return (clamp_max == 0 && clamp_min == textent);
	return false;
}

/* With the region extracted, the hardware sampler clamps and repeats
 * (the modes flip: clamp and repeat are the other way round for regions) */
static u32 hws_effective_clamp(u32 clamp, bool has_region)
{
	return (clamp >= CLAMP_REGION_CLAMP && has_region) ? (clamp ^ 3) : clamp;
}

void gs_hw_emulate_texture_sampler(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_target* ds, gs_tc_source* tex,
	const gs_tex_minmax* tmm, GS_TC_TEX** src_copy)
{
	struct gs_state* const gs        = &r->gs;
	gs_hw_state* const h             = &r->hw;
	gs_hw_draw_config* const conf    = &h->m_conf;
	const gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	const gs_drawing_context* const ctx = gs->m_context;
	gs_tc_region source_region;
	bool target_region, redundant_wms, redundant_wmt, complex_wms_wmt, need_mipmap, shader_emulated_sampler,
		can_trilinear, trilinear_manual, native_taps, shader_sampler, bilinear, trilinear_auto, indexed;
	gs_point unscaled_size;
	float scale, scale_factor, scale_rt;
	const gs_psm_attr* psm;
	const gs_psm_attr* cpsm;
	u32 wms, wmt;
	int trilinear, tw, th, miptw, mipth;
	gs_rectf WH;

	/* (a channel shuffle keeps its texture, and takes the palette) */
	if (!gs->m_channel_shuffle)
		conf->tex = (gs_texture*)tex->m_texture;
	conf->pal = (gs_texture*)tex->m_palette;

	/* reads of the current RT or DS */
	source_region = tex->m_region;
	target_region = tex->m_target && source_region.bits != 0;
	if (target_region)
	{
		int sz[2];
		gs_tc_region_size(source_region, tex->m_unscaled_size.x, tex->m_unscaled_size.y, sz);
		unscaled_size.x = sz[0];
		unscaled_size.y = sz[1];
	}
	else
		unscaled_size = tex->m_unscaled_size;
	scale = tex->m_scale;
	hws_handle_texture_hazards(r, rt, ds, tex, tmm, &source_region, &target_region, &unscaled_size, &scale, src_copy);

	/* The source's scale, for reading depth; the target's in z, for line
	 * widths. w: where the draw's native pixel grid starts, in fragments.
	 * Aligned to native, the draw sits half a native pixel on (see
	 * SetupIA's offset), and a sample chosen by native pixel takes that
	 * grid; a snapped sprite is drawn on the fragment grid's own. */
	scale_factor = scale;
	scale_rt     = rt ? rt->m_scale : ds->m_scale;
	conf->cb_ps.ScaleFactor.x = scale_factor * (1.0f / 16.0f);
	conf->cb_ps.ScaleFactor.y = 1.0f / scale_factor;
	conf->cb_ps.ScaleFactor.z = scale_rt;
	conf->cb_ps.ScaleFactor.w =
		(GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NATIVE && !h->m_sprite_edges_snapped) ? 0.5f * scale_rt : 0.0f;

	if ((conf->ps.tex_is_fb && rt->m_rt_alpha_scale)
		|| (tex->m_target && tex->m_from_target && tex->m_target_direct && tex->m_from_target->m_rt_alpha_scale))
		conf->ps.rta_source_correction = 1;

	/* The texture's PSM, not the context's: the cache may have corrected
	 * that for depth. */
	psm  = &gs_psm[tex->m_TEX0.PSM];
	cpsm = psm->pal > 0 ? &gs_psm[cc->TEX0.CPSM] : psm;

	/* Redundant clamps only of local memory and 1x sources: a target keeps
	 * the shader's clamp (GitHub #5851, and the note in Draw). */
	redundant_wms   = hws_is_redundant_clamp(cc->CLAMP.WMS, cc->CLAMP.MINU, cc->CLAMP.MAXU, cc->TEX0.TW);
	redundant_wmt   = hws_is_redundant_clamp(cc->CLAMP.WMT, cc->CLAMP.MINV, cc->CLAMP.MAXV, cc->TEX0.TH);
	wms             = hws_effective_clamp(cc->CLAMP.WMS, !tex->m_target && (gs_tc_region_has_x(source_region) || redundant_wms));
	wmt             = hws_effective_clamp(cc->CLAMP.WMT, !tex->m_target && (gs_tc_region_has_y(source_region) || redundant_wmt));
	complex_wms_wmt = ((wms | wmt) & 2) != 0 || target_region;

	{
		const gs_draw_query q = gs_state_draw_query(gs);
		need_mipmap = gs_draw_is_mipmap_draw(&q);
	}
	shader_emulated_sampler = tex->m_palette || (tex->m_target && !conf->ps.shuffle && cpsm->fmt != 0) || complex_wms_wmt
		|| psm->depth || target_region;
	can_trilinear    = !tex->m_palette && !tex->m_target && !conf->ps.shuffle;
	trilinear_manual = need_mipmap && GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED;

	/* A bilinear read of a scaled target keeps the native draw's filter:
	 * the taps a native texel apart, with the weights of the native pixel,
	 * each fragment reading its own samples of those texels, in the
	 * shader's own sampling. A draw that magnifies the target is left to
	 * the scaled texture's own filter, which is what the scale is for (the
	 * native taps would step over the texels between, and the picture
	 * would look point sampled). The taps take the coordinate along a
	 * screen-space line, which a sprite's is; a triangle's runs in
	 * perspective (a sun glare's quad read that way at 8x came out in
	 * stripes). An indexed read of a scaled target goes through its
	 * palette the same way, magnified too: an index is a native texel's
	 * and the filter runs on the colours looked up (a glare blurred by
	 * bouncing the frame's alpha through a palette was otherwise blurred
	 * over a quarter texel at 4x, and came out a square with lines through
	 * it). A texture at native size read by a scaled draw is read the same
	 * way: a screen composed for the 2x2 average a read at texel edges
	 * makes otherwise showed the texels the average hides, dark lines
	 * through the letters, and a picture stretched a hair short of a texel
	 * read the texel past its edge the native draw weights by nothing. */
	native_taps = scale_rt > 1.0f && hws_linear(r) && (tex->m_target || scale == 1.0f) && cpsm->fmt == 0 && !psm->depth
		&& !need_mipmap && !conf->ps.shuffle && (!gs_hw_magnifies_texture(r) || tex->m_palette)
		&& gs->m_vt.m_primclass == GS_SPRITE_CLASS;
	shader_sampler = shader_emulated_sampler || native_taps;

	bilinear       = hws_linear(r);
	trilinear      = 0;
	trilinear_auto = false; /* mipmaps generated if needed (basic) */
	switch (GSConfig.TriFilter)
	{
		case GS_TRIFILTER_FORCED:
			/* Force Texture LOD0 over generated mipmaps. Bilinear forced,
			 * else min/mag nearest with mip linear; forced trilinear
			 * implies forced mipmaps. */
			if (GSConfig.PGSDisableMipmaps)
				break;
			bilinear = true;
			if (can_trilinear)
			{
				trilinear      = Linear_Mipmap_Linear;
				trilinear_auto = !tex->m_target && (!need_mipmap || GSConfig.HWMipmapMode == GS_MIPMAP_DISABLED);
			}
			break;

		case GS_TRIFILTER_PS2:
		case GS_TRIFILTER_AUTOMATIC:
			/* PS2 trilinear only with mipmapping */
			if (need_mipmap && GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED && can_trilinear)
			{
				trilinear      = ctx->TEX1.MMIN;
				trilinear_auto = !tex->m_target && GSConfig.HWMipmapMode == GS_MIPMAP_DISABLED;
			}
			break;

		default:
			break;
	}

	if (GSConfig.HWMipmapMode >= GS_MIPMAP_UNCLAMPED && !shader_emulated_sampler && ctx->TEX1.MXL > 0 && ctx->TEX1.MMIN >= 2
		&& ctx->TEX1.MMIN <= 5 && !ctx->TEX1.LCM)
	{
		trilinear        = hws_linear(r) ? Linear_Mipmap_Linear : Nearest_Mipmap_Linear;
		trilinear_manual = false;
	}

	/* (1 and 0 are the same) */
	conf->ps.wms = (wms & 2 || target_region) ? wms : 0;
	conf->ps.wmt = (wmt & 2 || target_region) ? wmt : 0;

	/* Depth with bilinear is not done yet; a Z24 swizzle a game set on a
	 * colour texture is no depth format in the cache. (Area 51, Burnout.)
	 * Defaults (0) are left unset, and aem only kept where it matters:
	 * fewer shader permutations. */
	if (conf->ps.shuffle)
	{
		const GIFRegTEXA* const TEXA = &gs->m_draw_env->TEXA;
		float half_pixel[4];

		conf->ps.aem = TEXA->AEM;

		/* a float conversion of depth, else integral scaling */
		if (psm->depth)
			conf->ps.depth_fmt = (((const gs_texture*)tex->m_texture)->m_type != GS_TEXTYPE_DEPTH_STENCIL) ? 3
				: tex->m_32_bits_fmt ? 1 : 2;

		/* a shuffle is 16 bits: aem always */
		if (cc->TEX0.TCC)
		{
			conf->cb_ps.TA_MaxDepth_Af.x = (float)(int)TEXA->TA0 / 255.0f;
			conf->cb_ps.TA_MaxDepth_Af.y = (float)(int)TEXA->TA1 / 255.0f;
		}

		/* moving channels: no interpolating more than asked */
		bilinear = bilinear && hws_linear(r);

		gs_hw_realign_target_texture_coordinate(r, tex, half_pixel);
		conf->cb_vs.texture_offset.x = half_pixel[0];
		conf->cb_vs.texture_offset.y = half_pixel[1];
	}
	else if (tex->m_target)
	{
		/* An old target: AEM and the index resolved on the GPU */
		const GIFRegTEXA* const TEXA = &gs->m_draw_env->TEXA;
		float half_pixel[4];

		/* the 32/24/16 bits colour (AEM) */
		conf->ps.aem_fmt = cpsm->fmt;
		conf->ps.aem     = TEXA->AEM;

		/* no AEM upload for 32 bits */
		if (cpsm->fmt)
		{
			conf->cb_ps.TA_MaxDepth_Af.x = (float)(int)TEXA->TA0 / 255.0f;
			conf->cb_ps.TA_MaxDepth_Af.y = (float)(int)TEXA->TA1 / 255.0f;
		}

		/* the index format */
		if (tex->m_palette)
		{
			if (cc->TEX0.PSM == PSMT4HL)
				conf->ps.pal_fmt = 1;
			else if (cc->TEX0.PSM == PSMT4HH)
				conf->ps.pal_fmt = 2;
			else
				conf->ps.pal_fmt = 3;

			/* The RT's alpha read as an index (Star Ocean 3's stencil):
			 * no bilinear forced on that. */
			bilinear = bilinear && hws_linear(r);
		}

		/* depth: a float conversion, no interpolation forced */
		if (((const gs_texture*)tex->m_texture)->m_type == GS_TEXTYPE_DEPTH_STENCIL)
		{
			conf->ps.depth_fmt = (psm->bpp == 16) ? 2 : 1;
			bilinear = bilinear && hws_linear(r);
		}

		gs_hw_realign_target_texture_coordinate(r, tex, half_pixel);
		conf->cb_vs.texture_offset.x = half_pixel[0];
		conf->cb_vs.texture_offset.y = half_pixel[1];

		if (gs->m_vt.m_primclass == GS_SPRITE_CLASS && gs->m_index.tail >= 4 && gs_psm[cc->TEX0.PSM].bpp >= 16
			&& ((tex->m_from_target_TEX0.PSM & 0x30) == 0x30 || gs_psm[cc->TEX0.PSM].pal > 0))
			gs_hw_handle_manual_deswizzle(r);
	}
	else if (tex->m_palette)
	{
		/* An 8 bits texture: AEM is done on the CLUT; 4 bit indices are
		 * converted to 8. */
		conf->ps.pal_fmt = 3;
	}
	/* (else a standard texture: index and AEM expanded on the CPU) */

	{
		const s32* const c = (const s32*)(const void*)&gs->m_vt.m_min.c;
		if (cc->TEX0.TFX == TFX_MODULATE && (gs->m_vt.m_eq.value & HWS_EQ_RGBA) == HWS_EQ_RGBA && c[0] == 128 && c[1] == 128
			&& c[2] == 128 && c[3] == 128)
			conf->ps.tfx = TFX_DECAL; /* five instructions fewer in the fragment shader */
		else
			conf->ps.tfx = cc->TEX0.TFX;
	}

	conf->ps.tcc         = cc->TEX0.TCC;
	conf->ps.ltf         = bilinear && shader_sampler;
	conf->ps.native_taps = native_taps && bilinear;
	/* A read of the target being drawn is fetched at the fragment's own
	 * position, not through the map's texture. Moving divided ST with
	 * derivatives is exact only for affine coordinates; perspective car
	 * atlases in RR5 otherwise read unrelated material texels. */
	conf->ps.sample_map = ((tex->m_scaled_indexed && tex->m_palette && !target_region) || gs_hw_is_sample_map_draw(r, tex))
		&& !bilinear && !need_mipmap && !conf->ps.tex_is_fb
		&& gs_sample_map_affine(gs->m_vt.m_primclass == GS_SPRITE_CLASS, gs->PRIM->FST, (gs->m_vt.m_eq.value & HWS_EQ_Q) != 0);
	/* The map's native pixels half a line tall: 4096 on the grid's offset
	 * (see tfx's NativeOffset). */
	if (conf->ps.sample_map && h->m_field_rows)
		conf->cb_ps.ScaleFactor.w += 4096.0f;
	/* (an index texture: every one with GPU palette conversion, and those
	 * the hash cache indexed because they came with a second palette) */
	indexed = GSConfig.GPUPaletteConversion
		|| (tex->m_palette && tex->m_texture && ((const gs_texture*)tex->m_texture)->m_format == GS_TEX_UNORM8);
	conf->ps.point_sampler =
		g_gs_device_c->m_features.broken_point_sampler && indexed && !target_region && (!bilinear || shader_emulated_sampler);

	tw    = 1 << cc->TEX0.TW;
	th    = 1 << cc->TEX0.TH;
	miptw = 1 << tex->m_TEX0.TW;
	mipth = 1 << tex->m_TEX0.TH;

	WH.x = (float)tw;
	WH.y = (float)th;
	WH.z = miptw * scale;
	WH.w = mipth * scale;

	/* a target smaller or larger than TW/TH */
	conf->cb_ps.STScale.x = (float)miptw / (float)unscaled_size.x;
	conf->cb_ps.STScale.y = (float)mipth / (float)unscaled_size.y;

	if (target_region)
	{
		/* texelFetch and a clamp; the upper bound exclusive, the last
		 * sample one before it at the texture's scale */
		int rr[4];
		gs_tc_region_rect(source_region, tex->m_unscaled_size.x, tex->m_unscaled_size.y, rr);
		conf->cb_ps.STRange.x = (float)rr[0] * scale;
		conf->cb_ps.STRange.y = (float)rr[1] * scale;
		conf->cb_ps.STRange.z = (float)rr[2] * scale - 1.0f;
		conf->cb_ps.STRange.w = (float)rr[3] * scale - 1.0f;
		conf->ps.region_rect  = 1;
	}
	else if (!tex->m_target)
	{
		/* (targets are not offset: STScale does it) */
		if (gs_tc_region_has_x(source_region))
		{
			conf->cb_ps.STRange.x = (float)gs_tc_region_min_x(source_region) / (float)miptw;
			conf->cb_ps.STRange.z =
				(float)miptw / (float)(gs_tc_region_max_x(source_region) - gs_tc_region_min_x(source_region));
			conf->ps.adjs = 1;
		}
		if (gs_tc_region_has_y(source_region))
		{
			conf->cb_ps.STRange.y = (float)gs_tc_region_min_y(source_region) / (float)mipth;
			conf->cb_ps.STRange.w =
				(float)mipth / (float)(gs_tc_region_max_y(source_region) - gs_tc_region_min_y(source_region));
			conf->ps.adjt = 1;
		}
	}

	conf->ps.fst = gs->PRIM->FST && !(h->m_sprite_edges_snapped && gs->PRIM->TME);

	conf->cb_ps.WH          = WH;
	conf->cb_ps.HalfTexel.x = -0.5f / WH.z;
	conf->cb_ps.HalfTexel.y = -0.5f / WH.w;
	conf->cb_ps.HalfTexel.z = 0.5f / WH.z;
	conf->cb_ps.HalfTexel.w = 0.5f / WH.w;
	if (complex_wms_wmt)
	{
		/* The region clamp is inclusive: past either end lands on the
		 * centre of the end texel's outermost sample, which is what the GS
		 * reads there with either filter; a scaled texture has its end
		 * texel's samples all the way to its edge. The native half-pixel
		 * offset leaves a scaled target's first samples undrawn, so under
		 * it the low end lands on the texel's last sample instead. The
		 * repeat's values go as the integers' bits. */
		const float last_sample  = 1.0f - 0.5f / tex->m_scale;
		const float first_sample = (GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NATIVE) ? last_sample : 1.0f - last_sample;
		s32 c[4];
		float region_repeat[4], region_clamp[4];
		c[0] = (s32)cc->CLAMP.MINU;
		c[1] = (s32)cc->CLAMP.MINV;
		c[2] = (s32)cc->CLAMP.MAXU;
		c[3] = (s32)cc->CLAMP.MAXV;
		memcpy(region_repeat, c, sizeof(region_repeat));
		region_clamp[0] = ((float)c[0] + first_sample) / WH.x;
		region_clamp[1] = ((float)c[1] + first_sample) / WH.y;
		region_clamp[2] = ((float)c[2] + last_sample) / WH.x;
		region_clamp[3] = ((float)c[3] + last_sample) / WH.y;
		if (wms >= CLAMP_REGION_CLAMP)
		{
			conf->cb_ps.MinMax.x = (wms == CLAMP_REGION_CLAMP && !conf->ps.depth_fmt) ? region_clamp[0] : region_repeat[0];
			conf->cb_ps.MinMax.z = (wms == CLAMP_REGION_CLAMP && !conf->ps.depth_fmt) ? region_clamp[2] : region_repeat[2];
		}
		if (wmt >= CLAMP_REGION_CLAMP)
		{
			conf->cb_ps.MinMax.y = (wmt == CLAMP_REGION_CLAMP && !conf->ps.depth_fmt) ? region_clamp[1] : region_repeat[1];
			conf->cb_ps.MinMax.w = (wmt == CLAMP_REGION_CLAMP && !conf->ps.depth_fmt) ? region_clamp[3] : region_repeat[3];
		}
	}

	if (trilinear_manual)
	{
		conf->cb_ps.LODParams.x = (float)ctx->TEX1.K / 16.0f;
		conf->cb_ps.LODParams.y = (float)(1 << ctx->TEX1.L);
		conf->cb_ps.LODParams.z = (GSConfig.HWMipmapMode >= GS_MIPMAP_UNCLAMPED) ? gs_log2f(rt ? rt->m_scale : ds->m_scale)
			: (float)((GSConfig.HWMipmapMode == GS_MIPMAP_ALL_LEVELS) ? 0.0f : (float)h->m_lod.x);
		conf->cb_ps.LODParams.w = (float)h->m_lod.y;
		conf->ps.manual_lod     = 1;
	}
	else if (trilinear_auto)
	{
		hws_generate_mipmaps_if_needed((gs_texture*)tex->m_texture);
		conf->ps.automatic_lod = 1;
	}

	/* the TC offset hack */
	conf->ps.tcoffsethack          = h->m_userhacks_tcoffset;
	conf->cb_ps.TCOffsetHack.x     = h->m_userhacks_tcoffset_x / WH.x;
	conf->cb_ps.TCOffsetHack.y     = h->m_userhacks_tcoffset_y / WH.y;
	conf->cb_vs.texture_scale.x    = (1 / 16.0f) / WH.x;
	conf->cb_vs.texture_scale.y    = (1 / 16.0f) / WH.y;

	/* the sampler's clamp only in CLAMP mode; REGION_CLAMP in the shader */
	conf->sampler.tau = (wms == CLAMP_REPEAT && !target_region);
	conf->sampler.tav = (wmt == CLAMP_REPEAT && !target_region);
	if (shader_sampler)
	{
		/* bilinear in the shader: the sampler's trilinear only for the
		 * mip selection */
		conf->sampler.biln  = 0;
		conf->sampler.aniso = 0;
		conf->sampler.triln = (trilinear >= Linear_Mipmap_Nearest) ? (trilinear - Nearest_Mipmap_Nearest) : 0;
	}
	else
	{
		/* Anisotropy does not work with textureLod (automatic_lod uses
		 * texture), and only for triangles: sprites are flat. */
		const bool anisotropic = gs->m_vt.m_primclass == GS_TRIANGLE_CLASS && !trilinear_manual;
		conf->sampler.biln  = bilinear;
		conf->sampler.aniso = anisotropic;
		conf->sampler.triln = trilinear;
		if (anisotropic && !trilinear_manual)
			conf->ps.automatic_lod = 1;
	}

	/* the base level only, where mipmaps are neither given nor made: a
	 * manual trilinear uploads the chain, an automatic one makes it */
	conf->sampler.lodclamp = !(trilinear_manual || trilinear_auto);
}
