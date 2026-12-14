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

/* What kind of draw this is (GSRendererHW::CanUseSwPrimRender, OI_BlitFMV,
 * TextureCoversWithoutGapsNotEqual and IsScalingDraw, as they were in
 * C++): a sprite the CPU may draw, an FMV blitted down a texture, sprites
 * whose texture coordinates pave without gaps, and a blit that scales a
 * target up or down. tests/gshwdrawtests holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include <stdlib.h>
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCReadback.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSDirtyRect.h"
#include "../Common/GSTextureBase.h"
#include "../../GSDrawQuery.h"
#include "../../GSPCRTC.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"

#define HWD_V4F(v) ((const gs_rectf*)(const void*)&(v))
#define HWD_RECT(v) ((const gs_recti*)(const void*)&(v))
/* the vertex trace's bits, as the C++ unions name them */
#define HWD_EQ_RGBA           0xFFFFu
#define HWD_FILTER_LINEAR     (1u << 2)
#define HWD_FILTER_OPT_LINEAR (1u << 3)

/* GIFRegALPHA::IsOpaque(amin, amax): the output is Cs, As or zero for
 * alpha in that range */
static bool hwd_alpha_is_opaque(const GIFRegALPHA* a, int amin, int amax)
{
	return ((a->A == a->B || amax == 0) && a->D == 0) || (a->A == 0 && a->B == a->D && amin == 0x80 && amax == 0x80);
}

static gs_tex_minmax hwd_texture_min_max(gs_renderer_hw* r)
{
	const gs_draw_query q = gs_state_draw_query(&r->gs);
	return gs_draw_texture_min_max(&q, r->hw.m_cached_ctx.TEX0, r->hw.m_cached_ctx.CLAMP,
		(r->gs.m_vt.m_filter.value & HWD_FILTER_OPT_LINEAR) != 0, false);
}

bool gs_hw_can_use_sw_prim_render(gs_renderer_hw* r, bool no_rt, bool no_ds, bool draw_sprite_tex)
{
	struct gs_state* const gs        = &r->gs;
	const gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	const u32 vm_bytes               = gs->m_mem.lm.m_vm_bytes;
	const int bw                     = GSConfig.UserHacks_CPUSpriteRenderBW;
	const int level                  = GSConfig.UserHacks_CPUSpriteRenderLevel;

	if (vm_bytes == 2u * VM_SIZE)
		return GSConfig.RR5DisplayWidth && gs_renderer_hw_is_low_bank_sprite_data(r);

	/* master enable */
	if (bw == 0)
		return false;

	/* never with a depth buffer, and textured sprites only */
	if (no_rt || !no_ds || (level == 0 && !draw_sprite_tex))
		return false;

	/* the size threshold (Spider-Man 2 draws 32 pages wide) */
	if (cc->FRAME.FBW > (u32)bw && cc->FRAME.FBW != 32)
		return false;

	/* no mipmapping, no blending */
	if (level < 2)
	{
		const gs_draw_query q = gs_state_draw_query(gs);
		if ((gs->m_mipmap && gs_draw_is_mipmap_draw(&q)) || !gs_draw_is_opaque(&q))
			return false;
	}

	/* not something drawn to (a texture shuffle, say) */
	if (gs->PRIM->TME)
	{
		gs_tc_target* const src_target = gs_tc_target_with_shared_bits(g_tc->lists, cc->TEX0.TBP0, cc->TEX0.PSM);
		if (src_target)
		{
			/* the EE's writes over the area read: the CPU may */
			if (src_target->m_dirty.count != 0)
			{
				const gs_tex_minmax tmm = hwd_texture_min_max(r);
				const gs_recti* const tr = &tmm.coverage;
				const u32 start_bp = gs_psm_start_block_for_memory(cc->TEX0.TBP0, cc->TEX0.TBW, cc->TEX0.PSM, tr->x, tr->y, vm_bytes);
				const u32 end_bp   = gs_psm_end_block_for_memory(cc->TEX0.TBP0, cc->TEX0.TBW, cc->TEX0.PSM, tr->z, tr->w, vm_bytes);
				size_t k;

				for (k = 0; k < src_target->m_dirty.count; k++)
				{
					const gs_vec4i dv = gs_dirty_rect_get(&src_target->m_dirty.items[k], src_target->m_TEX0.PSM, false);
					gs_recti d;
					u32 dirty_start_bp, dirty_end_bp;
					memcpy(&d, &dv, sizeof(d));
					dirty_start_bp = gs_psm_start_block_for_memory(src_target->m_base_block, src_target->m_TEX0.TBW,
						src_target->m_TEX0.PSM, d.x, d.y, vm_bytes);
					dirty_end_bp = gs_psm_end_block_for_memory(src_target->m_base_block, src_target->m_TEX0.TBW,
						src_target->m_TEX0.PSM, d.z, d.w, vm_bytes);

					if (start_bp < dirty_end_bp && end_bp > dirty_start_bp)
					{
						if (dirty_start_bp <= start_bp && dirty_end_bp >= end_bp)
							return true;
						else if (gs_util_has_same_swizzle_bits(cc->TEX0.PSM, src_target->m_TEX0.PSM)
							|| gs->m_primitive_covers_without_gaps == GS_GAPS_FULL_COVER)
							return false;
					}
				}
			}
			/* A target to sample from only in formats that read sense from
			 * it: the dirty check alone is not enough, targets from older
			 * frames being too large. */
			return !gs_util_has_same_swizzle_bits(cc->TEX0.PSM, src_target->m_TEX0.PSM)
				&& (!src_target->m_32_bits_fmt || gs_psm[cc->TEX0.PSM].bpp != 16);
		}
	}

	if (gs->PRIM->ABE && (gs->m_vt.m_eq.value & HWD_EQ_RGBA) == HWD_EQ_RGBA
		&& !hwd_alpha_is_opaque(&gs->m_context->ALPHA, gs_hw_alpha_min_max(r)->min, gs_hw_alpha_min_max(r)->max))
		return !gs_tc_target_with_shared_bits(g_tc->lists, gs_frame_block_for_memory(&cc->FRAME, vm_bytes), cc->FRAME.PSM);

	/* the software primitive path may */
	return true;
}

