/* See GSTCTargets.h. C89. */
#include <limits.h>
#include <string.h>

#include "GSTCTargets.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "common/MathUtils.h"

#define TC_AT(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))

static u32 tc_end(const gs_tc_target* t)
{
	return gs_tc_surface_unwrapped_end((const gs_tc_surface*)t);
}

static void tc_store(int out[4], gs_vec4i v)
{
	gs_v4i_storeu(out, v);
}

/* The dirty rects' block-aligned union, within w x h, against r */
static bool tc_dirty_over(const gs_tc_target* t, int w, int h, const int r[4])
{
	int d[4];
	if (!t->m_dirty.count)
		return false;
	tc_store(d, gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, t->m_TEX0.PSM, w, h));
	/* (intersection not empty) */
	return (d[0] > r[0] ? d[0] : r[0]) < (d[2] < r[2] ? d[2] : r[2])
		&& (d[1] > r[1] ? d[1] : r[1]) < (d[3] < r[3] ? d[3] : r[3]);
}

int gs_tc_read_end_x(u32 bw, u32 psm, const int r[4])
{
	const int w = (int)bw * gs_psm[psm].pgs.x;
	return (r[0] < w && r[2] == w + 1) ? w : r[2];
}

bool gs_tc_pages_in_target(const gs_tc_target* t, u32 bp, u32 bw, u32 psm, const int r[4])
{
	const gs_int2 pgs = gs_psm[psm].pgs;
	const u32 tbw = t->m_TEX0.TBW ? t->m_TEX0.TBW : 1u;
	const int px0 = r[0] / pgs.x, py0 = r[1] / pgs.y;
	const int px1 = (gs_tc_read_end_x(bw, psm, r) - 1) / pgs.x, py1 = (r[3] - 1) / pgs.y;
	int px, py;

	if (r[2] <= r[0] || r[3] <= r[1] || r[0] < 0 || r[1] < 0)
		return false;
	/* the read's base on a page of the target, before it or after */
	if (bp < t->m_base_block && ((t->m_base_block - bp) & (GS_BLOCKS_PER_PAGE - 1)))
		return false;
	if (bp >= t->m_base_block && ((bp - t->m_base_block) & (GS_BLOCKS_PER_PAGE - 1)))
		return false;
	for (py = py0; py <= py1; py++)
		for (px = px0; px <= px1; px++)
		{
			const u32 block = bp + (u32)(py * (int)bw + px) * GS_BLOCKS_PER_PAGE;
			u32 n;
			int page[4];
			if (block < t->m_base_block || block >= tc_end(t))
				return false;
			n = (block - t->m_base_block) >> 5;
			page[0] = (int)((n % tbw) * pgs.x);
			page[1] = (int)((n / tbw) * pgs.y);
			page[2] = page[0] + pgs.x;
			page[3] = page[1] + pgs.y;
			if (page[2] > t->m_unscaled_size.x || page[3] > t->m_unscaled_size.y)
				return false;
			if (tc_dirty_over(t, t->m_unscaled_size.x, t->m_unscaled_size.y, page))
				return false;
		}
	return true;
}

void gs_tc_relayout_rect(int out[4], const int r[4], gs_int2 pgs, int old_tbw, int tbw)
{
	int px0, py0, px1, py1, py, px, n, x, y;
	memset(out, 0, 4 * sizeof(int));
	if (r[0] >= r[2] || r[1] >= r[3])
		return;
	px0 = r[0] / pgs.x;
	py0 = r[1] / pgs.y;
	px1 = (r[2] - 1) / pgs.x;
	py1 = (r[3] - 1) / pgs.y;
	out[0] = out[1] = INT_MAX;
	for (py = py0; py <= py1; py++)
		for (px = px0; px <= px1; px++)
		{
			n = py * old_tbw + px;
			x = (n % tbw) * pgs.x;
			y = (n / tbw) * pgs.y;
			if (x < out[0]) out[0] = x;
			if (y < out[1]) out[1] = y;
			if (x + pgs.x > out[2]) out[2] = x + pgs.x;
			if (y + pgs.y > out[3]) out[3] = y + pgs.y;
		}
}

bool gs_tc_has_32bit_target(gs_fast_list* const lists[2], u32 bp)
{
	int type;
	u16 i;
	for (type = 0; type < 2; type++)
		for (i = gs_fast_list_first(lists[type]); i; i = gs_fast_list_next(lists[type], i))
		{
			const gs_tc_target* const t = TC_AT(lists[type], i);
			if (bp == t->m_base_block && t->m_32_bits_fmt)
			{
				/* (looked up again soon) */
				gs_fast_list_move_front(lists[type], i);
				return true;
			}
		}
	return false;
}

