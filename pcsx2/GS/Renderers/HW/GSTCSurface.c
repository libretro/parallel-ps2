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
#include <encodings/xxh3.h>
#include "../../GSOptionEnums.h"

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
	if (t->m_block_shift == 15)
		return gs_psm_end_block_for_memory(t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM, v[2], v[3], 2u * VM_SIZE);
	return gs_psm_end_block(t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM, v[2], v[3]);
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
	return start_block >= s->m_base_block && end_block <= gs_tc_surface_unwrapped_end(s);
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

	if (s->m_block_shift == 15)
		return gs_tc_surface_range_overlaps(s, start_block, end_block);

	/* Wrapping around to the beginning of memory. */
	if (end_block > GS_MAX_BLOCKS && bp < s->m_end_block && s->m_end_block < s->m_base_block)
		bp += GS_MAX_BLOCKS;

	return gs_tc_check_overlap(s->m_base_block, gs_tc_surface_unwrapped_end(s), start_block, end_block);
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

/* --- a source's region ---------------------------------------------------- */

void gs_tc_region_size(gs_tc_region r, int tw, int th, int out[2])
{
	out[0] = gs_tc_region_has_x(r) ? gs_tc_region_max_x(r) - gs_tc_region_min_x(r) : tw;
	out[1] = gs_tc_region_has_y(r) ? gs_tc_region_max_y(r) - gs_tc_region_min_y(r) : th;
}

void gs_tc_region_rect(gs_tc_region r, int tw, int th, int out[4])
{
	out[0] = gs_tc_region_has_x(r) ? gs_tc_region_min_x(r) : 0;
	out[1] = gs_tc_region_has_y(r) ? gs_tc_region_min_y(r) : 0;
	out[2] = gs_tc_region_has_x(r) ? gs_tc_region_max_x(r) : tw;
	out[3] = gs_tc_region_has_y(r) ? gs_tc_region_max_y(r) : th;
}

void gs_tc_region_offset(gs_tc_region r, int tw, int th, int out[4])
{
	const int xoffs = (gs_tc_region_max_x(r) > tw) ? gs_tc_region_min_x(r) : 0;
	const int yoffs = (gs_tc_region_max_y(r) > th) ? gs_tc_region_min_y(r) : 0;
	out[0] = out[2] = xoffs;
	out[1] = out[3] = yoffs;
}

gs_tc_region gs_tc_region_for_mip(gs_tc_region r, u32 level)
{
	/* Texture levels must be at least one pixel wide/high. */
	gs_tc_region ret;
	ret.bits = 0;
	if (gs_tc_region_has_x(r))
	{
		const int min = gs_tc_region_min_x(r) >> level;
		const int w = (gs_tc_region_max_x(r) - gs_tc_region_min_x(r)) >> level;
		gs_tc_region_set_x(&ret, min, min + (w > 1 ? w : 1));
	}
	if (gs_tc_region_has_y(r))
	{
		const int min = gs_tc_region_min_y(r) >> level;
		const int h = (gs_tc_region_max_y(r) - gs_tc_region_min_y(r)) >> level;
		gs_tc_region_set_y(&ret, min, min + (h > 1 ? h : 1));
	}
	return ret;
}

void gs_tc_region_adjust_tex0(gs_tc_region r, GIFRegTEX0* TEX0)
{
	const gs_offset off = gs_offset_make(&gs_psm[TEX0->PSM].info, TEX0->TBP0, TEX0->TBW, TEX0->PSM);
	TEX0->TBP0 += gs_offset_bn(&off, gs_tc_region_min_x(r), gs_tc_region_min_y(r));
}

gs_tc_region gs_tc_region_create(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP)
{
	gs_tc_region region;
	region.bits = 0;

	if (CLAMP.WMS == CLAMP_REGION_CLAMP && CLAMP.MAXU >= CLAMP.MINU)
	{
		/* Lupin: region clamp with UV, a clamp region further into the
		 * texture but a smaller TW/TH: a clamp range above TW. */
		const u32 rw = CLAMP.MAXU - CLAMP.MINU + 1;
		if (rw < (1u << TEX0.TW) || CLAMP.MAXU >= (1u << TEX0.TW))
			gs_tc_region_set_x(&region, CLAMP.MINU, CLAMP.MAXU + 1);
	}
	else if (CLAMP.WMS == CLAMP_REGION_REPEAT && CLAMP.MINU != 0)
	{
		/* Lupin again: TW/TH the texture size and region repeat offsetting
		 * the data elsewhere, so the region path. rw is the window
		 * [MAXU, MINU|MAXU], one past the mask bits that still vary with u
		 * once MAXU is OR'd in; cropping to it and repeating across it is
		 * (u & MINU) | MAXU only when those bits are a contiguous run - rw
		 * a power of two. Otherwise the window covers texels the hardware
		 * never addresses: no region, and the exact shader path. */
		const u32 rw = ((CLAMP.MINU | CLAMP.MAXU) - CLAMP.MAXU) + 1;
		if ((rw & (rw - 1)) == 0 && (rw < (1u << TEX0.TW) || (CLAMP.MAXU != 0 && (rw <= (1u << TEX0.TW)))))
			gs_tc_region_set_x(&region, CLAMP.MAXU, (CLAMP.MINU | CLAMP.MAXU) + 1);
	}
	if (CLAMP.WMT == CLAMP_REGION_CLAMP && CLAMP.MAXV >= CLAMP.MINV)
	{
		const u32 rh = CLAMP.MAXV - CLAMP.MINV + 1;
		if (rh < (1u << TEX0.TH) || CLAMP.MAXV >= (1u << TEX0.TH))
			gs_tc_region_set_y(&region, CLAMP.MINV, CLAMP.MAXV + 1);
	}
	else if (CLAMP.WMT == CLAMP_REGION_REPEAT && CLAMP.MINV != 0)
	{
		const u32 rh = ((CLAMP.MINV | CLAMP.MAXV) - CLAMP.MAXV) + 1;
		if ((rh & (rh - 1)) == 0 && (rh < (1u << TEX0.TH) || (CLAMP.MAXV != 0 && (rh <= (1u << TEX0.TH)))))
			gs_tc_region_set_y(&region, CLAMP.MAXV, (CLAMP.MINV | CLAMP.MAXV) + 1);
	}

	return region;
}