bool gs_hw_oi_blit_fmv(gs_renderer_hw* r, gs_tc_target* rt_in, gs_tc_source* tex, const int r_draw[4])
{
	struct gs_state* const gs        = &r->gs;
	const gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	gs_device* const dev             = g_gs_device_c;
	int tw, th, offset, r_texture[4], read_rect[4];
	gs_texture* rt;

	if (!(r_draw[3] > 1024 && gs->m_vt.m_primclass == GS_SPRITE_CLASS && gs->m_vertex.next == 2 && gs->m_process_texture
			&& !gs->PRIM->ABE && tex && !tex->m_target && cc->TEX0.TBW > 0))
		return true; /* nothing to see: keep going */

	/* The draw is past the RT, where the texture is: rather than the
	 * upscaling mess, the top of the texture (a whole frame) blitted to
	 * its bottom (half a frame), under the RT's two half frames. */
	tw = 1 << cc->TEX0.TW;
	th = 1 << cc->TEX0.TH;

	/* the bottom of the texture */
	offset = (int)(((u32)cc->TEX0.TBP0 - gs_frame_block_for_memory(&cc->FRAME, gs->m_mem.lm.m_vm_bytes)) / (u32)cc->TEX0.TBW);
	r_texture[0] = r_draw[0];
	r_texture[1] = r_draw[1] - offset;
	r_texture[2] = r_draw[2];
	r_texture[3] = r_draw[3] - offset;

	rt = gs_device_create_render_target(dev, tw, th, GS_TEX_COLOR, true);
	if (rt)
	{
		/* the top of the texture, to the bottom, half a pixel in: the
		 * draw's pixels are their top left, a texel read its centre */
		const gs_rectf* const tn = HWD_V4F(gs->m_vt.m_min.t);
		const gs_rectf* const tx = HWD_V4F(gs->m_vt.m_max.t);
		gs_rectf sRect, dRect;
		gs_recti r_full;
		sRect.x  = tn->x / tw;
		sRect.y  = tn->y / th;
		sRect.z  = tx->x / tw;
		sRect.w  = tx->y / th;
		dRect.x  = (float)r_texture[0] + 0.5f;
		dRect.y  = (float)r_texture[1] + 0.5f;
		dRect.z  = (float)r_texture[2] + 0.5f;
		dRect.w  = (float)r_texture[3] + 0.5f;
		r_full.x = 0;
		r_full.y = 0;
		r_full.z = tw;
		r_full.w = th;

		dev->m_ops->copy_rect(dev, (gs_texture*)tex->m_texture, rt, &r_full, 0, 0);
		dev->m_ops->stretch_rect(dev, (gs_texture*)tex->m_texture, &sRect, rt, &dRect, GS_SHADER_CONVERT_COPY,
			(gs->m_vt.m_filter.value & HWD_FILTER_LINEAR) != 0);
		dev->m_ops->copy_rect(dev, rt, (gs_texture*)tex->m_texture, &r_full, 0, 0);
		gs_device_recycle(dev, rt);
	}

	/* The texture back into GS memory; it is uploaded again later. */
	{
		const gs_texture* const t = (const gs_texture*)tex->m_texture;
		read_rect[0] = pcsx2_min_i(pcsx2_max_i(r_texture[0], 0), t->m_size.x);
		read_rect[1] = pcsx2_min_i(pcsx2_max_i(r_texture[1], 0), t->m_size.y);
		read_rect[2] = pcsx2_min_i(pcsx2_max_i(r_texture[2], 0), t->m_size.x);
		read_rect[3] = pcsx2_min_i(pcsx2_max_i(r_texture[3], 0), t->m_size.y);
	}
	gs_tc_read_source(gs_tc_rb_of(g_tc), tex, read_rect);
	gs_tc_drop_sub_targets(g_tc, rt_in);

	return false; /* the draw is skipped */
}

