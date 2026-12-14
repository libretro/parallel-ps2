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

/* The start of a draw (the first part of GSRendererHW::Draw, as it was in
 * C++): the context's registers taken to be changed freely, RR5's native
 * depth view, the draws dropped early (a bad frame, a repeated channel
 * shuffle, DATE on 24 bits, nothing written), the alpha test made a no-op
 * where it can be, which buffers are written, the colour clip target of
 * an earlier frame resolved, the draws the CPU takes, and the draw's
 * rect. tests/gshwdrawbegin holds this to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCCreate.h"
#include "GSTCLookup.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureBase.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"
#include "../../../../patch_manager/ridge_racer_v/render.h"

/* GSTextureCache::LookupTarget's arguments, its defaults where unsaid */
static void hwdb_lookup_args(gs_tc_lookup_args* a, GIFRegTEX0 TEX0, int w, int h, float scale, int type)
{
	memset(a, 0, sizeof(*a));
	a->TEX0           = TEX0;
	a->base_block     = TEX0.TBP0;
	a->vm_bytes       = g_tc->host.mem->m_vm_bytes;
	a->size[0]        = w;
	a->size[1]        = h;
	a->scale          = scale;
	a->type           = type;
	a->used           = true;
	a->preload        = GSConfig.PreloadFrameWithGSData;
	a->preserve_rgb   = true;
	a->preserve_alpha = true;
}

/* The Z24 view at page 140 RR5's auxiliary menus read, of the full
 * height depth, refreshed when that depth has been drawn since */
static void hwdb_rr5_native_depth(gs_renderer_hw* r)
{
	gs_device* const dev = g_gs_device_c;
	const u32 full_bp = (512u + 2u * rr5_render_pages(GSConfig.RR5DisplayWidth)) * 32u;
	gs_tc_target* const full = gs_tc_find_depth_target(g_tc->lists[1], full_bp);
	gs_tc_target* const colour = gs_tc_get_exact_target(&g_tc->dst[GS_TC_RENDER_TARGET], full_bp,
		GSConfig.RR5DisplayWidth == 720 ? 12 : 10, full_bp);

	if (full && colour && colour->m_last_draw > full->m_last_draw)
	{
		gs_texture* const ft = (gs_texture*)full->m_texture;
		gs_rectf sr, dr;
		sr.x = 0.0f;
		sr.y = 0.0f;
		sr.z = 1.0f;
		sr.w = 1.0f;
		dr.x = 0.0f;
		dr.y = 0.0f;
		dr.z = (float)ft->m_size.x;
		dr.w = (float)ft->m_size.y;
		dev->m_ops->stretch_rect(dev, (gs_texture*)colour->m_texture, &sr, ft, &dr, GS_SHADER_CONVERT_RGBA8_TO_FLOAT32, false);
		full->m_last_draw = colour->m_last_draw;
	}
	if (full && full->m_texture && (u64)(s64)full->m_last_draw != r->hw.m_rr5_native_depth_draw)
	{
		GIFRegTEX0 native;
		gs_tc_lookup_args a;
		gs_tc_target* dst;
		native.U64 = 0;
		native.TBP0 = 140u * 32u;
		native.TBW = 10;
		native.PSM = PSMZ24;
		hwdb_lookup_args(&a, native, 640, 224, 1.0f, GS_TC_DEPTH_STENCIL);
		dst = gs_tc_find_target(gs_tc_lookup_env_of(g_tc), &a);
		if (!dst)
		{
			static const int sz[2] = {640, 224};
			static const int no_rect[4] = {0, 0, 0, 0};
			dst = (g_tc->host.mem->m_vm_bytes == 2u * VM_SIZE)
				? gs_tc_new_target_at(gs_tc_create_env_of(g_tc), native, sz, sz, 1.0f, GS_TC_DEPTH_STENCIL, true, 0, false, false,
					true, no_rect, NULL, native.TBP0, g_tc->host.mem->m_vm_bytes)
				: gs_tc_new_target(gs_tc_create_env_of(g_tc), native, sz, sz, 1.0f, GS_TC_DEPTH_STENCIL, true, 0, false, false,
					true, no_rect, NULL);
		}
		if (dst)
		{
			static const int valid[4] = {0, 0, 640, 224};
			gs_texture* const ft = (gs_texture*)full->m_texture;
			const float scale = full->m_scale;
			gs_rectf sr, dr;
			sr.x = 0.0f;
			sr.y = 0.0f;
			sr.z = (float)GSConfig.RR5DisplayWidth * scale / (float)ft->m_size.x;
			sr.w = 480.0f * scale / (float)ft->m_size.y;
			dr.x = 0.0f;
			dr.y = 0.0f;
			dr.z = 640.0f;
			dr.w = 224.0f;
			dev->m_ops->stretch_rect(dev, ft, &sr, (gs_texture*)dst->m_texture, &dr,
				GSConfig.RR5DisplayMode == 2 ? GS_SHADER_CONVERT_RR5_DEPTH_TO_NATIVE : GS_SHADER_CONVERT_DEPTH_COPY, false);
			gs_tc_target_update_validity(dst, valid, true);
			r->hw.m_rr5_native_depth_draw = (u64)(s64)full->m_last_draw;
		}
	}
}

