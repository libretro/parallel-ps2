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

#include <string.h>

#include "GSTCSurface.h"
#include "../../GSPsm.h"
#include "../../GSOffset.h"
#include "../../GSUtil.h"

/* A rect as ints, and as a vector */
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

static INLINE u32 tc_valid_end_block(gs_tc_target* t)
{
	int v[4];
	tc_store(*tc_valid(t), v);
	return gs_psm_end_block(t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, v[2], v[3]);
}

bool gs_tc_surface_inside(const gs_tc_surface* s, u32 bp, u32 bw, u32 psm, const int r[4])
{
	/* Valid only for color formats. The two corners are the blocks holding
	 * the rectangle's first and last pixels, not the lowest and highest it
	 * covers: inside a page the swizzle scatters (for a Z format a page's
	 * top-left is block 24 and its bottom-right block 7), so each corner is
	 * widened to its whole page. The first pixel is in the lowest page the
	 * rectangle touches and the last in the highest, so the pages between
	 * hold every block it covers; the widening only ever answers no more
	 * often, which costs an allocation rather than wrong pixels. */
	const gs_offset off = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	const u32 page_mask = (1 << 5) - 1;
	const u32 start_block = gs_offset_bn_nowrap(&off, r[0], r[1]) & ~page_mask;
	const u32 end_block = gs_offset_bn_nowrap(&off, r[2] - 1, r[3] - 1) | page_mask;
	return start_block >= s->m_TEX0.TBP0 && end_block <= gs_tc_surface_unwrapped_end(s);
}

bool gs_tc_surface_overlaps(const gs_tc_surface* s, u32 bp, u32 bw, u32 psm, const int r[4])
{
	const gs_offset off = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	/* The end block from the bottom-right pixel is not the last for a Z
	 * format: the block swizzle is not sequential. */
	u32 end_block = gs_offset_bn_nowrap(&off, r[2] - 1, r[3] - 1);
	u32 start_block = gs_offset_bn_nowrap(&off, r[0], r[1]);
	const gs_int2 page_size = gs_psm[psm].pgs;

	if ((r[2] & (page_size.x - 1)) == 0 && (r[3] & (page_size.y - 1)) == 0)
	{
		/* Page aligned: the range is those pages entire, the end rounded up
		 * to its page's last block and the start down to its first (a Z
		 * format's top-left corner is block 24, so without it a write to
		 * the blocks before that missed a surface it had hit). Rounding
		 * only widens a range, so it cannot turn a hit into a miss. */
		const u32 page_mask = (1 << 5) - 1;
		end_block = ((end_block + page_mask) & ~page_mask) - 1;
		start_block &= ~page_mask;
	}
	/* Due to block ordering, end can be below start in a page: swap them. */
	else if (end_block < start_block && (start_block - end_block) < (1 << 5))
	{
		const u32 was = start_block;
		start_block = end_block;
		end_block = was;
	}

	/* Wrapping around to the beginning of memory. */
	if (end_block > GS_MAX_BLOCKS && bp < s->m_end_block && s->m_end_block < s->m_TEX0.TBP0)
		bp += GS_MAX_BLOCKS;

	return gs_tc_check_overlap(s->m_TEX0.TBP0, gs_tc_surface_unwrapped_end(s), start_block, end_block);
}

void gs_tc_target_update_valid_channels(gs_tc_target* t, u32 psm, u32 fbmsk)
{
	const u32 trbpp = gs_psm[psm].trbpp;
	t->m_valid_alpha_low  |= (trbpp == 32 && (fbmsk & 0x0F000000) != 0x0F000000) || (trbpp == 16);
	t->m_valid_alpha_high |= (trbpp == 32 && (fbmsk & 0xF0000000) != 0xF0000000) || (trbpp == 16);
	t->m_valid_rgb        |= (trbpp >= 24 && (fbmsk & 0x00FFFFFF) != 0x00FFFFFF) || (trbpp == 16);
}

bool gs_tc_target_has_valid_bits(gs_tc_target* t, u32 psm, bool req_color, bool req_alpha)
{
	bool alpha_valid, color_valid;

	switch (psm)
	{
		case PSMT4:
			return t->m_valid_rgb && t->m_valid_alpha_low && t->m_valid_alpha_high;
		case PSMT8H:
			return t->m_valid_alpha_low || t->m_valid_alpha_high;
		case PSMT4HL:
			return t->m_valid_alpha_low;
		case PSMT4HH:
			return t->m_valid_alpha_high;
		case PSMT8: /* (here because of channel shuffles) */
		default:
			alpha_valid = t->m_valid_alpha_low || t->m_valid_alpha_high;
			color_valid = t->m_valid_rgb;

			if (req_alpha && !alpha_valid && color_valid && (t->m_TEX0.PSM & 0xF) <= PSMCT24 && (psm & 0xF) == PSMCT32)
			{
				RGBAMask mask;
				int v[4];
				mask._u32 = 0x8;
				t->m_TEX0.PSM &= ~PSMCT24;

				if (!(gs_dirty_channels(t->m_dirty.items, t->m_dirty.count) & 0x8))
				{
					tc_store(*tc_valid(t), v);
					gs_tc_target_add_dirty(t, v, t->m_TEX0.PSM, t->m_TEX0.TBW, mask);
				}

				alpha_valid = true; /* resolved going forward */
			}
			break;
	}

	return (!req_color || color_valid) && (!req_alpha || alpha_valid);
}

void gs_tc_target_resize_drawn(gs_tc_target* t, const int r[4])
{
	*tc_drawn(t) = gs_v4i_rintersect(*tc_drawn(t), tc_v(r));
}

void gs_tc_target_update_drawn(gs_tc_target* t, const int r[4], bool can_resize)
{
	if (gs_v4i_rempty(*tc_drawn(t)))
		*tc_drawn(t) = gs_v4i_rintersect(tc_v(r), *tc_valid(t));
	else if (can_resize)
		*tc_drawn(t) = gs_v4i_runion(*tc_drawn(t), tc_v(r));
}

void gs_tc_target_resize_validity(gs_tc_target* t, const int r[4])
{
	if (!gs_v4i_eq(*tc_valid(t), gs_v4i_zero()))
	{
		*tc_valid(t) = gs_v4i_rintersect(*tc_valid(t), tc_v(r));
		*tc_drawn(t) = gs_v4i_rintersect(*tc_drawn(t), tc_v(r));
		t->m_end_block = tc_valid_end_block(t);
	}
}

void gs_tc_target_update_validity(gs_tc_target* t, const int r[4], bool can_resize)
{
	if (gs_v4i_eq(*tc_valid(t), gs_v4i_zero()))
	{
		*tc_valid(t) = tc_v(r);
		t->m_end_block = tc_valid_end_block(t);
	}
	else if (can_resize)
	{
		*tc_valid(t) = gs_v4i_runion(*tc_valid(t), tc_v(r));
		t->m_end_block = tc_valid_end_block(t);
	}
}

void gs_tc_target_add_dirty(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba)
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
		gs_dirty_rect_list_push(&t->m_dirty, &d);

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