gs_tc_target* gs_tc_find_colour_under_depth_write(gs_fast_list* const lists[2], u32 zbp, u32 bw, u32 zpsm,
	const int r[4])
{
	gs_tc_target* found = NULL;
	u16 i;
	for (i = gs_fast_list_first(lists[0]); i; i = gs_fast_list_next(lists[0], i))
	{
		gs_tc_target* const t = TC_AT(lists[0], i);
		if (!t->m_valid_rgb || (found && t->m_last_draw <= found->m_last_draw))
			continue;
		if (gs_tc_surface_overlaps((const gs_tc_surface*)t, zbp, bw, zpsm, r))
			found = t;
	}
	if (!found)
		return NULL;
	for (i = gs_fast_list_first(lists[1]); i; i = gs_fast_list_next(lists[1], i))
	{
		const gs_tc_target* const t = TC_AT(lists[1], i);
		if (t->m_last_draw >= found->m_last_draw && gs_tc_surface_overlaps((const gs_tc_surface*)t, zbp, bw, zpsm, r))
			return NULL;
	}
	return found;
}

gs_tc_target* gs_tc_find_page_owner(gs_fast_list* rts, u32 BP, u32 BW, u32 PSM, int* x, int* y, int page_in_draw,
	u16* stale)
{
	const gs_int2 pgs = gs_psm[PSM].pgs;
	/* A draw within one page has the same pixels in any layout, so it
	 * goes to the page's place in the target's own; a wider draw has to
	 * be laid out as the target is. */
	const bool one_page = page_in_draw >= 0;
	gs_tc_target* owner = NULL;
	u16 i;

	*stale = 0;
	for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
	{
		gs_tc_target* const t = TC_AT(rts, i);
		u32 page, tbw;
		if (t->m_TEX0.PSM != PSM || BW == 0 || BP < t->m_base_block || BP >= tc_end(t))
			continue;
		if (!one_page && (t->m_TEX0.TBW != BW || BP == t->m_base_block))
			continue;
		if ((BP - t->m_base_block) & (GS_BLOCKS_PER_PAGE - 1))
			continue;
		page = ((BP - t->m_base_block) >> 5) + (one_page ? (u32)page_in_draw : 0u);
		if (one_page && t->m_TEX0.TBW == BW && page_in_draw == 0 && BP == t->m_base_block)
			continue;
		tbw = t->m_TEX0.TBW ? t->m_TEX0.TBW : 1u;
		*x = (int)((page % tbw) * pgs.x);
		*y = (int)((page / tbw) * pgs.y);
		/* past its width but within its buffer width is still its page:
		 * the caller widens it there */
		if (*x + pgs.x > (int)(tbw * (u32)pgs.x) || *y + pgs.y > t->m_unscaled_size.y)
			continue;
		owner = t;
		break;
	}
	if (!owner)
		return NULL;

	/* another target based at BP: an older one of the same layout goes */
	for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
	{
		const gs_tc_target* const t = TC_AT(rts, i);
		if (t == owner || t->m_base_block != BP)
			continue;
		if (t->m_TEX0.PSM != PSM || t->m_TEX0.TBW != BW || t->m_last_draw >= owner->m_last_draw)
			return NULL;
		*stale = i;
		break;
	}
	return owner;
}

/* The channels t holds: its format's, less any it has not drawn */
static u32 tc_held_channels(const gs_tc_target* t)
{
	return gs_util_channel_mask(t->m_TEX0.PSM)
		& ((t->m_valid_rgb ? 0x7u : 0u) | ((t->m_valid_alpha_low || t->m_valid_alpha_high) ? 0x8u : 0u));
}

u32 gs_tc_drop_keeps_page(gs_fast_list* const lists[2], const gs_tc_target* t, int px, int py,
	int (*page_draw)[GS_MAX_PAGES], int (*const page_read_draw)[GS_MAX_PAGES])
{
	const gs_int2 pgs = gs_psm[t->m_TEX0.PSM].pgs;
	const u32 tbw = t->m_TEX0.TBW ? t->m_TEX0.TBW : 1u;
	const u32 page_bp = t->m_base_block + ((u32)py * tbw + (u32)px) * GS_BLOCKS_PER_PAGE;
	int page_rect[4], in_t[4];
	u32 channels = tc_held_channels(t);
	size_t k;
	int type;

	page_rect[0] = page_rect[1] = 0;
	page_rect[2] = pgs.x;
	page_rect[3] = pgs.y;
	in_t[0] = px * pgs.x;
	in_t[1] = py * pgs.y;
	in_t[2] = (px + 1) * pgs.x;
	in_t[3] = (py + 1) * pgs.y;

	/* what local memory has newer data for */
	for (k = 0; k < t->m_dirty.count && channels; k++)
	{
		int d[4];
		tc_store(d, gs_dirty_rect_get(&t->m_dirty.items[k], t->m_TEX0.PSM, 0));
		if ((d[0] > in_t[0] ? d[0] : in_t[0]) < (d[2] < in_t[2] ? d[2] : in_t[2])
			&& (d[1] > in_t[1] ? d[1] : in_t[1]) < (d[3] < in_t[3] ? d[3] : in_t[3]))
			channels &= ~t->m_dirty.items[k].rgba._u32;
	}
	if (!channels)
		return 0;

	/* what a later target holds there, less any it has not written (a draw
	 * with its alpha masked) */
	for (type = 0; type < 2 && channels; type++)
	{
		u16 i;
		for (i = gs_fast_list_first(lists[type]); i; i = gs_fast_list_next(lists[type], i))
		{
			const gs_tc_target* const o = TC_AT(lists[type], i);
			if (o != t && o->m_last_draw > t->m_last_draw
				&& gs_tc_surface_overlaps((const gs_tc_surface*)o, page_bp, 1, t->m_TEX0.PSM, page_rect))
			{
				channels &= ~tc_held_channels(o);
				if (!channels)
					return 0;
			}
		}
	}

	{
		/* later drawn or read there by others */
		const u32 page = (page_bp >> 5) & (GS_MAX_PAGES - 1);
		u32 c;
		for (c = 0; c < 4; c++)
		{
			if (!(channels & (1u << c)))
				continue;
			if (page_draw[c][page] > t->m_last_draw || page_read_draw[c][page] > t->m_last_draw)
				channels &= ~(1u << c);
			else
				page_draw[c][page] = t->m_last_draw;
		}
	}
	return channels;
}