/* The colour clip target an earlier draw left, resolved into the target
 * it was for when this draw is to another frame, or reads that one */
static void hwdb_resolve_colclip(gs_renderer_hw* r, u32 fm)
{
	gs_device* const dev = g_gs_device_c;
	const gs_hw_draw_config* const conf = &r->hw.m_conf;
	GIFRegTEX0 FRAME;
	gs_tc_lookup_args a;
	gs_tc_target* old_rt;

	FRAME.U64  = 0;
	FRAME.TBP0 = conf->colclip_frame.FBP << 5;
	FRAME.TBW  = conf->colclip_frame.FBW;
	FRAME.PSM  = conf->colclip_frame.PSM;
	hwdb_lookup_args(&a, FRAME, 1, 1, gs_renderer_hw_texture_scale_factor(r), GS_TC_RENDER_TARGET);
	a.fbmask       = fm;
	a.preload      = false;
	a.draw_rect[2] = 1;
	a.draw_rect[3] = 1;
	a.is_shuffle   = true;
	old_rt = gs_tc_find_target(gs_tc_lookup_env_of(g_tc), &a);

	if (old_rt)
	{
		gs_texture* const colclip = dev->m_colclip_rt;
		const int* const u = (const int*)(const void*)&conf->colclip_update_area;
		gs_rectf sr, dr;
		dr.x = (float)u[0];
		dr.y = (float)u[1];
		dr.z = (float)u[2];
		dr.w = (float)u[3];
		sr.x = dr.x / (float)colclip->m_size.x;
		sr.y = dr.y / (float)colclip->m_size.y;
		sr.z = dr.z / (float)colclip->m_size.x;
		sr.w = dr.w / (float)colclip->m_size.y;
		dev->m_ops->stretch_rect(dev, colclip, &sr, (gs_texture*)old_rt->m_texture, &dr, GS_SHADER_CONVERT_COLCLIP_RESOLVE, false);

		gs_device_recycle(dev, colclip);

		dev->m_colclip_rt = NULL;
	}
}

