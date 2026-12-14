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

/* A draw put together and sent (GSRendererHW::DrawPrims, as it was in
 * C++): depth, the channel and texture shuffles, destination alpha and
 * the way it is tested, the alpha the targets will hold, blending, the
 * alpha test in one pass or two, the vertex transform, the texture, the
 * scissor, and the draw sent as it is or as runs. tests/gshwdrawprims
 * holds this to that C++. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWEmulate.h"
#include "GSHWShuffle.h"
#include "GSTCSurface.h"
#include "GSTCTargetOps.h"
#include "../Common/GSArray.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"

#define HWP_EQ_Z (1u << 18)
/* GSShader::PS_AFAIL */
#define HWP_PS_AFAIL_KEEP 0
#define HWP_PS_AFAIL_RGB_ONLY 3

static gs_draw_query hwp_q(const gs_renderer_hw* r) { return gs_state_draw_query(&r->gs); }

static int hwp_alpha_max(gs_renderer_hw* r) { return gs_hw_alpha_min_max(r)->max; }
static int hwp_alpha_min(gs_renderer_hw* r) { return gs_hw_alpha_min_max(r)->min; }

static bool hwp_coverage_alpha(const gs_renderer_hw* r)
{
	const gs_draw_query q = hwp_q(r);
	return gs_draw_is_coverage_alpha(&q);
}

/* GSVector4i::rintersect(...).eq(v): v inside r, lane by lane */
static int hwp_clamp(int v, int lo, int hi)
{
	v = v > lo ? v : lo;
	return v < hi ? v : hi;
}
static void hwp_rintersect(int v[4], const int r[4])
{
	v[0] = hwp_clamp(v[0], r[0], r[2]);
	v[1] = hwp_clamp(v[1], r[1], r[3]);
	v[2] = hwp_clamp(v[2], r[0], r[2]);
	v[3] = hwp_clamp(v[3], r[1], r[3]);
}
static bool hwp_rcontains(const int r[4], const int v[4])
{
	int c[4];
	memcpy(c, v, sizeof(c));
	hwp_rintersect(c, r);
	return c[0] == v[0] && c[1] == v[1] && c[2] == v[2] && c[3] == v[3];
}

/* Alpha the draw writes as the test lets it, over all the target */
static bool hwp_full_cover(gs_renderer_hw* r, const gs_tc_target* rt, bool DATE)
{
	const gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	const bool afail_always_fb_alpha = cc->TEST.AFAIL == AFAIL_FB_ONLY
		|| (cc->TEST.AFAIL == AFAIL_RGB_ONLY && gs_psm[cc->FRAME.PSM].trbpp != 32);
	const bool always_passing_alpha = !cc->TEST.ATE || afail_always_fb_alpha || (cc->TEST.ATE && cc->TEST.ATST == ATST_ALWAYS);
	return hwp_rcontains((const int*)(const void*)&r->gs.m_r, (const int*)(const void*)&rt->m_valid)
		&& r->gs.m_primitive_covers_without_gaps == GS_GAPS_FULL_COVER
		&& !(DATE || !always_passing_alpha || !gs_hw_is_depth_always_passing(r));
}

/* GSHWDrawConfig::PSSelector::DisableColorOutput */
static void hwp_disable_color_output(gs_hw_ps_selector* ps)
{
	ps->blend_a = ps->blend_b = ps->blend_c = ps->blend_d = 0;
	ps->tex_is_fb = 0;
	ps->fbmask = 0;
	ps->no_color = ps->no_color1 = 1;
}

/* GSRendererHW::EmulateATST of a pass's shader */
static void hwp_emulate_atst(const gs_renderer_hw* r, float* aref, gs_hw_ps_selector* ps, bool pass_2)
{
	u32 atst = (u32)ps->atst;
	gs_hw_emulate_atst(r, aref, &atst, pass_2);
	ps->atst = atst;
}

static void hwp_unscale_rt_alpha(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_source* tex, bool req_src_update)
{
	gs_tc_target_rt_alpha(rt, false);
	r->hw.m_conf.rt = (gs_texture*)rt->m_texture;
	if (req_src_update)
		tex->m_texture = rt->m_texture;
}