/* As PrimitiveCoversWithoutGaps, by the texture coordinates */
bool gs_hw_texture_covers_without_gaps_not_equal(const gs_renderer_hw* r)
{
	const struct gs_state* const gs = &r->gs;
	const union gs_vertex* const v  = gs->m_vertex.buff;
	const gs_recti* const mr        = HWD_RECT(gs->m_r);
	int first_dpY, first_dpX, first_dtV, first_dtU;
	u32 i;

	if (gs->m_vt.m_primclass != GS_SPRITE_CLASS)
		return false;

	/* one sprite */
	if (gs->m_index.tail == 2)
		return true;

	first_dpY = v[1].f.XYZ.Y - v[0].f.XYZ.Y;
	first_dpX = v[1].f.XYZ.X - v[0].f.XYZ.X;
	first_dtV = v[1].f.V - v[0].f.V;
	first_dtU = v[1].f.U - v[0].f.U;

	/* a row of them: the heights the same, each picking up where the last
	 * left off */
	if ((first_dpX >> 4) == mr->z)
	{
		for (i = 2; i < gs->m_vertex.next; i += 2)
		{
			const int last_tV      = v[i - 1].f.V;
			const int dtV          = v[i + 1].f.V - v[i].f.V;
			const u32 last_tV_diff = (u32)abs((int)v[i].f.XYZ.Y - last_tV);
			if (abs(dtV - first_dtV) >= 16 || last_tV_diff >= 16 || last_tV_diff == 0)
				return false;
		}
		return true;
	}

	/* a column of them */
	if ((first_dpY >> 4) == mr->w)
	{
		for (i = 2; i < gs->m_vertex.next; i += 2)
		{
			const int last_tU      = v[i - 1].f.U;
			const int this_start_U = v[i].f.U;
			const int last_start_U = v[i - 2].f.U;
			const int dtU          = v[i + 1].f.U - v[i].f.U;

			if (this_start_U < last_start_U)
			{
				if (abs(dtU - last_start_U) >= 16 || abs(this_start_U) >= 16)
					return false;
			}
			else
			{
				const u32 last_tU_diff = (u32)abs(this_start_U - last_tU);
				if (abs(dtU - first_dtU) >= 16 || last_tU_diff >= 16 || last_tU_diff == 0)
					return false;
			}
		}
		return true;
	}

	return false;
}

