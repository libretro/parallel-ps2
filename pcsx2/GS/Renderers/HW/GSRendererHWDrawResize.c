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

/* A draw's targets brought up to it (the sixth part of GSRendererHW::Draw,
 * as it was in C++): a striped full-screen blit made one sprite, the
 * targets' TEX0 updated, the channels written noted, and the targets
 * resized to the draw, an old target next to a grown one copied in for
 * double buffering. tests/gshwdrawresize holds this to that C++. */

#include "common/Pcsx2Defs.h"

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCRelayout.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "GSTCTargets.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureBase.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"

static int hwdr_max(int a, int b) { return a > b ? a : b; }
static int hwdr_clamp(int v, int lo, int hi) { v = v > lo ? v : lo; return v < hi ? v : hi; }
static int hwdr_abs(int a) { return a < 0 ? -a : a; }
static bool hwdr_rempty(const int r[4]) { return !(r[0] < r[2] && r[1] < r[3]); }
static int hwdr_height(const gs_tc_target* t) { return ((const gs_texture*)t->m_texture)->m_size.y; }
static int hwdr_width(const gs_tc_target* t) { return ((const gs_texture*)t->m_texture)->m_size.x; }

/* A striped blit covering the whole framebuffer, of one colour, made one
 * sprite from the first vertex to the last: no upscaling seams */
static void hwdr_merge_sprites(struct gs_state* gs)
{
	const int* const mr = (const int*)(const void*)&gs->m_r;
	const gs_point fb   = gs_pcrtc_framebuffer_size(&gs->PCRTCDisplays, -1);
	union gs_vertex* v;
	u32 last;

	if (hwdr_abs(fb.x - (mr[2] - mr[0])) > 1 || hwdr_abs(fb.y - (mr[3] - mr[1])) > 1)
		return;

	v    = gs->m_vertex.buff;
	last = gs->m_index.tail - 1;

	v[0].f.XYZ.Z = v[1].f.XYZ.Z;
	v[0].f.RGBAQ = v[1].f.RGBAQ;
	v[0].f.FOG   = v[1].f.FOG;
	gs->m_vt.m_eq.value |= GS_VT_EQ_RGBA | GS_VT_EQ_Z | GS_VT_EQ_F;

	v[1].f.XYZ.X = v[last].f.XYZ.X;
	v[1].f.XYZ.Y = v[last].f.XYZ.Y;

	if (gs->PRIM->FST)
	{
		v[1].f.U = v[last].f.U;
		v[1].f.V = v[last].f.V;
	}
	else
	{
		v[1].f.ST.S    = v[last].f.ST.S;
		v[1].f.ST.T    = v[last].f.ST.T;
		v[1].f.RGBAQ.Q = v[last].f.RGBAQ.Q;
	}

	gs->m_vertex.head = gs->m_vertex.tail = gs->m_vertex.next = 2;
	gs->m_index.tail = 2;
}

/* The deferred update of the targets' TEX0: not on a shuffle or clear,
 * which may widen the buffer or change the format and break P8
 * conversion amongst others */