void gs_hw_draw_prims(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_target* ds, gs_tc_source* tex, const gs_tex_minmax* tmm)
{
	struct gs_state* const gs              = &r->gs;
	gs_hw_state* const h                   = &r->hw;
	gs_hw_draw_config* const conf          = &h->m_conf;
	const gs_hw_cached_ctx* const cc       = &h->m_cached_ctx;
	const GSDrawingEnvironment* const env  = gs->m_draw_env;
	const gs_drawing_context* const ctx    = gs->m_context;
	gs_device* const dev                   = g_gs_device_c;
	const bool has_shuffle                 = h->m_texture_shuffle_info.type != GS_HW_TS_NONE;
	bool DATE = rt && cc->TEST.DATE && cc->FRAME.PSM != PSMCT24;
	bool DATE_PRIMID = false, DATE_BARRIER = false, DATE_one = false;
	gs_device_features features;
	int afail_type, blend_alpha_min, blend_alpha_max, rt_new_alpha_min, rt_new_alpha_max;
	bool needs_ad, req_src_update, can_scale_rt_alpha, new_scale_rt_alpha;
	bool ate_first_pass, ate_second_pass, ate_RGBA_then_Z, ate_RGB_then_Z;
	gs_texture* temp_ds = NULL;
	GS_TC_TEX* tex_copy = NULL;
	const gs_tc_target* rt_or_ds;
	float rtscale, sx, sy, ox, oy, ox2, oy2;
	gs_int2 rtsize;

	gs_hw_reset_states(r);

	conf->cb_vs.texture_offset.x = 0.0f;
	conf->cb_vs.texture_offset.y = 0.0f;
	conf->ps.scanmsk = env->SCANMSK.MSK;
	conf->rt = rt ? (gs_texture*)rt->m_texture : NULL;
	conf->ds = ds ? (gs_texture*)ds->m_texture : NULL;

	/* Z before the channel shuffle */
	gs_hw_emulate_zbuffer(r, ds);

	/* The channel selection effect, done first: it changes the vertices
	 * (overlap and accurate blending see them) */
	if (gs->m_channel_shuffle && tex && tex->m_from_target)
		gs_hw_emulate_channel_shuffle(r, tex->m_from_target, false);
	else
		memset(&conf->cb_ps.ChannelOffset, 0, sizeof(conf->cb_ps.ChannelOffset));

	/* an upscaling fix for line and grid seams */
	gs_hw_merge_sprite(r, tex);

	{
		const gs_draw_query q = hwp_q(r);
		gs->m_prim_overlap = gs_draw_primitive_overlap(&q, &gs->m_drawlist);
	}

	if (rt)
		gs_hw_emulate_texture_shuffle_and_fbmask(r, rt, tex);

	features = dev->m_features;

	if (DATE)
	{
		const bool is_overlap_alpha = gs->m_prim_overlap != GS_OVERLAP_NO && !(cc->FRAME.FBMSK & 0x80000000u);
		if (cc->TEST.DATM == 0)
		{
			/* Some pixels >= 1 fail, or the alpha some write reaches 1 */
			DATE = rt->m_alpha_max >= 128
				|| (is_overlap_alpha && rt->m_alpha_min < 128
					&& (hwp_alpha_max(r) >= 128 || (ctx->FBA.FBA || hwp_coverage_alpha(r))));

			/* all fail */
			if (DATE && rt->m_alpha_min >= 128)
				return;
		}
		else
		{
			/* Some pixels < 1 fail, or the alpha some write drops below 1 */
			DATE = rt->m_alpha_min < 128
				|| (is_overlap_alpha && rt->m_alpha_max >= 128
					&& (hwp_alpha_min(r) < 128 && !(ctx->FBA.FBA || hwp_coverage_alpha(r))));

			if (DATE && rt->m_alpha_max < 128)
				return;
		}
	}

	afail_type = (cc->TEST.AFAIL == AFAIL_RGB_ONLY && (cc->FRAME.PSM & 0xF) != 0) ? (int)AFAIL_FB_ONLY : (int)cc->TEST.AFAIL;
	if (cc->TEST.ATE
		&& ((afail_type != AFAIL_FB_ONLY && afail_type != AFAIL_RGB_ONLY) || !gs->PRIM->ABE || !gs_hw_is_using_as_in_blend(r)))
	{
		const gs_draw_query q = hwp_q(r);
		gs_draw_correct_ate_alpha_min_max(&q, cc->TEST.ATST, (int)cc->TEST.AREF);
	}

	needs_ad = rt && ctx->ALPHA.C == 1 && rt->m_alpha_min != rt->m_alpha_max && rt->m_alpha_max > 128;

	/* the alpha the blend reads, and the target will hold */
	blend_alpha_min = rt_new_alpha_min = 0;
	blend_alpha_max = rt_new_alpha_max = 255;
	if (rt)
	{
		const int fba_value = env->CTXT[env->PRIM.CTXT].FBA.FBA * 128;
		blend_alpha_min = rt_new_alpha_min = rt->m_alpha_min;
		blend_alpha_max = rt_new_alpha_max = rt->m_alpha_max;

		/* C24/Z24: alpha 1 */
		if (gs_psm[rt->m_TEX0.PSM].trbpp == 24)
		{
			blend_alpha_min = 128;
			blend_alpha_max = 128;
		}

		if ((gs_util_channel_mask(cc->FRAME.PSM) & 0x8) && !has_shuffle)
		{
			const int s_alpha_max = hwp_alpha_max(r) | fba_value;
			const int s_alpha_min = hwp_alpha_min(r) | fba_value;
			const bool full_cover = hwp_full_cover(r, rt, DATE);
			/* (the API's own on DX, where blend levels leave FBMask out) */
			const u32 fb_mask = conf->colormask.wa ? (conf->ps.fbmask ? (u32)conf->cb_ps.FbMask.w : 0) : 0xFF;
			const u32 alpha_mask = (gs_psm[rt->m_TEX0.PSM].fmsk & 0xFF000000u) >> 24;
			if ((fb_mask & alpha_mask) == 0)
			{
				if (full_cover)
				{
					rt_new_alpha_max = s_alpha_max;
					rt_new_alpha_min = s_alpha_min;
				}
				else
				{
					rt_new_alpha_max = pcsx2_max_i(s_alpha_max, rt_new_alpha_max);
					rt_new_alpha_min = pcsx2_min_i(s_alpha_min, rt_new_alpha_min);
				}
			}
			else if ((fb_mask & alpha_mask) != alpha_mask)
			{
				/* partly masked: any of the bits could be set */
				const u32 new_max_alpha = (s_alpha_max != s_alpha_min)
					? ((u32)pcsx2_min_i(s_alpha_max, ((1 << (32 - count_leading_zero((s32)(u32)s_alpha_max))) - 1)) & ~fb_mask)
					: ((u32)s_alpha_max & ~fb_mask);
				const u32 curr_max = (rt_new_alpha_max != rt_new_alpha_min && rt->m_alpha_range)
					? ((u32)((1 << (32 - count_leading_zero((s32)(u32)rt_new_alpha_max))) - 1) & fb_mask)
					: ((u32)(rt_new_alpha_max | rt_new_alpha_min) & fb_mask);
				if (full_cover)
					rt_new_alpha_max = (int)(new_max_alpha | curr_max);
				else
					rt_new_alpha_max = pcsx2_max_i((int)(new_max_alpha | curr_max), rt_new_alpha_max);

				rt_new_alpha_min = pcsx2_min_i(s_alpha_min, rt_new_alpha_min);
			}

			if ((fb_mask & alpha_mask) != alpha_mask)
			{
				if (full_cover && (fb_mask & alpha_mask) == 0)
					rt->m_alpha_range = s_alpha_max != s_alpha_min;
				else
					rt->m_alpha_range |= ((u32)s_alpha_max & ~fb_mask) != ((u32)s_alpha_min & ~fb_mask);
			}
		}
		else if (has_shuffle && conf->colormask.wa)
		{
			/* a shuffle's alpha top bits are TEXA's */
			const int ta_max = pcsx2_max_i(env->TEXA.TA1, env->TEXA.TA0);
			const int ta_min = pcsx2_min_i(env->TEXA.TA1, env->TEXA.TA0);
			const gs_rectf* const mn = (const gs_rectf*)(const void*)&gs->m_vt.m_min.p;
			const gs_rectf* const mx = (const gs_rectf*)(const void*)&gs->m_vt.m_max.p;
			int shuffle_rect[4];
			shuffle_rect[0] = (int)mn->x;
			shuffle_rect[1] = (int)mn->y;
			shuffle_rect[2] = (int)mx->x;
			shuffle_rect[3] = (int)mx->y;
			if (!hwp_rcontains(shuffle_rect, (const int*)(const void*)&rt->m_valid) || (cc->FRAME.FBMSK & 0xFFFC0000u))
			{
				rt_new_alpha_max = pcsx2_max_i((ta_max & 0x80) + 127, rt_new_alpha_max) | fba_value;
				rt_new_alpha_min = pcsx2_min_i(ta_min & 0x80, rt_new_alpha_min);
			}
			else
			{
				rt_new_alpha_max = ((ta_max & 0x80) + 127) | fba_value;
				rt_new_alpha_min = (ta_min & 0x80) | fba_value;
			}
			rt->m_alpha_range = true;
		}

		/* With overlap, the blend can read old values and new */
		if (gs->m_prim_overlap != GS_OVERLAP_NO)
		{
			blend_alpha_min = pcsx2_min_i(blend_alpha_min, rt_new_alpha_min);
			blend_alpha_max = pcsx2_max_i(blend_alpha_max, rt_new_alpha_max);
		}

		if (!rt->m_32_bits_fmt)
		{
			rt_new_alpha_max &= 128;
			rt_new_alpha_min &= 128;

			if (rt_new_alpha_max == rt_new_alpha_min)
				rt->m_alpha_range = false;
		}
	}

	/* How DATE is done: before blending, which GL42's cannot be with */
	if (DATE)
	{
		if (cc->TEST.DATM)
		{
			blend_alpha_min = pcsx2_max_i(blend_alpha_min, 128);
			blend_alpha_max = pcsx2_max_i(blend_alpha_max, 128);
		}
		else
		{
			blend_alpha_min = pcsx2_min_i(blend_alpha_min, 127);
			blend_alpha_max = pcsx2_min_i(blend_alpha_max, 127);
		}

		/* (a texture shuffle with DATE takes the accurate path; no overlap
		 * takes it on the devices with barriers) */
		if (features.framebuffer_fetch)
		{
			/* free with framebuffer fetch; the barrier goes below */
			DATE_BARRIER = true;
			conf->require_full_barrier = true;
		}
		else if ((features.texture_barrier && gs->m_prim_overlap == GS_OVERLAP_NO) || has_shuffle)
		{
			if (features.texture_barrier)
			{
				conf->require_full_barrier = true;
				DATE_BARRIER = true;
			}
		}
		/* No blending and edge antialiasing: alpha is coverage, 128, and
		 * the second pass fails or passes for sure */
		else if (conf->colormask.wa && (ctx->FBA.FBA || hwp_coverage_alpha(r)) && features.stencil_buffer)
			DATE_one = !cc->TEST.DATM;
		else if (conf->colormask.wa && !cc->TEST.ATE && !(cc->FRAME.FBMSK & 0x80000000u))
		{
			if (cc->TEST.DATM && hwp_alpha_max(r) < 128 && features.stencil_buffer)
				DATE_one = true; /* only the first pixel passes (it writes 0) */
			else if (!cc->TEST.DATM && hwp_alpha_min(r) >= 128 && features.stencil_buffer)
				DATE_one = true; /* only the first pixel passes (it writes 1) */
			else if (features.texture_barrier
				&& ((gs->m_vt.m_primclass == GS_SPRITE_CLASS && gs->m_drawlist.count < 10) || (gs->m_index.tail < 30)))
			{
				/* a barrier splits the draw: cheap for few primitives */
				conf->require_full_barrier = true;
				DATE_BARRIER = true;
			}
			else if (features.primitive_id)
				DATE_PRIMID = true;
			else if (features.texture_barrier)
			{
				conf->require_full_barrier = true;
				DATE_BARRIER = true;
			}
			else if (features.stencil_buffer)
				DATE_one = true; /* (may be off; not expected) */
		}
		else if (!conf->colormask.wa && !cc->TEST.ATE)
		{
			if (features.texture_barrier)
			{
				conf->require_one_barrier = true;
				DATE_BARRIER = true;
			}
		}
	}

	/* dithering, before the blend */
	conf->ps.dither = GSConfig.Dithering > 0 && conf->ps.dst_fmt == GS_PSM_FMT_16 && env->DTHE.DTHE;

	/* no alpha written to 24 bits */
	if (conf->ps.dst_fmt == GS_PSM_FMT_24)
		conf->colormask.wa = 0;

	if (ds)
	{
		/* The trace holds Z as (float)(u32): the top half of the range is
		 * past an int, so bits 31..24 by the unsigned conversion */
		const gs_rectf* const mn = (const gs_rectf*)(const void*)&gs->m_vt.m_min.p;
		const gs_rectf* const mx = (const gs_rectf*)(const void*)&gs->m_vt.m_max.p;
		ds->m_alpha_max = pcsx2_max_i(ds->m_alpha_max, (int)(f32_to_u32_sat(mx->z) >> 24));
		ds->m_alpha_min = pcsx2_min_i(ds->m_alpha_min, (int)(f32_to_u32_sat(mn->z) >> 24));

		if (gs_psm[ds->m_TEX0.PSM].bpp == 16)
		{
			ds->m_alpha_max &= 128;
			ds->m_alpha_min &= 128;
		}
	}

	/* the texture the target: corrected or not, it goes with the target */
	req_src_update = tex && rt && tex->m_target && tex->m_target_direct && tex->m_texture == rt->m_texture;

	/* The scaled alpha flag is set after the texture: tex-is-fb is not
	 * yet a scaled source */
	can_scale_rt_alpha = false;
	new_scale_rt_alpha = false;

	if (rt)
	{
		const bool partial_fbmask = conf->ps.fbmask && conf->cb_ps.FbMask.w != 0xFF && conf->cb_ps.FbMask.w != 0;
		const bool rta_decorrection =
			gs->m_channel_shuffle || has_shuffle || (conf->colormask.wa && (rt_new_alpha_max > 128 || partial_fbmask));

		can_scale_rt_alpha = !needs_ad && (gs_util_channel_mask(cc->FRAME.PSM) & 0x8) && rt_new_alpha_max <= 128;

		if (rta_decorrection)
		{
			if (has_shuffle)
			{
				if (conf->ps.process_ba & GS_HW_SHUFFLE_READ)
				{
					can_scale_rt_alpha = false;
					hwp_unscale_rt_alpha(r, rt, tex, req_src_update);
				}
				else if (conf->colormask.wa)
				{
					can_scale_rt_alpha = false;
					if (!(cc->FRAME.FBMSK & 0xFFFC0000u))
						rt->m_rt_alpha_scale = false;
					else
						hwp_unscale_rt_alpha(r, rt, tex, req_src_update);
				}
			}
			else if (gs->m_channel_shuffle)
			{
				if (conf->ps.tales_of_abyss_hle
					|| (tex && tex->m_from_target && tex->m_from_target == rt && conf->ps.channel == ChannelFetch_ALPHA)
					|| partial_fbmask || rt_new_alpha_max > 128)
				{
					can_scale_rt_alpha = false;
					hwp_unscale_rt_alpha(r, rt, tex, req_src_update);
				}
			}
			else if (rt->m_last_draw == gs_state_n)
			{
				can_scale_rt_alpha = false;
				rt->m_rt_alpha_scale = false;
			}
			else
			{
				can_scale_rt_alpha = false;
				hwp_unscale_rt_alpha(r, rt, tex, req_src_update);
			}
		}

		new_scale_rt_alpha = rt->m_rt_alpha_scale;
	}

	/* AA1: the alpha source coverage, 128, without alpha blending */
	conf->ps.fixed_one_a = hwp_coverage_alpha(r);

	{
		bool opaque;
		{
			const gs_draw_query q = hwp_q(r);
			opaque = gs_draw_is_opaque(&q);
		}
		if ((!opaque || gs_alpha_is_black(&ctx->ALPHA)) && rt
			&& ((conf->colormask.wrgba & 0x7)
				|| (has_shuffle && !h->m_texture_shuffle_info.real_16_bit_source
					&& !(h->m_texture_shuffle_info.channels & GS_HW_TSC_BLUE_TO_ALPHA))))
		{
			gs_hw_emulate_blending(r, blend_alpha_min, blend_alpha_max, DATE, &DATE_PRIMID, &DATE_BARRIER, rt,
				can_scale_rt_alpha, &new_scale_rt_alpha);
		}
		else
		{
			memset(&conf->blend, 0, sizeof(conf->blend)); /* no blending */
			conf->ps.no_color1 = 1;

			/* only when the whole target is overwritten */
			if (can_scale_rt_alpha && !new_scale_rt_alpha && conf->colormask.wa)
				new_scale_rt_alpha = hwp_full_cover(r, rt, DATE);
		}
	}

	if (req_src_update && tex->m_texture != rt->m_texture)
		tex->m_texture = rt->m_texture;

	if (rt)
	{
		rt->m_alpha_max = rt_new_alpha_max;
		rt->m_alpha_min = rt_new_alpha_min;
	}

	/* After EmulateZbuffer. The depth test always passing, it can go in a
	 * second pass: colour first, independent of the alpha test, then
	 * depth by it. */
	ate_first_pass  = !cc->TEST.ATE || cc->TEST.ATST != ATST_NEVER;
	ate_second_pass = cc->TEST.ATE && cc->TEST.ATST != ATST_ALWAYS && cc->TEST.AFAIL != AFAIL_KEEP;
	ate_RGBA_then_Z = false;
	ate_RGB_then_Z  = false;
	if (ate_first_pass && ate_second_pass)
	{
		const bool commutative_depth = (conf->depth.ztst == ZTST_GEQUAL && (gs->m_vt.m_eq.value & HWP_EQ_Z))
			|| conf->depth.ztst == ZTST_ALWAYS || !conf->depth.zwe;
		/* alpha from the source or a constant, or none written */
		const bool commutative_alpha = ctx->ALPHA.C != 1 || !conf->colormask.wa;
		ate_RGBA_then_Z = afail_type == AFAIL_FB_ONLY && commutative_depth;
		/* (the test's verdict reaches the blend as SRC1_ALPHA) */
		ate_RGB_then_Z = afail_type == AFAIL_RGB_ONLY && commutative_depth && commutative_alpha && features.dual_source_blend;
	}

	if (ate_RGBA_then_Z)
	{
		/* all the colour, no depth; no ATE */
		conf->depth.zwe = 0;
	}
	else
	{
		float aref = conf->cb_ps.FogColor_AREF.w;
		hwp_emulate_atst(r, &aref, &conf->ps, false);

		/* (no needless constant buffer updates) */
		conf->cb_ps.FogColor_AREF.w = aref;
		conf->alpha_second_pass.ps_aref = aref;

		if (ate_RGB_then_Z)
		{
			/* The pass or fail in SRC1_ALPHA, which updates A: blending on */
			conf->ps.afail = HWP_PS_AFAIL_RGB_ONLY;
			conf->ps.no_color1 = 0;
			if (!conf->blend.enable)
			{
				memset(&conf->blend, 0, sizeof(conf->blend));
				conf->blend.enable = 1;
				conf->blend.constant_enable = 0;
				conf->blend.src_factor = GS_HW_BLEND_CONST_ONE;
				conf->blend.dst_factor = GS_HW_BLEND_CONST_ZERO;
				conf->blend.op = GS_HW_BLEND_OP_ADD;
				conf->blend.src_factor_alpha = GS_HW_BLEND_SRC1_ALPHA;
				conf->blend.dst_factor_alpha = GS_HW_BLEND_INV_SRC1_ALPHA;
				conf->blend.constant = 0;
			}
			else if (conf->blend_multi_pass.enable)
			{
				conf->blend_multi_pass.blend.src_factor_alpha = GS_HW_BLEND_SRC1_ALPHA;
				conf->blend_multi_pass.blend.dst_factor_alpha = GS_HW_BLEND_INV_SRC1_ALPHA;
			}
			else
			{
				conf->blend.src_factor_alpha = GS_HW_BLEND_SRC1_ALPHA;
				conf->blend.dst_factor_alpha = GS_HW_BLEND_INV_SRC1_ALPHA;
			}

			/* Z written cannot go in one pass: it goes in the second */
			ate_RGBA_then_Z = conf->depth.zwe;
			ate_second_pass = ate_second_pass && ate_RGBA_then_Z;
			conf->depth.zwe = 0;

			/* Pixels pass without A updated, so the stencil would not keep
			 * up: PrimID DATE for stencil DATE */
			if (DATE && !DATE_BARRIER && features.primitive_id)
			{
				DATE_one = false;
				DATE_PRIMID = true;
			}
		}
	}

	/* No colour out for a draw of depth alone (DATE may still read it) */
	if (!rt || conf->colormask.wrgba == 0)
	{
		hwp_disable_color_output(&conf->ps);
		conf->colormask.wrgba = 0;
	}

	if (conf->ps.scanmsk & 2)
		DATE_PRIMID = false; /* the shader's discard has to work */

	/* DATE set up */
	if (!DATE)
		conf->destination_alpha = GS_HW_DATE_OFF;
	else if (DATE_one)
		conf->destination_alpha = GS_HW_DATE_STENCIL_ONE;
	else if (DATE_PRIMID)
		conf->destination_alpha = GS_HW_DATE_PRIMID;
	else if (DATE_BARRIER)
		conf->destination_alpha = GS_HW_DATE_FULL;
	else if (features.stencil_buffer)
		conf->destination_alpha = GS_HW_DATE_STENCIL;

	conf->datm = new_scale_rt_alpha ? cc->TEST.DATM + 2 : cc->TEST.DATM;

	/* Stencil DATE without a depth buffer takes a temporary one (back to
	 * the pool after the draw, as the texture's copy is) */
	if (conf->destination_alpha >= GS_HW_DATE_STENCIL && conf->destination_alpha <= GS_HW_DATE_STENCIL_ONE && !conf->ds)
	{
		temp_ds = gs_device_create_depth_stencil(dev, conf->rt->m_size.x, conf->rt->m_size.y, GS_TEX_DEPTH_STENCIL, false);
		/* (no stencil to test: the draw is dropped, as one whose source
		 * copy could not be made is) */
		if (!temp_ds)
			return;
		conf->ds = temp_ds;
	}

	/* vs */
	conf->vs.tme = gs->m_process_texture;
	conf->vs.fst = gs->PRIM->FST && !(h->m_sprite_edges_snapped && gs->PRIM->TME);

	rt_or_ds = rt ? rt : ds;
	rtscale  = rt_or_ds->m_scale;
	rtsize   = ((const gs_texture*)rt_or_ds->m_texture)->m_size;
	ox       = (float)(int)ctx->XYOFFSET.OFX;
	oy       = (float)(int)ctx->XYOFFSET.OFY;
	/* A fragment at scale S is sample j of its native pixel n: with no
	 * offset at n + j/S, from the point the GS samples at. Aligned to
	 * native, the samples centre on it, n - 1/2 + (j + 1/2)/S, the draw
	 * moved half a native pixel. The Normal offset moves only a draw to a
	 * target the game reads back at its own width (a blend, a corona, a
	 * blur over the picture), or to depth alone, by the same half pixel.
	 * A snapped sprite already covers the native pixels the GS covers,
	 * with its coordinates at their positions, and moves by neither. */
	if ((GSConfig.UserHacks_HalfPixelOffset != GS_HPO_NATIVE || h->m_sprite_edges_snapped) && rtscale > 1.0f)
	{
		sx  = 2.0f * rtscale / (float)(rtsize.x << 4);
		sy  = 2.0f * rtscale / (float)(rtsize.y << 4);
		ox2 = -1.0f / (float)rtsize.x;
		oy2 = -1.0f / (float)rtsize.y;
		if (GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NORMAL && (!rt || rt->m_half_pixel_shift) && !h->m_sprite_edges_snapped)
		{
			ox2 *= rtscale;
			oy2 *= rtscale;
		}
	}
	else
	{
		const int unscaled_x = rt_or_ds->m_unscaled_size.x;
		const int unscaled_y = rt_or_ds->m_unscaled_size.y;
		sx  = 2.0f / (float)(unscaled_x << 4);
		sy  = 2.0f / (float)(unscaled_y << 4);
		ox2 = -1.0f / (float)unscaled_x;
		oy2 = -1.0f / (float)unscaled_y;
	}

	conf->cb_vs.vertex_scale.x  = sx;
	conf->cb_vs.vertex_scale.y  = sy;
	conf->cb_vs.vertex_offset.x = ox * sx + ox2 + 1;
	conf->cb_vs.vertex_offset.y = oy * sy + oy2 + 1;

	/* sprites are already flat (by the CPU or the GS) */
	conf->ps.iip = (gs->m_vt.m_primclass == GS_SPRITE_CLASS) ? 0 : gs->PRIM->IIP;
	conf->vs.iip = conf->ps.iip;

	if (DATE_BARRIER)
		conf->ps.date = 5 + cc->TEST.DATM;
	else if (DATE_one)
	{
		if (features.texture_barrier)
		{
			conf->require_one_barrier = true;
			conf->ps.date = 5 + cc->TEST.DATM;
		}
		conf->depth.date = 1;
		conf->depth.date_one = 1;
	}
	else if (DATE_PRIMID)
		conf->ps.date = 1 + cc->TEST.DATM;
	else if (DATE)
		conf->depth.date = 1;

	conf->ps.fba = ctx->FBA.FBA;

	if (conf->ps.dither || conf->blend_multi_pass.dither)
	{
		const GIFRegDIMX* const D = &env->DIMX;

		if (conf->ps.dither || GSConfig.Dithering == 3)
			conf->ps.dither = GSConfig.Dithering;

		conf->cb_ps.DitherMatrix[0].x = (float)D->DM00;
		conf->cb_ps.DitherMatrix[0].y = (float)D->DM01;
		conf->cb_ps.DitherMatrix[0].z = (float)D->DM02;
		conf->cb_ps.DitherMatrix[0].w = (float)D->DM03;
		conf->cb_ps.DitherMatrix[1].x = (float)D->DM10;
		conf->cb_ps.DitherMatrix[1].y = (float)D->DM11;
		conf->cb_ps.DitherMatrix[1].z = (float)D->DM12;
		conf->cb_ps.DitherMatrix[1].w = (float)D->DM13;
		conf->cb_ps.DitherMatrix[2].x = (float)D->DM20;
		conf->cb_ps.DitherMatrix[2].y = (float)D->DM21;
		conf->cb_ps.DitherMatrix[2].z = (float)D->DM22;
		conf->cb_ps.DitherMatrix[2].w = (float)D->DM23;
		conf->cb_ps.DitherMatrix[3].x = (float)D->DM30;
		conf->cb_ps.DitherMatrix[3].y = (float)D->DM31;
		conf->cb_ps.DitherMatrix[3].z = (float)D->DM32;
		conf->cb_ps.DitherMatrix[3].w = (float)D->DM33;
	}
	else if (GSConfig.Dithering > 2)
	{
		conf->ps.dither = GSConfig.Dithering;
		conf->blend_multi_pass.dither = (u8)GSConfig.Dithering;
	}

	if (gs->PRIM->FGE)
	{
		/* the fog colour; AREF kept, rather than a stale alpha loaded */
		u8 fc[4];
		conf->ps.fog = 1;
		memcpy(fc, &env->FOGCOL, sizeof(fc));
		conf->cb_ps.FogColor_AREF.x = (float)fc[0];
		conf->cb_ps.FogColor_AREF.y = (float)fc[1];
		conf->cb_ps.FogColor_AREF.z = (float)fc[2];
	}

	if (tex)
		gs_hw_emulate_texture_sampler(r, rt, ds, tex, tmm, &tex_copy);
	else
	{
		const float scale_factor = rt ? rt->m_scale : ds->m_scale;
		conf->cb_ps.ScaleFactor.x = scale_factor * (1.0f / 16.0f);
		conf->cb_ps.ScaleFactor.y = 1.0f / scale_factor;
		conf->cb_ps.ScaleFactor.z = scale_factor;
		conf->cb_ps.ScaleFactor.w = 0.0f;

		conf->ps.tfx = 4;
	}

	/* the target's scaled alpha flag, which nothing reads after */
	if (rt)
	{
		rt->m_rt_alpha_scale = new_scale_rt_alpha;
		conf->ps.rta_correction = rt->m_rt_alpha_scale;
	}

	/* no barriers with framebuffer fetch */
	if (features.framebuffer_fetch)
	{
		conf->require_one_barrier = false;
		conf->require_full_barrier = false;
	}

	/* one barrier for a full one without overlap, or for a shuffle */
	if (conf->require_full_barrier && (gs->m_prim_overlap == GS_OVERLAP_NO || conf->ps.shuffle))
	{
		conf->require_full_barrier = false;
		conf->require_one_barrier = true;
	}

	/* rs */
	{
		int hacked[4], scissor[4], bounds[4], box[4];
		int sz[2];
		int i;
		sz[0] = rtsize.x;
		sz[1] = rtsize.y;
		if (gs->m_channel_shuffle && h->m_channel_shuffle_page_copy)
		{
			hacked[0] = hacked[1] = 0;
			hacked[2] = hacked[3] = 1024;
		}
		else
			memcpy(hacked, &ctx->scissor.in, sizeof(hacked));
		for (i = 0; i < 4; i++)
			scissor[i] = gs_f2i(rtscale * (float)hacked[i]);
		bounds[0] = 0;
		bounds[1] = 0;
		bounds[2] = rtsize.x;
		bounds[3] = rtsize.y;
		hwp_rintersect(scissor, bounds);

		memcpy(&conf->drawarea, scissor, sizeof(scissor));
		if (!gs->m_channel_shuffle)
		{
			gs_hw_compute_bounding_box(r, sz, rtscale, box);
			hwp_rintersect((int*)(void*)&conf->drawarea, box);
		}
		if (DATE && !DATE_BARRIER)
			conf->scissor = conf->drawarea;
		else
			memcpy(&conf->scissor, scissor, sizeof(scissor));
	}

	gs_hw_setup_ia(r, rtscale, sx, sy);

	conf->alpha_second_pass.enable = ate_second_pass;

	if (ate_second_pass)
	{
		gs_hw_alpha_pass* const p2 = &conf->alpha_second_pass;
		bool wz, wr, wg, wb, wa;

		memcpy(&p2->ps, &conf->ps, sizeof(conf->ps));
		memcpy(&p2->colormask, &conf->colormask, sizeof(conf->colormask));
		memcpy(&p2->depth, &conf->depth, sizeof(conf->depth));

		/* not single pass AFAIL */
		p2->ps.afail = HWP_PS_AFAIL_KEEP;

		/* ATE as the first pass, updating the depth of the pixels that
		 * passed; else the second takes those that failed */
		hwp_emulate_atst(r, &p2->ps_aref, &p2->ps, !ate_RGBA_then_Z);

		wz = conf->depth.zwe;
		wr = conf->colormask.wr;
		wg = conf->colormask.wg;
		wb = conf->colormask.wb;
		wa = conf->colormask.wa;
		switch (afail_type)
		{
			case AFAIL_KEEP: wz = wr = wg = wb = wa = false; break; /* none */
			case AFAIL_FB_ONLY: wz = false; break;                   /* rgba */
			case AFAIL_ZB_ONLY: wr = wg = wb = wa = false; break;    /* z */
			case AFAIL_RGB_ONLY: wz = wa = false; break;             /* rgb */
			default: break;
		}

		/* no depth test with depth writes masked; no alpha test with
		 * every alpha bit masked */
		if (ate_RGBA_then_Z)
		{
			wz = !cc->ZBUF.ZMSK;
			wr = wg = wb = wa = false;
		}

		if (wz || wr || wg || wb || wa)
		{
			p2->depth.zwe = wz;
			p2->colormask.wr = wr;
			p2->colormask.wg = wg;
			p2->colormask.wb = wb;
			p2->colormask.wa = wa;
			if (p2->colormask.wrgba == 0)
				hwp_disable_color_output(&p2->ps);
		}
		else
			p2->enable = false;
	}

	if (!ate_first_pass)
	{
		if (!conf->alpha_second_pass.enable)
		{
			gs_device_recycle(dev, (gs_texture*)tex_copy);
			gs_device_recycle(dev, temp_ds);
			return;
		}

		/* the device draws the first pass always: the second in its place */
		memcpy(&conf->ps, &conf->alpha_second_pass.ps, sizeof(conf->ps));
		memcpy(&conf->colormask, &conf->alpha_second_pass.colormask, sizeof(conf->colormask));
		memcpy(&conf->depth, &conf->alpha_second_pass.depth, sizeof(conf->depth));
		conf->cb_ps.FogColor_AREF.w = conf->alpha_second_pass.ps_aref;
		conf->alpha_second_pass.enable = false;
	}

	conf->drawlist = (conf->require_full_barrier && gs->m_vt.m_primclass == GS_SPRITE_CLASS)
		? GS_ARRAY_ITEMS(&gs->m_drawlist, const u32) : NULL;
	conf->drawlist_count = conf->drawlist ? (u32)gs->m_drawlist.count : 0;

	/* Segments read a copy of the target refreshed run by run, or the
	 * target in place behind a barrier a group of runs: a batch reading
	 * its own pixels in place sees every earlier write as it is, one
	 * reading anything else read it before the batch. */
	if (gs->m_af_seg_count && (h->m_runs_copy.dst || h->m_runs_direct))
		gs_hw_render_runs(r);
	else
		dev->m_ops->render_hw(dev, (struct GSHWDrawConfig*)(void*)conf);
	gs_device_recycle(dev, (gs_texture*)tex_copy);
	gs_device_recycle(dev, temp_ds);
}
