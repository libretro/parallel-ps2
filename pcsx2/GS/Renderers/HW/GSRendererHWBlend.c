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

/* How the hardware renderer blends a draw (GSRendererHW::EmulateBlending,
 * as it was in C++): the GS's equation (A - B) * C + D, with its fixed
 * alpha, colour clamp and per-pixel alpha enable, as the GPU's blend unit
 * does it, as the pixel shader does it reading the target (with the
 * barriers that takes), as a mix of the two, or in two passes; and the
 * colour clip pass's mode. tests/gshwblend holds it to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSTCSurface.h"
#include "GSHWShuffle.h"
#include "GSTCTargetOps.h"
#include "../Common/GSDeviceBase.h"
#include "../../GSLocalMemory.h"
#include "../../GSOptionEnums.h"
#include "../../gs_rect.h"
#include "../../GSDrawQuery.h"

extern gs_lm_psm gs_lm_psm_table[64];

/* A blend state (GSHWDrawConfig::BlendState's constructor) */
static gs_hw_blend_state hwb_state(bool enable, u8 src, u8 dst, u8 op, u8 src_alpha, u8 dst_alpha, bool constant_enable,
	u8 constant)
{
	gs_hw_blend_state b;
	b.key              = 0;
	b.enable           = enable;
	b.constant_enable  = constant_enable;
	b.src_factor       = src;
	b.dst_factor       = dst;
	b.op               = op;
	b.src_factor_alpha = src_alpha;
	b.dst_factor_alpha = dst_alpha;
	b.constant         = constant;
	return b;
}

/* Whether v lies inside r: v clamped into r is v (v.rintersect(r).eq(v)) */
static bool hwb_inside(const gs_recti* v, const gs_recti* r)
{
	return pcsx2_min_i(pcsx2_max_i(v->x, r->x), r->z) == v->x
		&& pcsx2_min_i(pcsx2_max_i(v->y, r->y), r->w) == v->y
		&& pcsx2_min_i(pcsx2_max_i(v->z, r->x), r->z) == v->z
		&& pcsx2_min_i(pcsx2_max_i(v->w, r->y), r->w) == v->w;
}

/* The colour clip pass's mode when the target holds the clip already
 * (resolved now unless the next draw clips too) */
static u8 hwb_colclip_keep(gs_renderer_hw* r, bool has_colclip_texture)
{
	return (has_colclip_texture && !gs_hw_next_draw_col_clip(r)) ? GS_HW_COLCLIP_RESOLVE_ONLY : GS_HW_COLCLIP_NO_MODIFY;
}
/* ... and when the draw clips in a target of its own */
static u8 hwb_colclip_own(gs_renderer_hw* r, bool has_colclip_texture)
{
	const bool next = gs_hw_next_draw_col_clip(r);
	if (has_colclip_texture)
		return next ? GS_HW_COLCLIP_NO_MODIFY : GS_HW_COLCLIP_RESOLVE_ONLY;
	return next ? GS_HW_COLCLIP_CONVERT_ONLY : GS_HW_COLCLIP_CONVERT_AND_RESOLVE;
}