bool gs_hw_draw_begin(gs_renderer_hw* r, gs_hw_draw_start* d)
{
	struct gs_state* const gs                 = &r->gs;
	gs_hw_state* const h                      = &r->hw;
	gs_hw_cached_ctx* const cc                = &h->m_cached_ctx;
	const gs_drawing_context* const context   = gs->m_context;
	const GSDrawingEnvironment* const env     = gs->m_draw_env;
	const u32 vm_bytes                        = gs->m_mem.lm.m_vm_bytes;
	u32 fm, zm, fm_mask;
	bool no_rt, no_ds, all_depth_tests_pass, draw_sprite_tex;

	/* the registers, taken to be changed freely */
	cc->TEX0  = context->TEX0;
	cc->CLAMP = context->CLAMP;
	cc->TEST  = context->TEST;
	cc->FRAME = context->FRAME;
	cc->ZBUF  = context->ZBUF;

	gs_hw_restore_scissor(r);

	/* RR5's auxiliary menus keep the native Z24 view of the full height
	 * depth */
	if (GSConfig.RR5DisplayWidth)
	{
		const u32 page = gs_frame_page_for_memory(&cc->FRAME, vm_bytes);
		if (page < 512 && page != 0 && page != 70 && page != 140 && gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes) == 140u * 32u)
			hwdb_rr5_native_depth(r);
	}

	if (gs_renderer_hw_is_bad_frame(r))
		return false;

	/* Channel shuffles repeat many draws: out early where it can be */
	if (gs->m_channel_shuffle && !h->m_channel_shuffle_partial)
	{
		/* NFSU2's shuffles blend the alpha down over time, changing FBMSK
		 * as they go; Tomb Raider: Underworld's put R, G and B in separate
		 * palettes: both told apart by these */
		const u32 fb = gs_frame_block_for_memory(&context->FRAME, vm_bytes);
		const bool same_shuffle = gs_hw_is_possible_channel_shuffle(r)
			&& gs_hw_is_channel_shuffle_identity(r, !h->m_channel_shuffle_page_copy)
			&& h->m_last_channel_shuffle_fbmsk == context->FRAME.FBMSK && h->m_last_channel_shuffle_fbp <= fb
			&& h->m_last_channel_shuffle_end_block > fb;

		/* A repeat only where it lands on what was drawn already: the
		 * rest of a page, or a later page, is drawn as it comes (the
		 * game's two passes over a page cover different rows of it) */
		if (same_shuffle && gs_hw_channel_shuffle_covered(r))
			return false;
		if (!same_shuffle)
			memset(&h->m_channel_shuffle_written, 0, sizeof(h->m_channel_shuffle_written));
		gs->m_channel_shuffle = false;
	}
	else
		memset(&h->m_channel_shuffle_written, 0, sizeof(h->m_channel_shuffle_written));

	/* DATE on 24 bits: on a PS2 nothing passes, the draw is ignored */
	if ((cc->FRAME.PSM & 0xF) == PSMCT24 && context->TEST.DATE)
		return false;

	/* first, so the masks are known: the alpha test skipped where it can be */
	fm = cc->FRAME.FBMSK;
	zm = (cc->ZBUF.ZMSK || cc->TEST.ZTE == 0
			 || (cc->TEST.ATE && cc->TEST.ATST == ZTST_NEVER && cc->TEST.AFAIL != AFAIL_ZB_ONLY))
		? 0xffffffffu : 0;
	fm_mask = gs_psm[cc->FRAME.PSM].fmsk;

	/* (the palette, which the alpha test below needs) */
	if (gs->PRIM->TME && gs_psm[cc->TEX0.PSM].pal > 0)
	{
		gs_clut* const clut = GS_STATE_CLUT(gs);
		gs_clut_read32_gpu(clut, &cc->TEX0, &env->TEXA);
		if (clut->gpu_current)
		{
			const gs_draw_query q = gs_state_draw_query(gs);
			gs_draw_calc_alpha_min_max(&q, 0, 255);
		}
	}

	/* the alpha test as a no-op where it is one */
	{
		const gs_draw_query q = gs_state_draw_query(gs);
		cc->TEST.ATE = cc->TEST.ATE && !gs_draw_try_alpha_test(&q, &fm, &zm);
	}

	/* Alpha is 1.0 with ABE off and AA1 on: the test always fails, or
	 * always passes and goes */
	{
		const gs_draw_query q = gs_state_draw_query(gs);
		if (gs_draw_is_coverage_alpha(&q) && cc->TEST.ATE && cc->TEST.ATST > 1)
		{
			const float aref = (float)cc->TEST.AREF;
			const u32 old_ATST = cc->TEST.ATST;
			cc->TEST.ATST = 0;

			switch (old_ATST)
			{
				case ATST_LESS:
					if (128.0f < aref)
						cc->TEST.ATE = false;
					break;
				case ATST_LEQUAL:
					if (128.0f <= aref)
						cc->TEST.ATE = false;
					break;
				case ATST_EQUAL:
					if (128.0f == aref)
						cc->TEST.ATE = false;
					break;
				case ATST_GEQUAL:
					if (128.0f >= aref)
						cc->TEST.ATE = false;
					break;
				case ATST_GREATER:
					if (128.0f > aref)
						cc->TEST.ATE = false;
					break;
				case ATST_NOTEQUAL:
					if (128.0f != aref)
						cc->TEST.ATE = false;
					break;
				default:
					break;
			}
		}
	}

	cc->FRAME.FBMSK = fm;
	cc->ZBUF.ZMSK = zm != 0;

	/* Before anything the draw does to its depth buffer, the clears on the
	 * CPU included: which frame buffer it holds the depth of now */
	if (gs->m_present.vr_active)
	{
		if (zm == 0)
			gs_hw_vr_depth_drawn(r, gs_frame_block_for_memory(&cc->FRAME, vm_bytes), gs_zbuf_block_for_memory(&cc->ZBUF, vm_bytes),
				cc->ZBUF.PSM);
		if ((fm & fm_mask) != fm_mask)
			gs_hw_vr_color_drawn(r, gs_frame_block_for_memory(&cc->FRAME, vm_bytes));
	}

	/* The depth and the frame at one place are allowed with one of them
	 * off, or the same value written to both (GoW's Cd blend on 24 bits,
	 * Superman's (0,0,0,0) and 0, 50 Cent's (0,0,0,128) and 0 on Z24; FF
	 * DoC's ZTE = 0) */
	no_rt = !gs_hw_is_rt_written(r) && !cc->TEST.DATE;
	all_depth_tests_pass = gs_hw_is_depth_always_passing(r);
	no_ds = (zm != 0 && all_depth_tests_pass) || (no_rt && zm != 0); /* (no colour or Z written) */

	/* no Z test without a Z buffer */
	if (no_ds || all_depth_tests_pass)
		cc->TEST.ZTST = ZTST_ALWAYS;

	if (no_rt && no_ds)
		return false;

	/* A flush of degenerate triangles (Pac-Man World Rally) leaves the next
	 * draw unknown: on that draw, whether the frame changed or became
	 * recursive */
	if (!no_rt && g_gs_device_c->m_colclip_rt
		&& (h->m_conf.colclip_frame.FBP != cc->FRAME.FBP || (h->m_conf.colclip_frame.FBP << 5) == cc->TEX0.TBP0))
		hwdb_resolve_colclip(r, fm);

	draw_sprite_tex = gs->PRIM->TME && gs->m_vt.m_primclass == GS_SPRITE_CLASS;

	/* the CPU's sprites, early, before targets are made for nothing */
	if (gs_hw_can_use_sw_prim_render(r, no_rt, no_ds, draw_sprite_tex) && h->SwPrimRender(r, true, true))
		return false;

	/* The GS fills neither the right nor the bottom edge, and a pixel is
	 * shaded when the vertex crosses its centre: the range is floor(x +
	 * 0.5), but for an empty one, one pixel a line drawn all the same.
	 *
	 *   position range | draw range | size
	 *   -0.5, 0.0      | 0-0        | 1
	 *   -0.5, 0.5      | 0-0        | 1
	 *    0,   1        | 0-0        | 1
	 *    0,   1.5      | 0-1        | 2
	 *    0.5, 1.5      | 1-1        | 1
	 *    0.5, 1.75     | 1-1        | 1
	 *    0.5, 2.25     | 1-1        | 1
	 *    0.5, 2.5      | 1-2        | 2
	 *
	 * A point fills the pixel it rounds to, so the range of points ends one
	 * past the last of them, however many there are. */
	{
		const gs_rectf* const mn = (const gs_rectf*)(const void*)&gs->m_vt.m_min.p;
		const gs_rectf* const mx = (const gs_rectf*)(const void*)&gs->m_vt.m_max.p;
		int* const rr = (int*)(void*)&gs->m_r;
		const int* const sc = (const int*)(const void*)&context->scissor.in;
		rr[0] = gs_f2i(mn->x + 0.5f);
		rr[1] = gs_f2i(mn->y + 0.5f);
		rr[2] = gs_f2i(mx->x + 0.5f);
		rr[3] = gs_f2i(mx->y + 0.5f);
		if (gs->m_vt.m_primclass == GS_POINT_CLASS)
		{
			rr[2] += 1;
			rr[3] += 1;
		}
		else
		{
			rr[2] += rr[0] == rr[2];
			rr[3] += rr[1] == rr[3];
		}
		h->m_sprite_edges_snapped = false;
		h->m_field_rows = false;
		memcpy(&gs->m_r_no_scissor, rr, 4 * sizeof(int));
		rr[0] = rr[0] > sc[0] ? rr[0] : sc[0];
		rr[0] = rr[0] < sc[2] ? rr[0] : sc[2];
		rr[1] = rr[1] > sc[1] ? rr[1] : sc[1];
		rr[1] = rr[1] < sc[3] ? rr[1] : sc[3];
		rr[2] = rr[2] > sc[0] ? rr[2] : sc[0];
		rr[2] = rr[2] < sc[2] ? rr[2] : sc[2];
		rr[3] = rr[3] > sc[1] ? rr[3] : sc[1];
		rr[3] = rr[3] < sc[3] ? rr[3] : sc[3];

		/* too small: no draw */
		if (!(rr[0] < rr[2] && rr[1] < rr[3]))
			return false;
	}

	d->draw_fm                   = fm;
	d->draw_zm                   = zm;
	d->draw_fm_mask              = fm_mask;
	d->draw_no_rt                = no_rt;
	d->draw_no_ds                = no_ds;
	d->draw_all_depth_tests_pass = all_depth_tests_pass;
	d->draw_sprite_tex           = draw_sprite_tex;
	return true;
}