/* --- target sizes --- */

static u32 tc_height_key(u32 bp, u32 fbw, u32 psm)
{
	return (bp & 0x3fffu) | ((fbw & 63u) << 14) | ((psm & 63u) << 20);
}

static gs_tc_target_height* tc_height_find(gs_fast_list* heights, u32 key, u16* index)
{
	u16 i;
	for (i = gs_fast_list_first(heights); i; i = gs_fast_list_next(heights, i))
	{
		gs_tc_target_height* const e = (gs_tc_target_height*)gs_fast_list_data(heights, i);
		if (e->key == key)
		{
			*index = i;
			return e;
		}
	}
	return NULL;
}

static void tc_target_size_key(gs_fast_list* heights, u32 key, s32 min_w, s32 min_h, bool can_expand,
	int out[2])
{
	u16 i;
	gs_tc_target_height* const e = tc_height_find(heights, key, &i);
	if (e)
	{
		if (can_expand)
		{
			if (min_w > e->width)
				e->width = min_w;
			if (min_h > e->height)
				e->height = min_h;
		}
		gs_fast_list_move_front(heights, i);
		e->age = 0;
		out[0] = e->width;
		out[1] = e->height;
		return;
	}
	{
		gs_tc_target_height n;
		n.key = key;
		n.width = min_w;
		n.height = min_h;
		n.age = 0;
		gs_fast_list_insert_front(heights, &n);
	}
	out[0] = min_w;
	out[1] = min_h;
}

static bool tc_target_height_known_key(gs_fast_list* heights, u32 key, u32 max_age, bool move_front)
{
	u16 i;
	const gs_tc_target_height* const e = tc_height_find(heights, key, &i);
	if (!e || e->age > max_age)
		return false;
	if (move_front)
		gs_fast_list_move_front(heights, i);
	return true;
}

/* Keep the legacy fourteen-bit wrapping API separate from physical banks. */
void gs_tc_target_size(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2])
{
	tc_target_size_key(heights, tc_height_key(bp, fbw, psm), min_w, min_h, can_expand, out);
}
void gs_tc_target_size_at(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2])
{
	tc_target_size_key(heights, tc_height_key(bp, fbw, psm) | ((bp & 0x4000u) << 12), min_w, min_h, can_expand, out);
}
bool gs_tc_target_height_known(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, u32 max_age, bool move_front)
{
	return tc_target_height_known_key(heights, tc_height_key(bp, fbw, psm), max_age, move_front);
}
bool gs_tc_target_height_known_at(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, u32 max_age, bool move_front)
{
	return tc_target_height_known_key(heights, tc_height_key(bp, fbw, psm) | ((bp & 0x4000u) << 12), max_age, move_front);
}

void gs_tc_target_heights_age(gs_fast_list* heights, u32 max_age)
{
	u16 i = gs_fast_list_first(heights);
	while (i)
	{
		gs_tc_target_height* const e = (gs_tc_target_height*)gs_fast_list_data(heights, i);
		const u16 next = gs_fast_list_next(heights, i);
		if (e->age >= max_age)
			gs_fast_list_erase(heights, i);
		else
			e->age++;
		i = next;
	}
}

u32 gs_tc_depth_to_colour(float d, bool rgb5a1, bool clip_control)
{
	/* d * 2^32 reaches exactly 2^32 at the far plane, one past UINT32_MAX:
	 * saturated, or a plain conversion gives 0 on x86 and UINT32_MAX on
	 * aarch64, and the far-plane clear black on one and white on the other */
	const float mult = clip_control ? 4294967296.0f : 16777216.0f;
	const u32 cc = f32_to_u32_sat(d * mult);
	if (rgb5a1)
	{
		/* each channel to 8 bits as (c * 255 / 31), truncated */
		const float k = 255.0f / 31.0f;
		return (u32)(int)((float)(cc & 0x1Fu) * k) | ((u32)(int)((float)((cc >> 5) & 0x1Fu) * k) << 8)
			| ((u32)(int)((float)((cc >> 10) & 0x1Fu) * k) << 16) | ((u32)(int)((float)((cc >> 15) & 0x01u) * k) << 24);
	}
	return cc;
}