/* --- a source ------------------------------------------------------------- */

bool gs_tc_source_is_palette_format(const gs_tc_source* s)
{
	return gs_psm[s->m_TEX0.PSM].pal > 0;
}

u64 gs_tc_palette_key_hash(const u32* clut, u16 pal)
{
	return xxh3_64(clut, sizeof(u32) * (pal == 16 ? 16 : 256), 0);
}

bool gs_tc_palette_key_equal(const u32* a_clut, u16 a_pal, const u32* b_clut, u16 b_pal)
{
	/* (compared a 64-byte run at a time, as it always was: the count of
	 * whole runs in pal entries) */
	const size_t runs = (a_pal * sizeof(u32)) >> 6;
	if (a_pal != b_pal)
		return false;
	return runs == 0 || memcmp(a_clut, b_clut, runs * 64) == 0;
}

bool gs_tc_source_clut_match(const gs_tc_source* s, const u32* clut, u16 pal)
{
	/* a source with no palette object matches no CLUT */
	if (!s->m_palette_obj)
		return false;
	return gs_tc_palette_key_equal(clut, pal, s->m_palette_obj->m_clut, s->m_palette_obj->m_pal);
}

/* "Does the texture span more than one page" */
static bool tc_tex0_repeating(const GIFRegTEX0* TEX0)
{
	if (TEX0->TBW < 2)
	{
		if (TEX0->PSM == PSMT8)
			return TEX0->TW > 7 || TEX0->TH > 6;
		if (TEX0->PSM == PSMT4)
			return TEX0->TW > 7 || TEX0->TH > 7;
	}
	return ((u32)TEX0->TBW << 6u) < (1u << TEX0->TW);
}

bool gs_tc_can_preload_size(u32 tw, u32 th, int preloading)
{
	/* 1024 one way and 256 the other, or 512 both: an area */
	const u32 max_dimension = (tw > th) ? tw : th;
	const u32 min_dimension = (tw > th) ? th : tw;

	if (preloading < GS_PRELOAD_PARTIAL)
		return false;
	if (max_dimension <= 9)
		return true;
	return max_dimension <= 10 && min_dimension <= 8;
}

void gs_tc_source_set_pages(gs_tc_source* s, gs_local_memory* mem, int preloading)
{
	const int tw = 1 << s->m_TEX0.TW;
	const int th = 1 << s->m_TEX0.TH;
	/* Target regions are inverted: they point at an area from the
	 * target's base, which might be offset, not one from the source's,
	 * which is. So the target's base: otherwise, offset and with the
	 * target invalidated outside what covers us, we would not be removed. */
	const GIFRegTEX0* base = (s->m_target && s->m_region.bits != 0) ? &s->m_from_target_TEX0 : &s->m_TEX0;
	const u32 bp = (s->m_target && s->m_region.bits != 0) ? (s->m_from_target_base_block ? s->m_from_target_base_block : base->TBP0) : s->m_base_block;
	const gs_offset off = gs_offset_make(&gs_psm[base->PSM].info, bp, base->TBW, base->PSM);
	int r[4];

	s->m_repeating = !s->m_from_hash_cache && tc_tex0_repeating(&s->m_TEX0)
		&& !gs_tc_region_fixed(*(const gs_tc_region*)(const void*)&s->m_region, tw, th);

	if (s->m_repeating && !s->m_target && !gs_tc_can_preload_size(s->m_TEX0.TW, s->m_TEX0.TH, preloading))
	{
		/* TODO: wrong for lupin/invalid tex0 */
		gs_page2tile_map_put(s->m_p2t);
		s->m_p2t = gs_page2tile_map_get(&mem->m_p2tmap, &s->m_TEX0);
	}

	gs_tc_region_rect(*(const gs_tc_region*)(const void*)&s->m_region, tw, th, r);
	gs_offset_page_looper(&s->m_pages, &off, r[0], r[1], r[2], r[3]);
}