int gs_hw_is_scaling_draw(gs_renderer_hw* r, const gs_tc_source* src, bool no_gaps)
{
	struct gs_state* const gs        = &r->gs;
	const gs_hw_cached_ctx* const cc = &r->hw.m_cached_ctx;
	const gs_rectf* const pn         = HWD_V4F(gs->m_vt.m_min.p);
	const gs_rectf* const px         = HWD_V4F(gs->m_vt.m_max.p);
	const gs_rectf* const tn         = HWD_V4F(gs->m_vt.m_min.t);
	const gs_rectf* const tx         = HWD_V4F(gs->m_vt.m_max.t);
	const u32 frame_bp               = gs_frame_block_for_memory(&cc->FRAME, gs->m_mem.lm.m_vm_bytes);
	gs_point draw_size, tex_size, tex_size_half;
	const gs_drawing_context* next_ctx;
	bool next_tex0_is_draw, is_downscale, possible_downscale, is_upscale, no_gaps_or_single_sprite, dst_discarded;

	if (GSConfig.UserHacks_NativeScaling == GS_NATIVE_SCALING_OFF)
		return 0;

	draw_size.x = gs_f2i(px->x - pn->x);
	draw_size.y = gs_f2i(px->y - pn->y);
	/* A perspective texel span can pass what an int holds: saturated, so
	 * every host takes it as the same very large size. */
	tex_size.x = f32_to_s32_sat(tx->x - tn->x);
	tex_size.y = f32_to_s32_sat(tx->y - tn->y);

	/* Single texel draws (Manhunt, Syphon Filter) are not, nor are draws
	 * not from a target. */
	if (tex_size.x == 0 || tex_size.y == 0 || draw_size.x == 0 || draw_size.y == 0 || !(src && src->m_from_target))
		return 0;

	if (src->m_from_target->m_downscaled && abs(draw_size.x - tex_size.x) <= 1 && abs(draw_size.y - tex_size.y) <= 1)
		return -1;

	next_ctx          = &gs->m_env.CTXT[gs->m_env.PRIM.CTXT];
	next_tex0_is_draw = gs->m_env.PRIM.TME && next_ctx->TEX0.TBP0 == frame_bp && next_ctx->TEX1.MMAG == 1;
	if (!gs->PRIM->TME || (gs->m_context->TEX1.MMAG != 1 && !next_tex0_is_draw) || gs->m_vt.m_primclass < GS_TRIANGLE_CLASS
		|| frame_bp == cc->TEX0.TBP0)
		return 0;
	{
		const gs_draw_query q = gs_state_draw_query(gs);
		if (gs_draw_is_mipmap_draw(&q) || gs_psm[cc->TEX0.PSM].trbpp <= 8)
			return 0;
	}

	/* Usually by 2, but some by more (Monster House, 512x448 to 128x128) */
	is_downscale = cc->TEX0.TBW >= cc->FRAME.FBW && draw_size.x <= (tex_size.x * 0.75f) && draw_size.y <= (tex_size.y * 0.75f);
	/* Most of the texture, not a stencil of a part of it; downscales not
	 * bilinear only of most of the target (shadows misdetected in Naruto,
	 * Transformers) */
	{
		const gs_tc_target* const from = src->m_from_target;
		const gs_recti* const valid    = (const gs_recti*)(const void*)&from->m_valid;
		int region[2];
		/* (the region's size, per axis it crops) */
		if (gs_tc_region_has_x(src->m_region))
		{
			gs_tc_region_size(src->m_region, src->m_unscaled_size.x, src->m_unscaled_size.y, region);
			tex_size_half.x = region[0] / 2;
		}
		else
			tex_size_half.x = (valid->z - valid->x) / 2;
		if (gs_tc_region_has_y(src->m_region))
		{
			gs_tc_region_size(src->m_region, src->m_unscaled_size.x, src->m_unscaled_size.y, region);
			tex_size_half.y = region[1] / 2;
		}
		else
			tex_size_half.y = (valid->w - valid->y) / 2;
	}
	possible_downscale = gs->m_context->TEX1.MMAG == 1 || src->m_from_target->m_downscaled || tex_size.x >= tex_size_half.x
		|| tex_size.y >= tex_size_half.y;

	if (is_downscale && (draw_size.x >= gs_pcrtc_resolution(&gs->PCRTCDisplays).x || !possible_downscale))
		return 0;

	/* (the Y arm is not gated on TBW <= FBW, as the expression always
	 * was: changing it would change native scaling in unknown games) */
	is_upscale = (cc->TEX0.TBW <= cc->FRAME.FBW && (draw_size.x / tex_size.x) >= 4) || ((draw_size.y / tex_size.y) >= 4);
	/* DMC blits in strips with the scissor kept in pages: not quite full
	 * coverage, but enough */
	if (is_downscale || is_upscale)
	{
		if (no_gaps)
			no_gaps_or_single_sprite = true;
		else if (gs->m_vt.m_primclass == GS_SPRITE_CLASS)
		{
			const gs_draw_query q = gs_state_draw_query(gs);
			no_gaps_or_single_sprite = gs_draw_sprites_without_gaps(&q);
		}
		else
			no_gaps_or_single_sprite = false;
	}
	else
		no_gaps_or_single_sprite = false;

	dst_discarded = gs_hw_is_discarding_dst_rgb(r) || gs_hw_is_discarding_dst_alpha(r);
	if (no_gaps_or_single_sprite
		&& ((is_upscale && !gs_alpha_is_opaque(&gs->m_context->ALPHA))
			|| (is_downscale
				&& (dst_discarded || (gs->PRIM->ABE && gs->m_context->ALPHA.C == 2 && gs->m_context->ALPHA.FIX == 255)))))
		return is_upscale ? 2 : 1;

	return 0;
}
