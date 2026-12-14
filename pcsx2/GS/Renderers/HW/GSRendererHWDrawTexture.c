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

/* A draw's texture (the third part of GSRendererHW::Draw, as it was in
 * C++): the mip level drawn and the clamp at it, the texels read, a
 * texture region estimated from the UVs, whether the draw is a shuffle,
 * which of the texture's colour and alpha are read (none: no texture),
 * the source looked up, and the alpha test tried again on the source's
 * alpha. tests/gshwdrawtexture holds this to that C++. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCLookup.h"
#include "GSTCSources.h"
#include "GSTCSurface.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_cvt.h"

/* (int)round(d), d at least 0: to the nearest, halves up, exactly (d -
 * floor(d) is exact in a double). A negative d is 0 here: the level is
 * clamped to 0 after, and round() of one is 0 or below. */
static double hwdt_round_level(double d)
{
	double r;
	if (!(d >= 0.0))
		return 0.0;
	r = floor(d);
	if (d - r >= 0.5)
		r += 1.0;
	return r;
}

/* The mip level drawn (code from the SW renderer), the texture at it and
 * the clamp at its size; the levels the hash cache uploads */
static void hwdt_mip_level(gs_renderer_hw* r, GIFRegTEX0* TEX0, GIFRegCLAMP* MIP_CLAMP, int hash_lod_range[2])
{
	struct gs_state* const gs        = &r->gs;
	gs_hw_state* const h             = &r->hw;
	const gs_drawing_context* ctx    = gs->m_context;
	const float* const vt_lod        = (const float*)(const void*)&gs->m_vt.m_lod;
	const int interpolation          = (ctx->TEX1.MMIN & 1) + 1; /* 1: round, 2: tri */
	const int mxl                    = pcsx2_min_i((int)ctx->TEX1.MXL, 6);
	int k                            = (ctx->TEX1.K + 8) >> 4;
	int lcm                          = ctx->TEX1.LCM;

	if ((int)vt_lod[0] >= mxl)
	{
		k = mxl;  /* the lod at the last level */
		lcm = 1;  /* constant */
	}

	if (gs->PRIM->FST)
		lcm = 1;

	if (lcm == 1)
	{
		h->m_lod.x = pcsx2_max_i(k, 0);
		h->m_lod.y = h->m_lod.x;
	}
	else
	{
		/* not constant, but taken as it */
		if (interpolation == 2)
		{
			/* mipmap linear: both levels sampled, the big one taken */
			h->m_lod.x = pcsx2_max_i((int)floor(vt_lod[0]), 0);
		}
		else
		{
			/* The GS's lod is 7:4 fixed point: the same with a bigger
			 * margin on rounding, so no undrawn pixel at an edge loads the
			 * big level */
			if (ceil(vt_lod[0]) < vt_lod[1])
				h->m_lod.x = pcsx2_max_i((int)hwdt_round_level(vt_lod[0] + 0.0625 + 0.01), 0);
			else
				h->m_lod.x = pcsx2_max_i((int)hwdt_round_level(vt_lod[0] + 0.0625), 0);
		}

		h->m_lod.y = pcsx2_max_i((int)ceil(vt_lod[1]), 0);
	}

	h->m_lod.x = pcsx2_min_i(h->m_lod.x, mxl);
	h->m_lod.y = pcsx2_min_i(h->m_lod.y, mxl);

	if (GSConfig.HWMipmapMode < GS_MIPMAP_ALL_LEVELS)
	{
		float* const tmin = (float*)(void*)&gs->m_vt.m_min.t;
		float* const tmax = (float*)(void*)&gs->m_vt.m_max.t;
		int i, j;

		if (h->m_lod.x == 0)
			*TEX0 = h->m_cached_ctx.TEX0;
		else
		{
			const gs_draw_query q = gs_state_draw_query(gs);
			*TEX0 = gs_draw_tex0_layer(&q, (u32)h->m_lod.x);
		}

		/* The whole chain from the level up goes to the hash cache, for a
		 * texture using more levels; the basic mode's base alone does, its
		 * levels made from it anyway */
		hash_lod_range[0] = h->m_lod.x;
		hash_lod_range[1] = mxl;

		MIP_CLAMP->MINU >>= h->m_lod.x;
		MIP_CLAMP->MINV >>= h->m_lod.x;
		MIP_CLAMP->MAXU >>= h->m_lod.x;
		MIP_CLAMP->MAXV >>= h->m_lod.x;

		for (i = 0; i < h->m_lod.x; i++)
			for (j = 0; j < 4; j++)
			{
				tmin[j] *= 0.5f;
				tmax[j] *= 0.5f;
			}
	}
	else
	{
		/* (from 0: the caller's) */
		hash_lod_range[1] = mxl;
		*TEX0 = h->m_cached_ctx.TEX0;
	}
}