static void hwdr_update_tex0(gs_renderer_hw* r, const gs_hw_draw_start* d, gs_tc_target* rt, gs_tc_target* ds)
{
	struct gs_state* const gs  = &r->gs;
	gs_hw_state* const h       = &r->hw;
	gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	const bool mem_clear       = d->draw_mem_clear != 0;

	if (h->m_texture_shuffle_info.type == GS_HW_TS_NONE && !gs->m_channel_shuffle)
	{
		bool blending_cd;

		if (gs->m_vt.m_primclass == GS_SPRITE_CLASS && gs->m_primitive_covers_without_gaps == GS_GAPS_FULL_COVER
			&& gs->m_index.tail > 2 && (!gs->PRIM->TME || gs_hw_texture_covers_without_gaps_not_equal(r))
			&& (gs->m_vt.m_eq.value & GS_VT_EQ_RGBA) == GS_VT_EQ_RGBA)
			hwdr_merge_sprites(gs);

		blending_cd = gs->PRIM->ABE && !gs_alpha_is_opaque(&gs->m_context->ALPHA);
		if (rt && (!mem_clear || blending_cd || rt->m_TEX0.PSM != d->draw_FRAME_TEX0.PSM))
		{
			/* alpha could be a font, no longer valid at another width:
			 * not on a downsize copy or such, which Z's mask tells (Okami) */
			if (rt->m_TEX0.TBW != d->draw_FRAME_TEX0.TBW && !cc->ZBUF.ZMSK && (cc->FRAME.FBMSK & 0xFF000000u))
			{
				if (cc->FRAME.FBMSK & 0x0F000000u)
					rt->m_valid_alpha_low = false;
				if (cc->FRAME.FBMSK & 0xF0000000u)
					rt->m_valid_alpha_high = false;
			}
			rt->m_TEX0       = d->draw_FRAME_TEX0;
			rt->m_base_block = gs_frame_block_for_memory(&cc->FRAME, gs->m_mem.lm.m_vm_bytes);
		}

		if (ds && (!mem_clear || ds->m_TEX0.PSM != d->draw_ZBUF_TEX0.PSM || (rt && ds->m_TEX0.TBW != rt->m_TEX0.TBW)))
		{
			ds->m_TEX0       = d->draw_ZBUF_TEX0;
			ds->m_base_block = d->draw_physical_zbuf_bp;
		}
	}
	else if (h->m_texture_shuffle_info.type == GS_HW_TS_NONE)
	{
		/* a channel shuffle's format is right, and its width, from the
		 * source, too */
		if (rt)
		{
			bool update_fbw = false;
			if (gs->m_channel_shuffle && d->draw_src && d->draw_src->m_target)
			{
				if (!gs->PRIM->ABE)
					update_fbw = true;
				else
				{
					const gs_draw_query q = gs_state_draw_query(gs);
					update_fbw = gs_draw_is_opaque(&q) || gs_alpha_is_black(&gs->m_context->ALPHA);
				}
				update_fbw = update_fbw && !gs_hw_shuffle_keeps_layout(r);
			}
			rt->m_TEX0.TBW = update_fbw ? d->draw_FRAME_TEX0.TBW : (u32)hwdr_max(rt->m_TEX0.TBW, d->draw_FRAME_TEX0.TBW);
			rt->m_TEX0.PSM = d->draw_FRAME_TEX0.PSM;
		}
		if (ds)
		{
			ds->m_TEX0.TBW = (u32)hwdr_max(ds->m_TEX0.TBW, d->draw_ZBUF_TEX0.TBW);
			ds->m_TEX0.PSM = d->draw_ZBUF_TEX0.PSM;
		}
	}
}

/* An old target overlapping t's new height, its texture copied in below
 * old_height (double buffering): it, or NULL */
static gs_tc_target* hwdr_copy_old(gs_tc_target* t, int type, u32 psm, int old_height)
{
	gs_tc_target* const old = gs_tc_find_target_overlap(&g_tc->dst[type], t, psm);
	gs_recti rc;
	int ow, oh, tw, th;

	if (!old || old == t || !gs_util_has_shared_bits(old->m_TEX0.PSM, t->m_TEX0.PSM))
		return NULL;

	ow = hwdr_width(old);
	oh = hwdr_height(old);
	tw = hwdr_width(t);
	th = hwdr_height(t) - old_height;
	rc.x = 0;
	rc.y = 0;
	rc.z = ow > tw ? tw : ow;
	rc.w = oh > th ? th : oh;
	/* (its invalidation waits until after the draw, which may read it) */
	g_gs_device_c->m_ops->copy_rect(g_gs_device_c, (gs_texture*)old->m_texture, (gs_texture*)t->m_texture, &rc, 0,
		(u32)old_height);
	return old;
}