void gs_hw_emulate_blending(gs_renderer_hw* r, int rt_alpha_min, int rt_alpha_max, bool DATE, bool* DATE_PRIMID,
	bool* DATE_BARRIER, gs_tc_target* rt, bool can_scale_rt_alpha, bool* new_rt_alpha_scale)
{
	struct gs_state* s                 = &r->gs;
	gs_hw_draw_config* conf            = &r->hw.m_conf;
	gs_hw_ps_selector* ps              = &conf->ps;
	const gs_hw_cached_ctx* c          = &r->hw.m_cached_ctx;
	const GIFRegALPHA* ALPHA           = &s->m_context->ALPHA;
	const GSDrawingEnvironment* env    = s->m_draw_env;
	const GIFRegCOLCLAMP* COLCLAMP     = &env->COLCLAMP;
	gs_device* const dev               = g_gs_device_c;
	/* (the device's, read where they are) */
	const gs_device_features* features = &dev->m_features;
	const gs_recti* rr                 = (const gs_recti*)&s->m_r;
	const s32* cmax                    = (const s32*)&s->m_vt.m_max.c;
	u8 AFIX;
	bool alpha_c0_eq_zero, alpha_c0_eq_one, alpha_c0_high_min_one, alpha_c0_high_max_one, alpha_c0_eq_less_max_one;
	bool alpha_c1_high_min_one, alpha_c1_high_max_one, alpha_c1_eq_less_max_one, alpha_c1_high_no_rta_correct;
	bool alpha_c2_eq_zero, alpha_c2_eq_one, alpha_c2_eq_less_one, alpha_c2_high_one;
	bool alpha_eq_one, alpha_high_one, alpha_eq_less_one;
	bool blend_ad, alpha_mask, blend_ad_alpha_masked, is_basic_blend;
	u8 blend_index;
	gs_hw_blend blend;
	int blend_flag;
	bool color_dest_blend, PABE, color_dest_blend2, blend_zero_to_one_range, accumulation_blend, blend_non_recursive;
	bool blend_mix1, blend_mix2, blend_mix3, blend_mix, no_prim_overlap, blend_multi_pass_support;
	bool bmix1_multi_pass1, bmix1_multi_pass2, bmix3_multi_pass, one_barrier, prefer_sw_blend, free_blend;
	bool sw_blending = false;

	{
		/* AA1: blending to be on for the draw */
		const bool AA1 = s->PRIM->AA1 && (s->m_vt.m_primclass == GS_LINE_CLASS || s->m_vt.m_primclass == GS_TRIANGLE_CLASS);
		/* PABE: no blending when As < 128; nor for Cs*As + Cd*(1 - As)
		 * when As is 128 */
		const bool PABE_skip = s->PRIM->ABE && env->PABE.PABE
			&& ((gs_hw_alpha_min_max(r)->max < 128)
				|| (gs_hw_alpha_min_max(r)->max == 128 && ALPHA->A == 0 && ALPHA->B == 1 && ALPHA->C == 0 && ALPHA->D == 1));
		/* FBMASK: no colour written, no blending */
		const u32 temp_fbmask    = ps->dst_fmt == GS_PSM_FMT_16 ? 0x00F8F8F8u : 0x00FFFFFFu;
		const bool FBMASK_skip   = (c->FRAME.FBMSK & temp_fbmask) == temp_fbmask;

		/* no blending, no coverage antialiasing */
		if (FBMASK_skip || PABE_skip || !(s->PRIM->ABE || AA1))
		{
			conf->blend.key = 0;
			ps->no_color1   = 1;
			return;
		}
	}

	AFIX = (u8)ALPHA->FIX;

	/* the equation into the shader's bits */
	ps->blend_a = ALPHA->A;
	ps->blend_b = ALPHA->B;
	ps->blend_c = ALPHA->C;
	ps->blend_d = ALPHA->D;

	/* Cs modulated to zero, or untextured and zero: Cs replaced by 0 */
	if ((!s->PRIM->TME || c->TEX0.TFX != TFX_DECAL) && (!s->PRIM->FGE || env->FOGCOL.U32[0] == 0)
		&& cmax[0] == 0 && cmax[1] == 0 && cmax[2] == 0)
	{
		/* modulated, or highlighted by a zero vertex alpha: safe */
		if (!s->PRIM->TME || c->TEX0.TFX == TFX_MODULATE || cmax[3] == 0)
		{
			if (ps->blend_a == 0)
				ps->blend_a = 2;
			if (ps->blend_b == 0)
				ps->blend_b = 2;
			if (ps->blend_d == 0)
				ps->blend_d = 2;
		}
	}

	if (ps->blend_c == 1)
	{
		/* the target's alpha one value: Ad as Af */
		if (rt_alpha_min == rt_alpha_max)
		{
			AFIX        = (u8)rt_alpha_min;
			ps->blend_c = 2;
		}
		/* 24 bits: no alpha, 128 (1.0) as its fixed factor */
		else if (ps->dst_fmt == GS_PSM_FMT_24)
		{
			AFIX        = 128;
			ps->blend_c = 2;
		}
	}
	else if (ps->blend_c == 0 && gs_hw_alpha_min_max(r)->min == gs_hw_alpha_min_max(r)->max)
	{
		AFIX        = (u8)gs_hw_alpha_min_max(r)->max;
		ps->blend_c = 2;
	}

	/* the alpha */
	alpha_c0_eq_zero             = ps->blend_c == 0 && gs_hw_alpha_min_max(r)->max == 0;
	alpha_c0_eq_one              = ps->blend_c == 0 && gs_hw_alpha_min_max(r)->min == 128 && gs_hw_alpha_min_max(r)->max == 128;
	alpha_c0_high_min_one        = ps->blend_c == 0 && gs_hw_alpha_min_max(r)->min > 128;
	alpha_c0_high_max_one        = ps->blend_c == 0 && gs_hw_alpha_min_max(r)->max > 128;
	alpha_c0_eq_less_max_one     = ps->blend_c == 0 && gs_hw_alpha_min_max(r)->max <= 128;
	alpha_c1_high_min_one        = ps->blend_c == 1 && rt_alpha_min > 128;
	alpha_c1_high_max_one        = ps->blend_c == 1 && rt_alpha_max > 128;
	alpha_c1_eq_less_max_one     = ps->blend_c == 1 && rt_alpha_max <= 128;
	alpha_c1_high_no_rta_correct = ps->blend_c == 1 && !(*new_rt_alpha_scale || can_scale_rt_alpha);
	alpha_c2_eq_zero             = ps->blend_c == 2 && AFIX == 0u;
	alpha_c2_eq_one              = ps->blend_c == 2 && AFIX == 128u;
	alpha_c2_eq_less_one         = ps->blend_c == 2 && AFIX <= 128u;
	alpha_c2_high_one            = ps->blend_c == 2 && AFIX > 128u;
	alpha_eq_one                 = alpha_c0_eq_one || alpha_c2_eq_one;
	alpha_high_one               = alpha_c0_high_min_one || alpha_c2_high_one;
	alpha_eq_less_one            = alpha_c0_eq_less_max_one || alpha_c2_eq_less_one;

	/* The equation simplified, before its index is taken */
	if ((ps->blend_a == ps->blend_b) || ((ps->blend_b == ps->blend_d) && alpha_eq_one))
	{
		/* A == B: (A - B) * C is 0, A and B Cs, C As; or B == D with
		 * alpha 1: D swapped with A, then the same */
		if (ps->blend_a != ps->blend_b)
			ps->blend_d = ps->blend_a;
		ps->blend_a = 0;
		ps->blend_b = 0;
		ps->blend_c = 0;
	}
	else if (alpha_c0_eq_zero || alpha_c2_eq_zero)
	{
		/* C == 0: (A - B) * C is 0, A and B Cs */
		ps->blend_a = 0;
		ps->blend_b = 0;
	}
	else if (COLCLAMP->CLAMP && ps->blend_a == 2
		&& (ps->blend_d == 2 || (ps->blend_b == ps->blend_d && (alpha_high_one || alpha_c1_high_min_one))))
	{
		/* clamped: (0 - Cs)*Alpha + 0, (0 - Cd)*Alpha + 0, or with alpha
		 * past 1 (0 - Cd)*Alpha + Cd, (0 - Cs)*F + Cs: all 0, D 0 */
		ps->blend_a = 0;
		ps->blend_b = 0;
		ps->blend_c = 0;
		ps->blend_d = 2;
	}

	/* Ad with alpha writes masked: one barrier is enough (d3d11 reads the
	 * target), Ad swapped for As for the index, put back after */
	blend_ad              = ps->blend_c == 1;
	alpha_mask            = (c->FRAME.FBMSK & 0xFF000000u) == 0xFF000000u;
	blend_ad_alpha_masked = blend_ad && alpha_mask;
	is_basic_blend        = GSConfig.AccurateBlendingUnit >= GS_BLEND_BASIC;
	if (blend_ad_alpha_masked && (((is_basic_blend || (COLCLAMP->CLAMP == 0)) && features->texture_barrier)
		|| ((GSConfig.AccurateBlendingUnit >= GS_BLEND_MEDIUM) || conf->require_one_barrier)))
	{
		ps->a_masked              = 1;
		ps->blend_c               = 0;
		conf->require_one_barrier = true;
	}
	else
		blend_ad_alpha_masked = false;

	blend_index = (u8)(((ps->blend_a * 3 + ps->blend_b) * 3 + ps->blend_c) * 3 + ps->blend_d);
	blend       = gs_hw_blend_map[blend_index];
	blend_flag  = blend.flags;

	if (blend_ad_alpha_masked)
		ps->blend_c = ALPHA->C;

	/* the hardware blend outputs Cd */
	color_dest_blend = (blend_flag & GS_HW_BLEND_FLAG_CD) != 0;

	/* The hardware blend does it, no software blend or colour clip:
	 * Cd*Alpha or Cd*(1 - Alpha), Alpha (As or Af) <= 128. Per pixel
	 * alpha blending */
	PABE = env->PABE.PABE && gs_hw_alpha_min_max(r)->min < 128;

	color_dest_blend2 = !PABE
		&& ((ps->blend_a == 1 && ps->blend_b == 2 && ps->blend_d == 2) || ((ps->blend_b == 1 && ps->blend_d == 1) && ps->blend_a == 2))
		&& (alpha_eq_less_one || (alpha_c1_eq_less_max_one && *new_rt_alpha_scale));
	blend_zero_to_one_range = !PABE
		&& (((ps->blend_b == 1 && ps->blend_d == 1) && ps->blend_a == 0) || (blend_flag & GS_HW_BLEND_FLAG_MIX3))
		&& (alpha_eq_less_one || (alpha_c1_eq_less_max_one && *new_rt_alpha_scale));

	/* the product in the shader, the sum in the blend unit: Cs*As + Cd or
	 * Cs*Af + Cd; with alpha 1 almost anything is one (not those with
	 * (1 + Alpha), whose clamp the mix cannot match) */
	accumulation_blend = (blend_flag & GS_HW_BLEND_FLAG_ACCU) != 0;
	if (alpha_eq_one && (ps->blend_a != ps->blend_d) && blend.dst != GS_HW_BLEND_CONST_ZERO)
		accumulation_blend = true;

	/* no barrier, no read of the target */
	blend_non_recursive = (blend_flag & GS_HW_BLEND_FLAG_NO_REC) != 0;

	/* blend mix: hardware and software together */
	blend_mix1 = (blend_flag & GS_HW_BLEND_FLAG_MIX1) && !(ps->blend_b == ps->blend_d && alpha_high_one);
	blend_mix2 = (blend_flag & GS_HW_BLEND_FLAG_MIX2) != 0;
	blend_mix3 = (blend_flag & GS_HW_BLEND_FLAG_MIX3) != 0;
	blend_mix  = (blend_mix1 || blend_mix2 || blend_mix3) && COLCLAMP->CLAMP;

	no_prim_overlap = s->m_prim_overlap == GS_OVERLAP_NO;

	/* Several passes of the hardware blend when nothing overlaps, where
	 * there are no texture barriers (barriers beat passes beat copies);
	 * some passes hand the unit an SRC1 factor, so dual source only */
	blend_multi_pass_support = !features->texture_barrier && no_prim_overlap && is_basic_blend && COLCLAMP->CLAMP
		&& features->dual_source_blend;
	bmix1_multi_pass1 = blend_multi_pass_support && blend_mix1 && (alpha_c0_high_max_one || alpha_c2_high_one) && ps->blend_d == 2;
	bmix1_multi_pass2 = blend_multi_pass_support && (blend_flag & GS_HW_BLEND_FLAG_MIX1) && ps->blend_b == ps->blend_d
		&& !ps->dither && alpha_high_one;
	bmix3_multi_pass  = blend_multi_pass_support && blend_mix3 && !ps->dither && alpha_high_one;
	/* (no blend mix for a multi pass) */
	blend_mix = blend_mix && !(bmix1_multi_pass1 || bmix1_multi_pass2 || bmix3_multi_pass);

	one_barrier = conf->require_one_barrier || blend_ad_alpha_masked;
	/* Software blending preferred: a full barrier anyway; one barrier and
	 * nothing overlapping; a shuffle (unlikely to overlap) */
	prefer_sw_blend = (features->texture_barrier && conf->require_full_barrier) || (conf->require_one_barrier && no_prim_overlap)
		|| ps->shuffle;
	/* free: no barriers or reads, or a hardware/software mix */
	free_blend = blend_non_recursive || accumulation_blend;

	if (features->texture_barrier)
	{
		const bool blend_requires_barrier = (blend_flag & GS_HW_BLEND_FLAG_A_MAX) /* impossible */
			|| prefer_sw_blend
			/* one draw, and a barrier needed anyway (with fbfetch one is
			 * as good as full) */
			|| (one_barrier && (no_prim_overlap || features->framebuffer_fetch))
			/* alpha past 1 is wrong but with HW2 */
			|| (!(blend_flag & GS_HW_BLEND_FLAG_HW2) && (alpha_c2_high_one || alpha_c0_high_max_one) && no_prim_overlap)
			/* Ad is wrong without software blending (0.5 for 128, not 1) */
			|| (blend_ad && no_prim_overlap && !*new_rt_alpha_scale);

		/* (each level adds to those below it) */
		switch (GSConfig.AccurateBlendingUnit)
		{
			case GS_BLEND_MAXIMUM:
				sw_blending = true;
				/* fallthrough */
			case GS_BLEND_FULL:
				sw_blending = sw_blending || (ps->blend_a != ps->blend_b && alpha_c0_high_max_one);
				/* fallthrough */
			case GS_BLEND_HIGH:
				sw_blending = sw_blending || (alpha_c1_high_max_one || alpha_c1_high_no_rta_correct)
					|| (ps->blend_a != ps->blend_b && alpha_c2_high_one);
				/* fallthrough */
			case GS_BLEND_MEDIUM:
				/* sprites, for post-processing, in small draws (ZoE's
				 * particles are many) */
				sw_blending = sw_blending || (s->m_vt.m_primclass == GS_SPRITE_CLASS && s->m_drawlist.count < 100);
				/* fallthrough */
			case GS_BLEND_BASIC:
				color_dest_blend        = color_dest_blend && !prefer_sw_blend;
				color_dest_blend2       = color_dest_blend2 && !prefer_sw_blend;
				blend_zero_to_one_range = blend_zero_to_one_range && !prefer_sw_blend;
				accumulation_blend      = accumulation_blend && !prefer_sw_blend;
				sw_blending             = sw_blending || blend_requires_barrier;
				sw_blending             = sw_blending || free_blend;
				/* no blend mix over software blending: less accurate */
				blend_mix   = blend_mix && !sw_blending;
				sw_blending = sw_blending || blend_mix;
				/* fallthrough */
			case GS_BLEND_MINIMUM:
				break;
		}
	}
	else
	{
		const bool ad_second_pass = blend_multi_pass_support && alpha_c1_high_no_rta_correct && COLCLAMP->CLAMP
			&& (blend_flag & (GS_HW_BLEND_FLAG_HW3 | GS_HW_BLEND_FLAG_HW5 | GS_HW_BLEND_FLAG_HW6 | GS_HW_BLEND_FLAG_HW7
				| GS_HW_BLEND_FLAG_HW9));

		switch (GSConfig.AccurateBlendingUnit)
		{
			case GS_BLEND_MAXIMUM:
				sw_blending = sw_blending || no_prim_overlap;
				/* fallthrough */
			case GS_BLEND_FULL:
				sw_blending = sw_blending || ((alpha_c0_high_max_one || alpha_c1_high_max_one || alpha_c2_high_one) && no_prim_overlap);
				/* fallthrough */
			case GS_BLEND_HIGH:
				/* Cd*(Alpha + 1) */
				sw_blending = sw_blending || ((ps->blend_a == 1 && ps->blend_d == 1) && no_prim_overlap);
				/* fallthrough */
			case GS_BLEND_MEDIUM:
				/* Ad, where masking, rta correction or a second pass cannot */
				sw_blending = sw_blending
					|| (!(blend_ad_alpha_masked || ad_second_pass) && (alpha_c1_high_max_one || alpha_c1_high_no_rta_correct)
						&& no_prim_overlap);
				/* fallthrough */
			case GS_BLEND_BASIC:
				color_dest_blend        = color_dest_blend && !prefer_sw_blend;
				color_dest_blend2       = color_dest_blend2 && !prefer_sw_blend;
				blend_zero_to_one_range = blend_zero_to_one_range && !prefer_sw_blend;
				accumulation_blend      = accumulation_blend && !prefer_sw_blend;
				sw_blending             = sw_blending || prefer_sw_blend;
				sw_blending             = sw_blending || free_blend;
				blend_mix               = blend_mix && !sw_blending;
				sw_blending             = sw_blending || blend_mix;
				/* fallthrough */
			case GS_BLEND_MINIMUM:
				break;
		}
	}

	/* fbfetch: software blending whenever the target is read anyway (no
	 * second colour out) */
	if (features->framebuffer_fetch && (one_barrier || conf->require_full_barrier))
	{
		sw_blending        = true;
		color_dest_blend   = false;
		accumulation_blend = false;
		blend_mix          = false;
	}

	/* Without a second output (OpenGL ES lacking blend_func_extended) an
	 * equation needing SRC1 is blended in the shader; without barriers
	 * too, from a copy of the target, exact where nothing overlaps */
	if (!features->dual_source_blend && !color_dest_blend
		&& (GS_HW_BLEND_IS_DUAL_SOURCE(blend.src) || GS_HW_BLEND_IS_DUAL_SOURCE(blend.dst) || blend_mix || PABE))
	{
		sw_blending = true;
		blend_mix   = false;
		/* PABE over an accumulation blend takes Cd through SRC1 */
		accumulation_blend = accumulation_blend && !PABE;
		/* these keep the hardware blend through the colour clip */
		color_dest_blend2       = false;
		blend_zero_to_one_range = false;
	}

	/* the colour clip */
	if (COLCLAMP->CLAMP == 0)
	{
		bool has_colclip_texture = dev->m_colclip_rt != NULL;
		bool free_colclip, shader_colclip;

		/* the target resized under it (no game known; careful) */
		if (has_colclip_texture)
		{
			gs_texture* colclip_texture = dev->m_colclip_rt;
			const gs_texture* rtt       = (const gs_texture*)rt->m_texture;
			if (colclip_texture->m_size.x != rtt->m_size.x || colclip_texture->m_size.y != rtt->m_size.y)
			{
				const gs_recti* a = &conf->colclip_update_area;
				gs_rectf src, dst;
				src.x = (float)a->x / (float)colclip_texture->m_size.x;
				src.y = (float)a->y / (float)colclip_texture->m_size.y;
				src.z = (float)a->z / (float)colclip_texture->m_size.x;
				src.w = (float)a->w / (float)colclip_texture->m_size.y;
				dst.x = (float)a->x;
				dst.y = (float)a->y;
				dst.z = (float)a->z;
				dst.w = (float)a->w;
				dev->m_ops->stretch_rect(dev, colclip_texture, &src, (gs_texture*)rt->m_texture, &dst,
					GS_SHADER_CONVERT_COLCLIP_RESOLVE, false);
				gs_device_recycle(dev, colclip_texture);
				dev->m_colclip_rt   = NULL;
				has_colclip_texture = false;
			}
		}

		free_colclip = !has_colclip_texture && (features->framebuffer_fetch || no_prim_overlap || blend_non_recursive);
		/* without a target holding the accumulation exactly (OpenGL ES
		 * with neither norm16 nor float colour buffers): in the shader */
		shader_colclip = !features->colclip_hw;

		if (color_dest_blend || color_dest_blend2 || blend_zero_to_one_range)
		{
			/* no overflow: no colour clip */
			sw_blending        = false;
			conf->colclip_mode = hwb_colclip_keep(r, has_colclip_texture);
		}
		else if (free_colclip || shader_colclip)
		{
			/* the fastest, one pass */
			ps->colclip        = 1;
			sw_blending        = true;
			accumulation_blend = false;
			blend_mix          = false;
			conf->colclip_mode = hwb_colclip_keep(r, has_colclip_texture);
		}
		else if (accumulation_blend)
		{
			/* fast, two passes */
			ps->colclip_hw     = 1;
			sw_blending        = true;
			conf->colclip_mode = hwb_colclip_own(r, has_colclip_texture);
		}
		else if (sw_blending)
		{
			/* slow, perhaps several passes (barely used) */
			ps->colclip        = 1;
			conf->colclip_mode = hwb_colclip_keep(r, has_colclip_texture);
		}
		else
		{
			ps->colclip_hw     = 1;
			conf->colclip_mode = hwb_colclip_own(r, has_colclip_texture);
		}

		conf->colclip_frame = c->FRAME;
	}

	/* per pixel alpha blending (Breath of Fire Dragon Quarter, Strawberry
	 * Shortcake, Super Robot Wars, Cartoon Network Racing, Simple 2000
	 * Series Vol.81, SOTC) */
	if (PABE && sw_blending)
	{
		if (accumulation_blend && (blend.op != GS_HW_BLEND_OP_REV_SUBTRACT))
		{
			/* Cs when As < 1, by Cd through the second output (not with a
			 * reverse subtraction, Cd would have to be 0) */
			ps->pabe = 1;
		}
		else if (features->texture_barrier)
		{
			/* pure software blending, reading the target */
			color_dest_blend   = false;
			accumulation_blend = false;
			blend_mix          = false;
			ps->pabe           = 1;
			/* no HDR with software blending: the software colour clip */
			if (ps->colclip_hw)
			{
				const bool has_colclip_texture = dev->m_colclip_rt != NULL;
				ps->colclip_hw     = 0;
				ps->colclip        = 1;
				conf->colclip_mode = has_colclip_texture ? GS_HW_COLCLIP_EARLY_RESOLVE : GS_HW_COLCLIP_NO_MODIFY;
			}
		}
		else
			ps->pabe = !(accumulation_blend || blend_mix);
	}

	if (color_dest_blend)
	{
		/* the output is Cd: no blending of either kind */
		conf->blend.key = 0;
		ps->no_color1   = 1;
		ps->blend_a = ps->blend_b = ps->blend_c = ps->blend_d = 0;
		sw_blending = false; /* (DATE_PRIMID) */
		/* RGB not written */
		conf->colormask.wrgba &= 0x8;

		/* the whole target overwritten: its alpha scale may start */
		if (can_scale_rt_alpha && !*new_rt_alpha_scale && conf->colormask.wa)
		{
			const bool afail_fb_only = c->TEST.AFAIL == AFAIL_FB_ONLY;
			const bool full_cover    = hwb_inside((const gs_recti*)&rt->m_valid, rr)
				&& s->m_primitive_covers_without_gaps == GS_GAPS_FULL_COVER
				&& !(DATE || !afail_fb_only || !gs_hw_is_depth_always_passing(r));
			*new_rt_alpha_scale = full_cover;
		}
		return;
	}
	else if (sw_blending)
	{
		/* the fixed alpha, for the shader */
		if (ps->blend_c == 2)
			conf->cb_ps.TA_MaxDepth_Af.w = (float)AFIX / 128.0f;

		if (accumulation_blend)
		{
			/* the hardware adds or subtracts */
			conf->blend = hwb_state(true, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ONE, blend.op, GS_HW_BLEND_CONST_ONE,
				GS_HW_BLEND_CONST_ZERO, false, 0);

			/* Cd out of the software blend: the hardware's */
			if (ps->blend_a == 1)
				ps->blend_a = 2;
			if (ps->blend_b == 1)
				ps->blend_b = 2;
			if (ps->blend_d == 1)
				ps->blend_d = 2;

			if (ps->blend_a == 2)
			{
				/* only (Cs - 0)*Something + Cd, or alpha 1: normalised */
				ps->blend_a = ps->blend_d;
				ps->blend_d = 2;
			}

			if (blend.op == GS_HW_BLEND_OP_REV_SUBTRACT)
			{
				if (ps->colclip_hw)
				{
					/* HDR is unorm, always positive: the shader inverts,
					 * the clip drops the negative */
					conf->blend.op = GS_HW_BLEND_OP_ADD;
				}
				else
				{
					/* the unit subtracts the other way: the shader's output
					 * positive, 0 - Cs as Cs - 0 */
					ps->blend_a = ps->blend_b;
					ps->blend_b = 2;
				}
			}
			else if (ps->pabe)
				conf->blend.dst_factor = GS_HW_BLEND_SRC1_COLOR;

			/* no second output but for PABE (ONE replaces it) */
			ps->no_color1 = ps->pabe == 0;
		}
		else if (blend_mix)
		{
			/* dithering off for a blend mix, where needed */
			if (ps->dither)
			{
				const bool can_dither = (ps->blend_a == 0 && ps->blend_b == 1) || (ps->blend_a == 1 && ps->blend_b == 0);
				ps->dither        = can_dither;
				ps->dither_adjust = can_dither;
			}

			if (blend_mix1)
			{
				if (ps->blend_b == ps->blend_d && (alpha_c0_high_min_one || alpha_c1_high_min_one || alpha_c2_high_one))
				{
					/* alpha past 128: Cs*Alpha + Cd*(1 - Alpha) as
					 * Cs*Alpha - Cd*(Alpha - 1) */
					blend.dst    = GS_HW_BLEND_SRC1_COLOR;
					blend.op     = GS_HW_BLEND_OP_SUBTRACT;
					ps->blend_hw = GS_HW_BLEND_HW_BMIX1_ALPHA_HIGH_ONE;
				}
				else if (ps->blend_a == ps->blend_d)
				{
					/* Cd*(Alpha + 1) - Cs*Alpha is always wrong: Cs divided
					 * by Alpha, closer */
					ps->blend_hw = GS_HW_BLEND_HW_BMIX1_SRC_HALF;
				}
				ps->blend_a = 0;
				ps->blend_b = 2;
				ps->blend_d = 2;
			}
			else if (blend_mix2)
			{
				/* Cs*(Alpha + 1) overflowing: Cd*Alpha's alpha changed */
				blend.dst    = GS_HW_BLEND_SRC1_COLOR;
				ps->blend_hw = GS_HW_BLEND_HW_BMIX2_OVERFLOW;
				ps->blend_a  = 0;
				ps->blend_b  = 2;
				ps->blend_d  = 0;
			}
			else if (blend_mix3)
			{
				ps->blend_a = 2;
				ps->blend_b = 0;
				ps->blend_d = 0;
			}

			/* no second output unless the destination's factor is it */
			ps->no_color1 = !GS_HW_BLEND_IS_DUAL_SOURCE(blend.dst);
			/* the source blend in the shader: ONE */
			conf->blend = hwb_state(true, GS_HW_BLEND_CONST_ONE, blend.dst, blend.op, GS_HW_BLEND_CONST_ONE,
				GS_HW_BLEND_CONST_ZERO, ps->blend_c == 2, AFIX);
			ps->blend_mix = (blend.op == GS_HW_BLEND_OP_REV_SUBTRACT) ? 2 : 1;
		}
		else
		{
			/* no hardware blending */
			conf->blend.key = 0;
			ps->no_color1   = 1;

			/* (no a_masked for the masked Ad case) */
			if (blend_non_recursive && blend_ad_alpha_masked)
				conf->require_one_barrier = true;
			else if (features->texture_barrier)
				conf->require_full_barrier = conf->require_full_barrier || !blend_non_recursive;
			else
				conf->require_one_barrier = conf->require_one_barrier || !blend_non_recursive;
		}
	}
	else
	{
		/* no software blending */
		const bool rta_correction = can_scale_rt_alpha && !blend_ad_alpha_masked && ps->blend_c == 1
			&& !(blend_flag & GS_HW_BLEND_FLAG_A_MAX);
		u8 src_factor_alpha, dst_factor_alpha;

		ps->blend_a = 0;
		ps->blend_b = 0;
		ps->blend_d = 0;

		if (rta_correction)
		{
			const bool afail_always_fb_alpha = c->TEST.AFAIL == AFAIL_FB_ONLY
				|| (c->TEST.AFAIL == AFAIL_RGB_ONLY && gs_lm_psm_table[c->FRAME.PSM].attr.trbpp != 32);
			const bool always_passing_alpha = !c->TEST.ATE || afail_always_fb_alpha || (c->TEST.ATE && c->TEST.ATST == ATST_ALWAYS);
			const bool full_cover = hwb_inside((const gs_recti*)&rt->m_valid, rr)
				&& s->m_primitive_covers_without_gaps == GS_GAPS_FULL_COVER
				&& !(*DATE_PRIMID || *DATE_BARRIER || !always_passing_alpha || !gs_hw_is_depth_always_passing(r));

			if (!full_cover)
			{
				gs_tc_target_rt_alpha(rt, true);
				conf->rt = (gs_texture*)rt->m_texture;
			}

			*new_rt_alpha_scale          = true;
			alpha_c1_high_no_rta_correct = false;
			ps->rta_correction           = rt->m_rt_alpha_scale;
		}

		if (blend_multi_pass_support)
		{
			/* (the equation's table entry, read where it is) */
			const gs_hw_blend* blend_multi_pass = &gs_hw_blend_map[blend_index];
			gs_hw_blend_multi_pass* mp          = &conf->blend_multi_pass;
			if (bmix1_multi_pass1)
			{
				/* Alpha As or Af: Cs*Alpha - Cd*Alpha, Cd*Alpha - Cs*Alpha.
				 * 1: Cd - Cs or Cs - Cd; 2: that blended with an alpha range
				 * of 0-2 */
				blend.src    = GS_HW_BLEND_CONST_ONE;
				blend.dst    = GS_HW_BLEND_CONST_ONE;
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_ALPHA_DST_FACTOR;
				mp->blend    = hwb_state(true, GS_HW_BLEND_DST_COLOR, (ps->blend_c == 2) ? GS_HW_BLEND_CONST_COLOR : GS_HW_BLEND_SRC1_COLOR,
					GS_HW_BLEND_OP_ADD, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, ps->blend_c == 2, AFIX);
			}
			else if (bmix1_multi_pass2)
			{
				/* Alpha As or Af: Cs*Alpha + Cd*(1 - Alpha). 1: the blend
				 * with alpha halved, subtracted (alpha past 1); 2: doubled */
				ps->blend_hw = GS_HW_BLEND_HW_SRC_INV_DST_BLEND_HALF;
				blend.src    = GS_HW_BLEND_CONST_ONE;
				blend.dst    = GS_HW_BLEND_SRC1_COLOR;
				blend.op     = GS_HW_BLEND_OP_SUBTRACT;
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_ONE_DST_FACTOR;
				mp->blend    = hwb_state(true, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE, blend_multi_pass->op,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if (bmix3_multi_pass)
			{
				/* Alpha As or Af: Cd*Alpha + Cs*(1 - Alpha). 1: alpha halved,
				 * reverse subtracted; 2: doubled */
				ps->blend_hw = GS_HW_BLEND_HW_INV_SRC_DST_BLEND_HALF;
				blend.src    = GS_HW_BLEND_CONST_ONE;
				blend.dst    = GS_HW_BLEND_SRC1_COLOR;
				blend.op     = GS_HW_BLEND_OP_REV_SUBTRACT;
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_ONE_DST_FACTOR;
				mp->blend    = hwb_state(true, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE, blend_multi_pass->op,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if ((alpha_c0_high_max_one || alpha_c1_high_no_rta_correct || alpha_c2_high_one) && (blend_flag & GS_HW_BLEND_FLAG_HW1))
			{
				/* Alpha As, Ad or Af: Cd*(1 + Alpha). 1: halved; 2: doubled */
				ps->blend_hw = GS_HW_BLEND_HW_SRC_HALF_ONE_DST_FACTOR;
				blend.dst    = (ps->blend_c == 1) ? GS_HW_BLEND_DST_ALPHA : GS_HW_BLEND_SRC1_COLOR;
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_ONE_DST_FACTOR;
				mp->blend    = hwb_state(true, blend_multi_pass->src, GS_HW_BLEND_CONST_ONE, blend_multi_pass->op,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & GS_HW_BLEND_FLAG_HW3))
			{
				/* Alpha Ad: Cs*Alpha, Cs*Alpha + Cd, Cd - Cs*Alpha. 2: Cs*Alpha
				 * added or reverse subtracted by the blend's op */
				mp->enable = true;
				mp->blend  = hwb_state(true, blend_multi_pass->src, GS_HW_BLEND_CONST_ONE, blend_multi_pass->op,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if ((alpha_c0_high_max_one || alpha_c2_high_one) && (blend_flag & GS_HW_BLEND_FLAG_HW4))
			{
				/* Alpha As or Af: Cs + Cd*Alpha, Cs - Cd*Alpha. 1: Cd*Alpha
				 * with alpha 0-2; 2: added to or subtracted from Cs */
				const u8 dither = (u8)ps->dither;
				ps->blend_hw = GS_HW_BLEND_HW_SRC_ALPHA_DST_FACTOR;
				ps->dither   = 0;
				blend.src    = GS_HW_BLEND_DST_COLOR;
				blend.dst    = (ps->blend_c == 2) ? GS_HW_BLEND_CONST_COLOR : GS_HW_BLEND_SRC1_COLOR;
				blend.op     = GS_HW_BLEND_OP_ADD;
				mp->enable   = true;
				mp->blend_hw = 0;
				mp->dither   = (u8)(dither * GSConfig.Dithering);
				mp->blend    = hwb_state(true, blend_multi_pass->src, GS_HW_BLEND_CONST_ONE, blend_multi_pass->op,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & GS_HW_BLEND_FLAG_HW5))
			{
				/* Alpha Ad: Cd*Alpha - Cs*Alpha, Cs*Alpha - Cd*Alpha. 2: doubled */
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_ONE_DST_FACTOR;
				mp->blend    = hwb_state(true, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_OP_ADD,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & GS_HW_BLEND_FLAG_HW6))
			{
				/* Alpha Ad: Cs + Cd*Alpha, Cs - Cd*Alpha. 1: Cs halved; 2: doubled */
				ps->blend_c  = 2;
				AFIX         = 64;
				blend.src    = GS_HW_BLEND_CONST_COLOR;
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_ONE_DST_FACTOR;
				mp->blend    = hwb_state(true, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_OP_ADD,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & GS_HW_BLEND_FLAG_HW7))
			{
				/* Alpha Ad: Cd*(1 - Alpha). 1: Cd halved, Cd - Cd*Alpha; 2: doubled */
				ps->blend_hw = GS_HW_BLEND_HW_SRC_HALF_ONE_DST_FACTOR;
				blend.src    = GS_HW_BLEND_DST_COLOR;
				blend.dst    = GS_HW_BLEND_DST_ALPHA;
				blend.op     = GS_HW_BLEND_OP_SUBTRACT;
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_ONE_DST_FACTOR;
				mp->blend    = hwb_state(true, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_OP_ADD,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if (blend_flag & GS_HW_BLEND_FLAG_HW8)
			{
				/* Alpha Ad: Cs*(1 + Alpha). 1: Cs; 2: Cs doubled, Cs*Alpha added */
				mp->enable   = true;
				mp->blend_hw = GS_HW_BLEND_HW_SRC_DOUBLE;
				mp->blend    = hwb_state(true, GS_HW_BLEND_DST_ALPHA, GS_HW_BLEND_CONST_ONE, blend_multi_pass->op,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & GS_HW_BLEND_FLAG_HW9))
			{
				/* Alpha Ad: Cs*(1 - Alpha). 1: Cs*(1 - Alpha); 2: Cs*Alpha
				 * subtracted */
				mp->enable = true;
				mp->blend  = hwb_state(true, GS_HW_BLEND_DST_ALPHA, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_OP_REV_SUBTRACT,
					GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, false, 0);
			}
		}

		if (!conf->blend_multi_pass.enable && (blend_flag & GS_HW_BLEND_FLAG_HW1))
			ps->blend_hw = GS_HW_BLEND_HW_SRC_ONE_DST_FACTOR;
		else if (blend_flag & GS_HW_BLEND_FLAG_HW2)
			ps->blend_hw = GS_HW_BLEND_HW_SRC_ALPHA_DST_FACTOR;
		else if (!conf->blend_multi_pass.enable && alpha_c1_high_no_rta_correct && (blend_flag & GS_HW_BLEND_FLAG_HW3))
			ps->blend_hw = GS_HW_BLEND_HW_SRC_DOUBLE;

		if (ps->blend_c == 2
			&& (ps->blend_hw == GS_HW_BLEND_HW_SRC_ALPHA_DST_FACTOR || ps->blend_hw == GS_HW_BLEND_HW_SRC_HALF_ONE_DST_FACTOR
				|| ps->blend_hw == GS_HW_BLEND_HW_SRC_INV_DST_BLEND_HALF || ps->blend_hw == GS_HW_BLEND_HW_INV_SRC_DST_BLEND_HALF
				|| conf->blend_multi_pass.blend_hw == GS_HW_BLEND_HW_SRC_ALPHA_DST_FACTOR))
			conf->cb_ps.TA_MaxDepth_Af.w = (float)AFIX / 128.0f;

		src_factor_alpha = conf->blend_multi_pass.enable ? GS_HW_BLEND_CONST_ZERO : GS_HW_BLEND_CONST_ONE;
		dst_factor_alpha = conf->blend_multi_pass.enable ? GS_HW_BLEND_CONST_ONE : GS_HW_BLEND_CONST_ZERO;
		conf->blend = hwb_state(true, blend.src, blend.dst, blend.op, src_factor_alpha, dst_factor_alpha, ps->blend_c == 2, AFIX);

		/* no second output when unused (some drivers' bugs, Intel's) */
		ps->no_color1 = !GS_HW_BLEND_IS_DUAL_SOURCE(conf->blend.src_factor) && !GS_HW_BLEND_IS_DUAL_SOURCE(conf->blend.dst_factor)
			&& !GS_HW_BLEND_IS_DUAL_SOURCE(conf->blend_multi_pass.blend.src_factor)
			&& !GS_HW_BLEND_IS_DUAL_SOURCE(conf->blend_multi_pass.blend.dst_factor);
	}

	/* the shader rounds the other way for a reverse subtraction */
	if (conf->blend.op == GS_HW_BLEND_OP_REV_SUBTRACT)
		ps->round_inv = 1;

	/* DATE_PRIMID finds the primitive that wrote the bad alpha by its ID;
	 * software blending runs the draw one primitive at a time (the ID
	 * always 1): DATE_BARRIER instead, done last, which saves the split
	 * and barriers where mixed blending is used */
	if (sw_blending && *DATE_PRIMID && conf->require_full_barrier)
	{
		conf->require_full_barrier = true;
		*DATE_PRIMID  = false;
		*DATE_BARRIER = true;
	}
}