/* A 16-bit frame read by a 16-bit texture that a shuffle would draw: a
 * 32-bit target there, or sprites 8 pixels wide reading 8 texels from
 * the other half of a 16-pixel group */
static bool hwdt_shuffle_target(gs_renderer_hw* r, u32 fm)
{
	struct gs_state* const gs        = &r->gs;
	const gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	const u32 vm_bytes               = gs->m_mem.lm.m_vm_bytes;
	bool shuffle_target              = false;

	if (gs_frame_block_for_memory(&cc->FRAME, vm_bytes) != cc->TEX0.TBP0)
	{
		/* A channel shuffle into a new target has the wrong FBW: the C++
		 * took it from the source, which is not looked up yet here (a
		 * null source, read by a shuffle). The frame's own is all there
		 * is. */
		const float* const pmax = (const float*)(const void*)&gs->m_vt.m_max.p;
		GIFRegTEX0 FRAME_TEX0;
		gs_tc_lookup_args a;
		gs_tc_target* tgt;

		FRAME_TEX0.U64 = 0;
		FRAME_TEX0.TBP0 = gs_frame_block_for_memory(&cc->FRAME, vm_bytes);
		FRAME_TEX0.TBW = cc->FRAME.FBW;
		FRAME_TEX0.PSM = cc->FRAME.PSM;

		memset(&a, 0, sizeof(a));
		a.TEX0 = FRAME_TEX0;
		a.base_block = FRAME_TEX0.TBP0;
		a.vm_bytes = g_tc->host.mem->m_vm_bytes;
		a.size[0] = (int)pmax[0];
		a.size[1] = (int)pmax[1];
		a.scale = gs_renderer_hw_texture_scale_factor(r);
		a.type = GS_TC_RENDER_TARGET;
		a.used = false;
		a.fbmask = fm;
		a.preload = GSConfig.PreloadFrameWithGSData;
		a.preserve_rgb = true;
		a.preserve_alpha = true;
		tgt = gs_tc_find_target(gs_tc_lookup_env_of(g_tc), &a);

		if (tgt)
			shuffle_target = tgt->m_32_bits_fmt;
	}
	if (!shuffle_target && gs_psm[cc->TEX0.PSM].bpp == 16)
	{
		const union gs_vertex* const v = gs->m_vertex.buff;
		const int tw = 1 << cc->TEX0.TW;
		const int first_x = (int)(((v[0].f.XYZ.X - gs->m_context->XYOFFSET.OFX) + 8) >> 4);
		/* Q from the second vertex on purpose: a sprite's only valid one,
		 * GSState's rule for the texture bounds too. Without a usable one
		 * there is no texel coordinate to compare with the screen's: no
		 * shuffle, rather than an undefined conversion. */
		const bool q_ok = gs->PRIM->FST || q_is_usable(v[1].f.RGBAQ.Q);
		const int first_u = gs->PRIM->FST ? ((v[0].f.U + 8) >> 4)
			: f32_to_s32_sat(((float)tw * (v[0].f.ST.S / v[1].f.RGBAQ.Q)) + 0.5f);
		const int second_u = gs->PRIM->FST ? ((v[1].f.U + 8) >> 4)
			: f32_to_s32_sat(((float)tw * (v[1].f.ST.S / v[1].f.RGBAQ.Q)) + 0.5f);
		const bool shuffle_coords = q_ok && ((first_x ^ first_u) & 8);
		const int draw_width = abs(v[1].f.XYZ.X - v[0].f.XYZ.X) >> 4;
		/* the texels read 8 apart, either way: taken modulo 2^32, as the
		 * C++'s abs(second_u - first_u) == 8 came out, without its
		 * overflow for a saturated coordinate */
		const u32 read_delta = (u32)second_u - (u32)first_u;

		shuffle_target = shuffle_coords && draw_width == 8 && (read_delta == 8u || read_delta == 0u - 8u);
	}
	return shuffle_target;
}