void gs_hw_draw_resize(gs_renderer_hw* r, gs_hw_draw_start* d)
{
	struct gs_state* const gs  = &r->gs;
	gs_hw_state* const h       = &r->hw;
	gs_hw_cached_ctx* const cc = &h->m_cached_ctx;
	gs_tc_target* const rt     = d->draw_rt;
	gs_tc_target* const ds     = d->draw_ds;
	const bool shuffle         = h->m_texture_shuffle_info.type != GS_HW_TS_NONE;
	const int* const mr        = (const int*)(const void*)&gs->m_r;
	const gs_point resolution  = gs_pcrtc_resolution(&gs->PCRTCDisplays);

	d->draw_can_update_size = d->draw_mem_clear == 0 && !shuffle && !gs->m_channel_shuffle;
	d->draw_old_rt          = NULL;
	d->draw_old_ds          = NULL;
	d->draw_resolution      = resolution;

	hwdr_update_tex0(r, d, rt, ds);

	/* the channels written */
	if (rt)
		gs_tc_target_update_valid_channels(rt, rt->m_TEX0.PSM, shuffle ? gs_hw_texture_shuffle_fbmsk(r) : d->draw_fm);
	if (ds)
		gs_tc_target_update_valid_channels(ds, d->draw_ZBUF_TEX0.PSM, d->draw_zm);

	/* a dated draw expands into black: rescaling it is pointless, and
	 * spoils the valid rects and end blocks */
	if (!(cc->TEST.DATE && cc->TEST.DATM))
	{
		gs_point new_size = d->draw_t_size;
		gs_tc_source* const src = d->draw_src;
		int new_w, new_h;

		/* a texture shuffle could make the target twice the size */
		if (src && shuffle && h->m_split_texture_shuffle_pages == 0)
		{
			const int* const sv = (const int*)(const void*)&src->m_valid_rect;
			if ((new_size.x > sv[2] && ((const float*)(const void*)&gs->m_vt.m_max.p)[0] == (float)new_size.x)
				|| (new_size.y > sv[3] && ((const float*)(const void*)&gs->m_vt.m_max.p)[1] == (float)new_size.y))
			{
				if (new_size.y <= sv[3] && rt->m_TEX0.TBW != cc->FRAME.FBW)
					new_size.x /= 2;
				else
					new_size.y /= 2;
			}
		}

		/* the targets' sizes still match */
		new_w = hwdr_max(new_size.x, hwdr_max(rt ? rt->m_unscaled_size.x : 0, ds ? ds->m_unscaled_size.x : 0));
		new_h = hwdr_max(new_size.y, hwdr_max(rt ? rt->m_unscaled_size.y : 0, ds ? ds->m_unscaled_size.y : 0));
		if (rt)
		{
			const u32 old_end_block = rt->m_end_block;
			const bool new_rect     = hwdr_rempty((const int*)(const void*)&rt->m_valid);
			const bool new_height   = new_h > rt->m_unscaled_size.y;
			const int old_height    = hwdr_height(rt);
			int update_rect[4];
			bool can_resize;

			gs_tc_target_resize_texture_ex(rt, new_w, new_h, true);

			if (!shuffle && !gs->m_channel_shuffle)
			{
				int unscaled[4];
				/* the height cache gave another size than the final one: a
				 * preload, maybe (Pirates - Legend of the Black Kat draws
				 * 416, Z is 448, the background preloaded) */
				if (hwdr_rempty((const int*)(const void*)&rt->m_drawn_since_read) && rt->m_dirty.count > 0 && new_height
					&& (d->draw_preserve_rt_color || d->draw_preserve_rt_alpha))
				{
					const int* const vr = (const int*)(const void*)&rt->m_valid;
					int dirty[4];
					RGBAMask mask;
					int size[2];
					mask._u32 = d->draw_preserve_rt_color ? 0x7u : 0u;
					mask.c.a |= d->draw_preserve_rt_alpha;
					dirty[0] = vr[0];
					dirty[1] = vr[3];
					dirty[2] = vr[2];
					dirty[3] = new_h;
					gs_tc_target_add_dirty(rt, dirty, rt->m_TEX0.PSM, rt->m_TEX0.TBW, mask);
					if (g_tc->host.mem->m_vm_bytes == 2u * VM_SIZE)
						gs_tc_target_size_at(&g_tc->heights, rt->m_base_block, rt->m_TEX0.TBW, rt->m_TEX0.PSM, 0, new_h, true, size);
					else
						gs_tc_target_size(&g_tc->heights, rt->m_base_block, rt->m_TEX0.TBW, rt->m_TEX0.PSM, 0, new_h, true, size);
				}

				unscaled[0] = 0;
				unscaled[1] = 0;
				unscaled[2] = rt->m_unscaled_size.x;
				unscaled[3] = rt->m_unscaled_size.y;
				gs_tc_target_resize_validity(rt, unscaled);
				gs_tc_target_resize_drawn(rt, unscaled);
			}

			/* (rintersect: each edge clamped into the target's size) */
			update_rect[0] = hwdr_clamp(mr[0], 0, new_size.x);
			update_rect[1] = hwdr_clamp(mr[1], 0, new_size.y);
			update_rect[2] = hwdr_clamp(mr[2], 0, new_size.x);
			update_rect[3] = hwdr_clamp(mr[3], 0, new_size.y);
			/* (no more than twice the display's height: double buffering) */
			can_resize = d->draw_can_update_size || (mr[3] <= resolution.y * 2 && !shuffle);
			gs_tc_target_update_validity(rt, update_rect, can_resize);
			gs_tc_target_update_drawn(rt, update_rect, can_resize);
			/* probably to double buffering: the old target next to it goes,
			 * or the PCRTC finds it in FMVs and flashes (Grandia Xtreme,
			 * Onimusha Warlord) */
			if (!new_rect && new_height && old_end_block != rt->m_end_block)
			{
				d->draw_old_rt = hwdr_copy_old(rt, GS_TC_RENDER_TARGET, cc->FRAME.PSM, old_height);
				if (d->draw_old_rt)
					d->draw_preserve_rt_color = true;
			}
		}
		if (ds)
		{
			const u32 old_end_block = ds->m_end_block;
			const bool new_rect     = hwdr_rempty((const int*)(const void*)&ds->m_valid);
			const bool new_height   = new_h > ds->m_unscaled_size.y;
			const int old_height    = hwdr_height(ds);
			const bool can_resize   = d->draw_can_update_size || mr[3] <= resolution.y * 2;

			gs_tc_target_resize_texture_ex(ds, new_w, new_h, true);

			if (!shuffle && !gs->m_channel_shuffle)
			{
				int unscaled[4];
				unscaled[0] = 0;
				unscaled[1] = 0;
				unscaled[2] = ds->m_unscaled_size.x;
				unscaled[3] = ds->m_unscaled_size.y;
				gs_tc_target_resize_validity(ds, unscaled);
				gs_tc_target_resize_drawn(ds, unscaled);
			}

			gs_tc_target_update_validity(ds, mr, can_resize);
			gs_tc_target_update_drawn(ds, mr, can_resize);

			if (!new_rect && new_height && old_end_block != ds->m_end_block)
			{
				d->draw_old_ds = hwdr_copy_old(ds, GS_TC_DEPTH_STENCIL, cc->ZBUF.PSM, old_height);
				if (d->draw_old_ds)
					d->draw_preserve_depth = true;
			}
		}
	}
	else
	{
		/* the sizes match all the same */
		const int new_w = hwdr_max(rt ? rt->m_unscaled_size.x : 0, ds ? ds->m_unscaled_size.x : 0);
		const int new_h = hwdr_max(rt ? rt->m_unscaled_size.y : 0, ds ? ds->m_unscaled_size.y : 0);
		if (rt)
			gs_tc_target_resize_texture_ex(rt, new_w, new_h, true);
		if (ds)
			gs_tc_target_resize_texture_ex(ds, new_w, new_h, true);
	}
}
