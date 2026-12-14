/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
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

/* The texture cache's surfaces, what is done to them on their own
 * (GSTCSurface.h). C89. */

/* A target's dirty rectangles: gs_tc_target_add_dirty, built once per
 * instruction set tier. Every rectangle it intersects or joins is a signed
 * 32-bit min and max, one instruction each from SSE4.1 and four on the
 * SSE2 the shared build has; the texture cache calls it for every write
 * to local memory a target overlaps, once per rectangle it already holds.
 * The shared name jumps through a pointer to the CPU's tier, picked on the
 * first call; a build without tiers defines it directly. */

#include <string.h>
#include "GSTCSurface.h"
#include "../../GSUtil.h"
#include "common/CpuFeatures.h"

#ifdef MULTI_ISA_UNSHARED_COMPILATION
#define GS_TC_ADD_DIRTY_NAME MULTI_ISA_NAME(gs_tc_target_add_dirty)
#else
#define GS_TC_ADD_DIRTY_NAME gs_tc_target_add_dirty
#endif

#ifdef MULTI_ISA_UNSHARED_COMPILATION
MULTI_ISA_PROTOS(void, gs_tc_target_add_dirty, (gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba));
#endif

static INLINE gs_vec4i tc_v(const int r[4]) { return gs_v4i_set4(r[0], r[1], r[2], r[3]); }

static INLINE void tc_store(gs_vec4i v, int r[4])
{
	union gs_v4i_view w;
	w.v = v;
	r[0] = w.rect.left;
	r[1] = w.rect.top;
	r[2] = w.rect.right;
	r[3] = w.rect.bottom;
}

static INLINE gs_vec4i* tc_valid(gs_tc_target* t) { return (gs_vec4i*)(void*)&t->m_valid; }
static INLINE gs_vec4i* tc_drawn(gs_tc_target* t) { return (gs_vec4i*)(void*)&t->m_drawn_since_read; }

void GS_TC_ADD_DIRTY_NAME(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba)
{
	gs_vec4i rect = tc_v(r);
	bool skipdirty = false;
	bool canskip = true;
	size_t n;

	if (gs_v4i_rempty(rect))
		return;

	n = t->m_dirty.count;
	while (n > 0)
	{
		const gs_dirty_rect* it = &t->m_dirty.items[--n];
		if (it->bw == bw && it->psm == psm && it->rgba._u32 == rgba._u32)
		{
			int nw[4], ex[4];
			bool top, bottom, left, right;

			if (gs_v4i_eq(gs_v4i_rintersect(it->r, rect), rect) && canskip)
			{
				skipdirty = true;
				break;
			}
			tc_store(gs_v4i_rintersect(rect, *tc_valid(t)), nw);
			tc_store(gs_v4i_rintersect(it->r, *tc_valid(t)), ex);
			top    = ex[3] >= nw[1] && ex[1] < nw[1];
			bottom = ex[1] <= nw[3] && ex[3] > nw[3];
			left   = ex[2] >= nw[0] && ex[0] < nw[0];
			right  = ex[0] <= nw[2] && ex[2] > nw[2];
			/* Edges lined up, so just expand the dirty rect; or the new one
			 * envelops the old */
			if ((ex[0] == nw[0] && ex[2] == nw[2] && (top || bottom))
				|| (ex[1] == nw[1] && ex[3] == nw[3] && (left || right))
				|| gs_v4i_eq(gs_v4i_rintersect(tc_v(ex), tc_v(nw)), tc_v(ex)))
			{
				rect = gs_v4i_runion(rect, it->r);
				gs_dirty_rect_list_erase(&t->m_dirty, n);
				canskip = false;
				continue;
			}
		}
	}

	if (!skipdirty)
	{
		gs_dirty_rect d;
		d.r = rect;
		d.psm = psm;
		d.bw = bw;
		d.rgba = rgba;
		/* Full: what it has is applied, from local memory as it is now,
		 * which is what a later use would read for those rects */
		if (!gs_dirty_rect_list_push(&t->m_dirty, &d))
		{
			gs_tc_target_apply_dirty(t);
			if (!gs_dirty_rect_list_push(&t->m_dirty, &d))
				return;
		}

		if (!gs_v4i_rempty(*tc_drawn(t)))
		{
			/* Covering the drawn area: clear it, in case of readback. */
			const gs_vec4i total = gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, t->m_TEX0.PSM,
				t->m_unscaled_size.x, t->m_unscaled_size.y);
			if (t->m_dirty.items[0].rgba._u32 == gs_util_channel_mask(t->m_TEX0.PSM)
				&& gs_v4i_eq(gs_v4i_rintersect(*tc_drawn(t), total), *tc_drawn(t)))
			{
				/* Probably not completely covered and still relevant: kept. */
				if (t->m_dirty.count > 1 && t->m_age == 0)
					return;

				*tc_drawn(t) = gs_v4i_zero();
			}
		}
	}
}

#if defined(MULTI_ISA_UNSHARED_COMPILATION) && MULTI_ISA_IS_FIRST
typedef void (*gs_tc_add_dirty_fn)(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba);

static void gs_tc_add_dirty_first(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba);
static gs_tc_add_dirty_fn gs_tc_add_dirty_tier = gs_tc_add_dirty_first;

static void gs_tc_add_dirty_first(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba)
{
	gs_tc_add_dirty_tier = MULTI_ISA_PICK(gs_tc_target_add_dirty);
	gs_tc_add_dirty_tier(t, r, psm, bw, rgba);
}

void gs_tc_target_add_dirty(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba)
{
	gs_tc_add_dirty_tier(t, r, psm, bw, rgba);
}
#endif