bool gs_hw_draw_texture(gs_renderer_hw* r, gs_hw_draw_start* d)
{
	struct gs_state* const gs              = &r->gs;
	gs_hw_state* const h                   = &r->hw;
	gs_hw_cached_ctx* const cc             = &h->m_cached_ctx;
	const gs_drawing_context* const ctx    = gs->m_context;
	const GSDrawingEnvironment* const env  = gs->m_draw_env;
	const u32 vm_bytes                     = gs->m_mem.lm.m_vm_bytes;
	const u32 fm_mask                      = d->draw_fm_mask;
	const bool linear                      = (gs->m_vt.m_filter.value & (1u << 3)) != 0;
	u32 fm                                 = d->draw_fm;
	u32 zm                                 = d->draw_zm;
	bool no_rt                             = d->draw_no_rt;
	bool no_ds                             = d->draw_no_ds;
	bool mipmap_active                     = false;
	GIFRegTEX0 TEX0;
	gs_tc_source* src = NULL;
	gs_tex_minmax tmm;

	TEX0.U64 = 0;
	memset(&tmm, 0, sizeof(tmm));

	/* (no texture for a black blend with the vertices' alpha) */
	if (gs->m_process_texture)
	{
		const bool tex_depth = gs_psm[cc->TEX0.PSM].depth != 0;
		GIFRegCLAMP MIP_CLAMP = cc->CLAMP;
		int hash_lod_range[2];
		bool possible_shuffle, need_aem_color, texture_function_color, texture_function_alpha, req_color, alpha_used, req_alpha;
		u32 color_mask;

		hash_lod_range[0] = 0;
		hash_lod_range[1] = 0;
		h->m_lod.x = 0;
		h->m_lod.y = 0;

		{
			const gs_draw_query q = gs_state_draw_query(gs);
			mipmap_active = gs->m_mipmap && gs_draw_is_mipmap_draw(&q);
		}
		if (mipmap_active)
			hwdt_mip_level(r, &TEX0, &MIP_CLAMP, hash_lod_range);
		else if (GSConfig.HWMipmapMode >= GS_MIPMAP_ALL_LEVELS && ctx->TEX1.MXL > 0 && !ctx->TEX1.LCM)
		{
			mipmap_active = true;
			hash_lod_range[1] = pcsx2_min_i((int)ctx->TEX1.MXL, 6);
			TEX0 = cc->TEX0;
		}
		else
			TEX0 = cc->TEX0;

		{
			const gs_draw_query q = gs_state_draw_query(gs);
			tmm = gs_draw_texture_min_max(&q, TEX0, MIP_CLAMP, linear, false);
		}

		/* Snowblind's games set TW/TH to 1024 and use UVs for smaller
		 * textures inside, with junk in local memory around them: made
		 * smaller by the UVs. UVs only: an ST repeat would come out wrong. */
		{
			const float* const tmax = (const float*)(const void*)&gs->m_vt.m_max.t;
			if (GSConfig.UserHacks_EstimateTextureRegion
				&& (gs->PRIM->FST || (MIP_CLAMP.WMS == CLAMP_CLAMP && MIP_CLAMP.WMT == CLAMP_CLAMP)) /* UV, or ST clamped */
				&& TEX0.TW >= 9 && TEX0.TH >= 9 /* 512x512 */
				&& MIP_CLAMP.WMS < CLAMP_REGION_CLAMP && MIP_CLAMP.WMT < CLAMP_REGION_CLAMP /* no region of the game's */
				&& !(tmax[0] >= 512.0f) && !(tmax[1] >= 512.0f)) /* the UVs not actually large */
			{
				/* Clamped to the UVs, not aligned: a duplicate in the hash
				 * cache for each size works better than hashing more. */
				const float half = linear ? 0.5f : 0.0f;
				const int maxt_x = gs_f2i(tmax[0] + half);
				const int maxt_y = gs_f2i(tmax[1] + half);
				MIP_CLAMP.WMS = CLAMP_REGION_CLAMP;
				MIP_CLAMP.WMT = CLAMP_REGION_CLAMP;
				MIP_CLAMP.MINU = 0;
				MIP_CLAMP.MAXU = maxt_x >> h->m_lod.x;
				MIP_CLAMP.MINV = 0;
				MIP_CLAMP.MAXV = maxt_y >> h->m_lod.x;
			}
		}

		{
			const bool shuffle_target = !no_rt && gs_psm[cc->FRAME.PSM].bpp == 16 && hwdt_shuffle_target(r, fm);
			possible_shuffle = !no_rt
				&& ((shuffle_target && gs_psm[cc->FRAME.PSM].bpp == 16)
					|| (gs_frame_block_for_memory(&cc->FRAME, vm_bytes) == cc->TEX0.TBP0
						&& ((cc->TEX0.PSM & 0x6) || cc->FRAME.PSM != cc->TEX0.PSM))
					|| gs_hw_is_possible_channel_shuffle(r));
		}
		need_aem_color = gs_psm[cc->TEX0.PSM].trbpp <= 24 && gs_psm[cc->TEX0.PSM].pal == 0
			&& ((gs->PRIM->ABE && ctx->ALPHA.C == 0) || gs_hw_is_discarding_dst_alpha(r)) && env->TEXA.AEM;
		{
			/* the vertex colour's lanes above 0, as a byte mask */
			const s32* const c = (const s32*)(const void*)&gs->m_vt.m_max.c;
			color_mask = (c[0] > 0 ? 0x000Fu : 0u) | (c[1] > 0 ? 0x00F0u : 0u) | (c[2] > 0 ? 0x0F00u : 0u)
				| (c[3] > 0 ? 0xF000u : 0u);
		}
		texture_function_color = cc->TEX0.TFX == TFX_DECAL || (color_mask & 0xFFF) || (cc->TEX0.TFX > TFX_DECAL && (color_mask & 0xF000));
		texture_function_alpha = cc->TEX0.TFX != TFX_MODULATE || (color_mask & 0xF000);
		req_color = (texture_function_color && (!gs->PRIM->ABE || (gs->PRIM->ABE && gs_hw_is_using_cs_in_blend(r)))
						&& (possible_shuffle || (cc->FRAME.FBMSK & (fm_mask & 0x00FFFFFF)) != (fm_mask & 0x00FFFFFF)))
			|| need_aem_color;
		alpha_used = (gs_util_channel_mask(ctx->TEX0.PSM) == 0x8 || (ctx->TEX0.TCC && texture_function_alpha))
			&& ((gs->PRIM->ABE && gs_hw_is_using_as_in_blend(r)) || (cc->TEST.ATE && cc->TEST.ATST > ATST_ALWAYS)
				|| (possible_shuffle || (cc->FRAME.FBMSK & (fm_mask & 0xFF000000)) != (fm_mask & 0xFF000000)));
		req_alpha = (gs_util_channel_mask(ctx->TEX0.PSM) & 0x8) && alpha_used;

		/* (An alpha of 1.0 sent, blended with the vertices' maybe, would
		 * spare the texture more often: Evolution Snowboarding, Final
		 * Fantasy Dirge of Cerberus, Red Dead Revolver, Stuntman, Tony
		 * Hawk's Underground 2, Ultimate Spider-Man.) */
		if (!req_color && !alpha_used)
			gs->m_process_texture = false;
		else
		{
			gs_tc_source_args a;
			const u32 fb = gs_frame_block_for_memory(&cc->FRAME, vm_bytes);
			if (tex_depth)
			{
				gs_tc_source_args_make(&a, TEX0, env->TEXA, MIP_CLAMP, (const int*)(const void*)&tmm.coverage, NULL,
					possible_shuffle, linear, fb, req_color, req_alpha);
				src = gs_tc_draw_depth_source(g_tc, &a, true, false);
			}
			else
			{
				const bool lods = GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED || GSConfig.TriFilter == GS_TRIFILTER_FORCED;
				gs_tc_source_args_make(&a, TEX0, env->TEXA, MIP_CLAMP, (const int*)(const void*)&tmm.coverage,
					lods ? hash_lod_range : NULL, possible_shuffle, linear, fb, req_color, req_alpha);
				src = gs_tc_draw_source(g_tc, &a, true);
			}

			if (!src)
			{
				gs_hw_cleanup_draw(r, true);
				return false;
			}

			/* The alpha of a source from memory is known only now: the
			 * alpha test tried again with it, and all that follows from it.
			 * Not for a channel shuffle: a target's alpha read as a source
			 * means nothing as an index. */
			if (!gs_hw_is_possible_channel_shuffle(r) && src->m_valid_alpha_minmax)
			{
				u32 new_fm, new_zm;
				{
					const gs_draw_query q = gs_state_draw_query(gs);
					gs_draw_calc_alpha_min_max(&q, src->m_alpha_minmax.min, src->m_alpha_minmax.max);
				}

				new_fm = ctx->FRAME.FBMSK;
				new_zm = (cc->ZBUF.ZMSK || cc->TEST.ZTE == 0
							 || (cc->TEST.ATE && cc->TEST.ATST == ZTST_NEVER && cc->TEST.AFAIL != AFAIL_ZB_ONLY))
					? 0xffffffffu : 0;
				if (cc->TEST.ATE)
				{
					bool passes;
					{
						const gs_draw_query q = gs_state_draw_query(gs);
						passes = gs_draw_try_alpha_test(&q, &new_fm, &new_zm);
					}
					if (passes)
					{
						cc->TEST.ATE = false;
						cc->FRAME.FBMSK = new_fm;
						cc->ZBUF.ZMSK = new_zm != 0;
						fm = new_fm;
						zm = new_zm;
						no_rt = no_rt || (!gs_hw_is_rt_written(r) && !cc->TEST.DATE);
						no_ds = no_ds || (zm != 0 && d->draw_all_depth_tests_pass)
							/* depth written through the RT */
							|| (!no_rt && cc->FRAME.FBP == gs_zbuf_page_for_memory(&cc->ZBUF, vm_bytes) && !gs->PRIM->TME && zm == 0
								&& (fm & fm_mask) == 0 && cc->TEST.ZTE)
							/* no colour or Z written */
							|| (no_rt && zm != 0);
						if (no_rt && no_ds)
						{
							gs_hw_cleanup_draw(r, true);
							return false;
						}
					}
				}
			}
		}
	}

	d->draw_fm            = fm;
	d->draw_zm            = zm;
	d->draw_no_rt         = no_rt;
	d->draw_no_ds         = no_ds;
	d->draw_TEX0          = TEX0;
	d->draw_src           = src;
	d->draw_tmm           = tmm;
	d->draw_mipmap_active = mipmap_active;
	return true;
}
