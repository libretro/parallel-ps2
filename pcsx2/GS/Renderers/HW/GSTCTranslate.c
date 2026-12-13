/* See GSTCTranslate.h. C89. */
#include <string.h>

#include "GSTCTranslate.h"
#include "GSSurfaceSearch.h"
#include "../Common/GSKeyHash.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"

static int tc_max(int a, int b) { return a > b ? a : b; }
static int tc_min(int a, int b) { return a < b ? a : b; }

bool gs_tc_can_translate(u32 bp, u32 bw, u32 spsm, const int r[4], u32 dbp, u32 dpsm, u32 dbw)
{
	const gs_int2 src_pgs = gs_psm[spsm].pgs;
	const gs_int2 dst_pgs = gs_psm[dpsm].pgs;
	const bool bp_page_aligned = (bp & ~31u) == bp || bp == dbp;
	const bool block_layout_match = gs_psm[spsm].bpp == gs_psm[dpsm].bpp;
	const int src_pixel_width = (int)(bw * 64);
	/* page aligned: unchanged by clearing the bits within a page */
	const bool page_aligned_rect = (r[0] & ~(src_pgs.x - 1)) == r[0] && (r[1] & ~(src_pgs.y - 1)) == r[1]
		&& (r[2] & ~(src_pgs.x - 1)) == r[2] && (r[3] & ~(src_pgs.y - 1)) == r[3];
	/* the same pages to a row; a rectangle no wider than the destination
	 * and a page high at most; one page; or whole rows, so pages in order */
	const bool width_match = (bw * 64) / (u32)src_pgs.x == (dbw * 64) / (u32)dst_pgs.x;
	const bool sequential_pages = page_aligned_rect && r[0] == 0 && r[2] == src_pixel_width;
	const bool single_row = (bw * 64) / (u32)src_pgs.x <= (dbw * 64) / (u32)dst_pgs.x
		&& r[2] <= src_pixel_width && r[3] <= src_pgs.y;
	const bool single_page_aligned = page_aligned_rect && r[2] <= src_pgs.x && r[3] <= src_pgs.y;

	/* the same swizzle: any rectangle not too large; else page aligned */
	if (block_layout_match)
		return bp_page_aligned && (width_match || single_row || single_page_aligned || sequential_pages);
	return bp_page_aligned && page_aligned_rect && (single_row || single_page_aligned || width_match || sequential_pages);
}

static void tc_offset_clamp(int r[4], int dx, int dy)
{
	r[0] = tc_max(r[0] + dx, 0);
	r[1] = tc_max(r[1] + dy, 0);
	r[2] = tc_max(r[2] + dx, 0);
	r[3] = tc_max(r[3] + dy, 0);
}

static void tc_set(int r[4], int x, int y, int z, int w)
{
	r[0] = x;
	r[1] = y;
	r[2] = z;
	r[3] = w;
}

void gs_tc_translate_rect_by_page(int out[4], u32 tbp, u32 tebp, u32 tbw, u32 tpsm, u32 sbp, u32 spsm, u32 sbw,
	const int src_r[4], bool is_invalidation)
{
	const gs_int2 src_pgs = gs_psm[spsm].pgs;
	const gs_int2 dst_pgs = gs_psm[tpsm].pgs;
	const int src_bw = (int)((sbw ? sbw : 1u) * 64);
	const int dst_bw = (int)((tbw ? tbw : 1u) * 64);
	const int src_pgw = tc_max(1, src_bw / src_pgs.x);
	const int dst_pgw = tc_max(1, dst_bw / dst_pgs.x);
	const bool block_layout_match = gs_psm[spsm].bpp == gs_psm[tpsm].bpp;
	int in_rect[4], rect_pages[4], new_rect[4];
	int page_offset, vertical_offset, horizontal_offset;
	bool single_page;

	memcpy(in_rect, src_r, sizeof(in_rect));
	memset(new_rect, 0, sizeof(new_rect));
	memset(out, 0, 4 * sizeof(int));

	if (sbp < tebp && tebp < tbp)
		sbp += 0x4000;

	page_offset = ((int)sbp - (int)tbp) >> 5;
	single_page = (in_rect[2] - in_rect[0]) / src_pgs.x <= 1 && (in_rect[3] - in_rect[1]) / src_pgs.y <= 1;
	if (!single_page)
	{
		/* the offset as the source's pages, then none */
		tc_offset_clamp(in_rect, 0, (page_offset / src_pgw) * src_pgs.y);
		tc_offset_clamp(in_rect, (page_offset % src_pgw) * src_pgs.x, 0);
		page_offset = 0;
		single_page = (in_rect[2] - in_rect[0]) / src_pgs.x <= 1 && (in_rect[3] - in_rect[1]) / src_pgs.y <= 1;
	}
	vertical_offset = (page_offset / dst_pgw) * dst_pgs.y;
	horizontal_offset = (page_offset % dst_pgw) * dst_pgs.x;
	tc_set(rect_pages, in_rect[0] / src_pgs.x, in_rect[1] / src_pgs.y,
		(in_rect[2] + src_pgs.x - 1) / src_pgs.x, (in_rect[3] + src_pgs.y - 1) / src_pgs.y);

	if (src_pgw != dst_pgw || sbw == 0)
	{
		if (sbw == 0)
		{
			/* a width of 0 repeats the first page down: the page, down */
			if (in_rect[2] > dst_pgs.x)
			{
				new_rect[0] = 0;
				new_rect[2] = dst_pgs.x;
			}
			else
			{
				new_rect[0] = in_rect[0];
				new_rect[2] = in_rect[2];
			}
			if (in_rect[3] > dst_pgs.y)
			{
				new_rect[1] = 0;
				new_rect[3] = dst_pgs.y;
			}
			else
			{
				new_rect[1] = in_rect[1];
				new_rect[3] = in_rect[3];
			}
		}
		else if (src_pgw == rect_pages[2] - rect_pages[0])
		{
			const int totalpages = (rect_pages[2] - rect_pages[0]) * (rect_pages[3] - rect_pages[1]);
			const bool full_rows = in_rect[2] - in_rect[0] == src_pgw * src_pgs.x;
			const bool single_row = in_rect[0] == 0 && in_rect[1] == 0 && totalpages <= dst_pgw;
			const bool uneven_pages = (horizontal_offset || (totalpages % dst_pgw) != 0) && !single_row;

			if (block_layout_match && single_page)
				memcpy(new_rect, in_rect, sizeof(new_rect));
			else if (uneven_pages)
			{
				/* not a rectangle there: a texture can not be read so
				 * (FIFA 2005); an invalidation takes the whole rows */
				const u32 start_y_page = (u32)(rect_pages[1] * src_pgw) / (u32)dst_pgw;
				const u32 end_y_page = (u32)(rect_pages[3] * src_pgw + (dst_pgw - 1)) / (u32)dst_pgw;
				if (!is_invalidation)
					return;
				horizontal_offset = 0;
				tc_set(new_rect, 0, (int)(start_y_page * (u32)dst_pgs.y), dst_pgw * dst_pgs.x,
					(int)(end_y_page * (u32)dst_pgs.y));
			}
			else if (single_row || full_rows)
			{
				/* whole rows: the pages in order */
				const u32 start_y_page = (u32)(rect_pages[1] * src_bw) / (u32)dst_bw;
				new_rect[0] = 0;
				new_rect[2] = tc_min(totalpages * dst_pgs.x, dst_pgw * dst_pgs.x);
				new_rect[1] = (int)(start_y_page * (u32)dst_pgs.y);
				new_rect[3] = new_rect[1] + ((totalpages + (dst_pgw - 1)) / dst_pgw) * dst_pgs.y;
			}
		}
		else if (single_page)
			/* (the offsets move it to its place) */
			tc_set(new_rect, rect_pages[0] * dst_pgs.x, rect_pages[1] * dst_pgs.y, rect_pages[2] * dst_pgs.x,
				rect_pages[3] * dst_pgs.y);
		else
			return;
	}
	else if (block_layout_match)
	{
		memcpy(new_rect, in_rect, sizeof(new_rect));
		/* wider than the destination's rows: the whole row and the next
		 * (MVP 07, sbp 0x39a0), for an invalidation */
		if (rect_pages[2] > dst_pgw)
		{
			if (!is_invalidation)
				return;
			new_rect[0] = 0;
			new_rect[2] = dst_pgw * dst_pgs.x;
			new_rect[3] += dst_pgs.y;
		}
	}
	else
		tc_set(new_rect, rect_pages[0] * dst_pgs.x, rect_pages[1] * dst_pgs.y, rect_pages[2] * dst_pgs.x,
			rect_pages[3] * dst_pgs.y);

	tc_offset_clamp(new_rect, 0, vertical_offset);
	tc_offset_clamp(new_rect, horizontal_offset, 0);
	if (new_rect[2] > (int)tbw * dst_pgs.x)
	{
		new_rect[2] = dst_pgw * dst_pgs.x;
		new_rect[3] += dst_pgs.y;
	}
	memcpy(out, new_rect, sizeof(new_rect));
}

/* --- the surface offset --- */

/* The key: both areas, fourteen words with no padding */
typedef struct tc_so_key
{
	gs_tc_area a, b;
} tc_so_key;

void gs_tc_surface_offset_cache_init(gs_flat_map_t* cache)
{
	gs_flat_map_init(cache, sizeof(tc_so_key), sizeof(gs_tc_surface_offset));
	gs_flat_map_reserve(cache, GS_TC_SURFACE_OFFSET_CACHE_MAX);
}

static void tc_align_out(int out[4], const int r[4], gs_int2 bs)
{
	out[0] = r[0] & ~(bs.x - 1);
	out[1] = r[1] & ~(bs.y - 1);
	out[2] = (r[2] + bs.x - 1) & ~(bs.x - 1);
	out[3] = (r[3] + bs.y - 1) & ~(bs.y - 1);
}

static bool tc_rect_ok(const int r[4])
{
	return r[2] - r[0] > 0 && r[3] - r[1] > 0 && r[0] >= 0 && r[1] >= 0;
}

gs_tc_surface_offset gs_tc_surface_offset_find(gs_flat_map_t* cache, const gs_tc_area* a, const gs_tc_area* b)
{
	const gs_psm_attr* const a_psm = &gs_psm[a->psm];
	const gs_psm_attr* const b_psm = &gs_psm[b->psm];
	gs_tc_surface_offset so;
	gs_tc_surface_offset* v;
	tc_so_key key;
	size_t key_hash;
	int a_rect[4], b_rect[4], off[4];
	int dx, dy, inserted;
	u32 a_bp_end, b_bp_end;

	memset(&so, 0, sizeof(so));
	tc_align_out(a_rect, a->rect, a_psm->bs);
	tc_align_out(b_rect, b->rect, b_psm->bs);
	if (!tc_rect_ok(a_rect) || !tc_rect_ok(b_rect))
		return so;
	a_bp_end = gs_swizzle_bn(&a_psm->info, a_rect[2] - 1, a_rect[3] - 1, a->bp, a->bw);
	b_bp_end = gs_swizzle_bn(&b_psm->info, b_rect[2] - 1, b_rect[3] - 1, b->bp, b->bw);
	if (!gs_tc_check_overlap(a->bp, a_bp_end, b->bp, b_bp_end))
		return so;

	key.a = *a;
	key.b = *b;
	key_hash = gs_key_hash(&key, sizeof(key));
	v = (gs_tc_surface_offset*)gs_flat_map_find(cache, &key, sizeof(key), key_hash);
	if (v)
		return *v;

	/* A's first block in B: B's first if A starts before it, else a
	 * sweep of B from the row A's offset in pages puts it on */
	dx = b_psm->bs.x;
	dy = b_psm->bs.y;
	memset(off, 0, sizeof(off));
	if (a->bp >= b->bp)
	{
		const u32 b_bw = GS_SURFACE_PAGES_PER_ROW(b->bw, b_psm->pgs.x);
		for (off[1] = GS_SURFACE_SEARCH_FIRST_ROW(a->bp, b->bp, b_bw, b_psm->pgs.y, b_rect[1]);
			!so.is_valid && off[1] < b_rect[3]; off[1] += so.is_valid ? 0 : dy)
			for (off[0] = b_rect[0]; off[0] < b_rect[2]; off[0] += dx)
				if (gs_swizzle_bn(&b_psm->info, off[0], off[1], b->bp, b->bw) == a->bp)
				{
					so.is_valid = true;
					break;
				}
	}
	else
	{
		so.is_valid = true;
		off[0] = b_rect[0];
		off[1] = b_rect[1];
	}

	/* and its last: B's last if A ends after it, else swept for */
	if (so.is_valid)
	{
		if (a_bp_end >= b_bp_end)
		{
			off[2] = b_rect[2];
			off[3] = b_rect[3];
		}
		else
		{
			so.is_valid = false;
			for (off[3] = off[1]; !so.is_valid && off[3] <= b_rect[3]; off[3] += so.is_valid ? 0 : dy)
				for (off[2] = off[0]; off[2] <= b_rect[2]; off[2] += dx)
					if (gs_swizzle_bn(&b_psm->info, off[2] - 1, off[3] - 1, b->bp, b->bw) == a_bp_end)
					{
						/* (at least a pixel, aligned out to B's blocks) */
						int r[4];
						if (off[2] == off[0])
							++off[2];
						if (off[3] == off[1])
							++off[3];
						memcpy(r, off, sizeof(r));
						tc_align_out(off, r, b_psm->bs);
						so.is_valid = true;
						break;
					}
			if (!so.is_valid)
			{
				off[2] = b_rect[2];
				off[3] = b_rect[3];
			}
		}
	}
	memcpy(so.b2a, off, sizeof(off));

	if (cache->count + 1 > GS_TC_SURFACE_OFFSET_CACHE_MAX)
		gs_flat_map_clear(cache);
	/* (no room: found again next time) */
	if ((v = (gs_tc_surface_offset*)gs_flat_map_insert(cache, &key, key_hash, &inserted)) != NULL)
		*v = so;
	return so;
}

gs_tc_surface_offset gs_tc_surface_offset_in_target(gs_flat_map_t* cache, u32 bp, u32 bw, u32 psm, const int r[4],
	const gs_tc_target* t)
{
	gs_tc_area a, b;
	gs_tc_surface_offset so;
	size_t i;

	a.psm = psm;
	a.bp = bp;
	a.bw = bw;
	memcpy(a.rect, r, sizeof(a.rect));
	b.psm = t->m_TEX0.PSM;
	b.bp = t->m_base_block;
	b.bw = t->m_TEX0.TBW;
	gs_v4i_storeu(b.rect, *(const gs_vec4i*)(const void*)&t->m_valid);
	so = gs_tc_surface_offset_find(cache, &a, &b);

	/* a rectangle of the target local memory has newer data for, over
	 * what was found: none */
	if (so.is_valid && t->m_dirty.count)
	{
		const gs_swizzle_info* const info = &gs_psm[b.psm].info;
		const u32 so_bp = gs_swizzle_bn(info, so.b2a[0], so.b2a[1], b.bp, b.bw);
		const u32 so_bp_end = gs_swizzle_bn(info, so.b2a[2] - 1, so.b2a[3] - 1, b.bp, b.bw);
		for (i = 0; i < t->m_dirty.count; i++)
		{
			const gs_dirty_rect* const d = &t->m_dirty.items[i];
			const gs_swizzle_info* const dinfo = &gs_psm[d->psm].info;
			int dr[4];
			gs_v4i_storeu(dr, d->r);
			if (gs_tc_check_overlap(gs_swizzle_bn(dinfo, dr[0], dr[1], b.bp, d->bw),
				gs_swizzle_bn(dinfo, dr[2] - 1, dr[3] - 1, b.bp, d->bw), so_bp, so_bp_end))
			{
				memset(&so, 0, sizeof(so));
				return so;
			}
		}
	}
	return so;
}

/* --- a write's dirty rectangles in a target --- */

static bool tc_rempty(const int r[4]) { return r[0] >= r[2] || r[1] >= r[3]; }

static void tc_intersect(int r[4], const int b[4])
{
	r[0] = tc_max(r[0], b[0]);
	r[1] = tc_max(r[1], b[1]);
	r[2] = tc_min(r[2], b[2]);
	r[3] = tc_min(r[3], b[3]);
}

/* A dirty rectangle in the target's own format and width */
static void tc_dirty(gs_tc_target* t, const int r[4], u32 rgba)
{
	RGBAMask m;
	m._u32 = rgba;
	gs_tc_target_add_dirty(t, r, t->m_TEX0.PSM, t->m_TEX0.TBW, m);
}

/* ... clipped to its valid area, if any is left */
static void tc_dirty_valid(gs_tc_target* t, int r[4], u32 rgba)
{
	int valid[4];
	gs_v4i_storeu(valid, *(const gs_vec4i*)(const void*)&t->m_valid);
	tc_intersect(r, valid);
	if (!tc_rempty(r))
		tc_dirty(t, r, rgba);
}

static void tc_page_align(int r[4], gs_int2 pgs)
{
	r[0] &= ~(pgs.x - 1);
	r[2] = (r[2] + pgs.x - 1) & ~(pgs.x - 1);
	r[1] &= ~(pgs.y - 1);
	r[3] = (r[3] + pgs.y - 1) & ~(pgs.y - 1);
}

/* A small colour upload at another buffer width, laid out as the target
 * is: each of its blocks has one place in the target, its page on the
 * target's page grid and its place in the page from its number, and its
 * pixels keep their place in the block. Exactly those are dirty (where
 * the page re-layout works in the upload's width and can put a block a
 * row of blocks away). False when the write is not one. */
static bool tc_dirty_by_block(u32 sbp, u32 spsm, u32 sbw, gs_tc_target* t, const int src_r[4])
{
	const gs_psm_attr* const s_info = &gs_psm[spsm];
	const gs_psm_attr* const t_info = &gs_psm[t->m_TEX0.PSM];
	const u32 tbw = t->m_TEX0.TBW ? t->m_TEX0.TBW : 1u;
	const gs_offset source_offset = gs_offset_make(&s_info->info, sbp, sbw, spsm);
	const u32 end = gs_tc_surface_unwrapped_end((const gs_tc_surface*)t);
	const u32 rgba = gs_util_channel_mask(spsm);
	int blocks[4];
	int nblocks, bx, by;
	u32 block_mask = GS_MAX_BLOCKS - 1;

	tc_align_out(blocks, src_r, s_info->bs);
	nblocks = ((blocks[2] - blocks[0]) / s_info->bs.x) * ((blocks[3] - blocks[1]) / s_info->bs.y);
	/* Colour and depth have matching pixels within a block, but different
	 * block numbers within a page. Translate small cross-type writes by
	 * physical block even when both buffer widths match. */
	if (src_r[0] >= 0 && src_r[1] >= 0 && sbw && t->m_TEX0.TBW && !(t->m_base_block & 31u) &&
		s_info->depth != t_info->depth &&
		gs_util_has_same_swizzle_bits(spsm & ~0x30u, t->m_TEX0.PSM & ~0x30u))
	{
		if (nblocks <= 0 || nblocks > 64)
			return false;
		if (t->m_block_shift == 15)
			block_mask = 2u * GS_MAX_BLOCKS - 1;
	}
	else if (s_info->depth || !gs_util_has_same_swizzle_bits(spsm, t->m_TEX0.PSM) || (sbw ? sbw : 1u) == tbw
		|| nblocks <= 0 || nblocks > 64)
		return false;

	for (by = blocks[1]; by < blocks[3]; by += s_info->bs.y)
		for (bx = blocks[0]; bx < blocks[2]; bx += s_info->bs.x)
		{
			const u32 rel = (gs_offset_bn_nowrap(&source_offset, bx, by) - t->m_base_block) & block_mask;
			const u32 page = rel >> 5;
			int px = -1, py = 0, x, y, ox, oy;
			int part[4];
			if (t->m_base_block + rel > end)
				continue;
			for (y = 0; y < t_info->pgs.y && px < 0; y += t_info->bs.y)
				for (x = 0; x < t_info->pgs.x; x += t_info->bs.x)
					if ((gs_swizzle_bn(&t_info->info, x, y, 0, 1) & 31) == (rel & 31))
					{
						px = x;
						py = y;
						break;
					}
			if (px < 0)
				continue;
			tc_set(part, bx, by, bx + s_info->bs.x, by + s_info->bs.y);
			tc_intersect(part, src_r);
			ox = (int)(page % tbw) * t_info->pgs.x + px - bx;
			oy = (int)(page / tbw) * t_info->pgs.y + py - by;
			part[0] += ox;
			part[1] += oy;
			part[2] += ox;
			part[3] += oy;
			tc_dirty(t, part, rgba);
		}
	return true;
}

/* Indexed host writes address individual bytes of a 32-bit target.
 * Preserve the other bytes instead of uploading their stale CPU mirrors. */
static bool tc_dirty_indexed_bytes(u32 sbp, u32 spsm, u32 sbw, gs_tc_target* t, const int r[4])
{
	const gs_psm_attr* si = &gs_psm[spsm];
	const gs_psm_attr* ti = &gs_psm[t->m_TEX0.PSM];
	gs_offset so, to;
	u8 inverse[64], blocks[32], masks[64];
	u32 block_mask, tbw, end;
	int bx, by, x, y;
	if (spsm != PSMT8 || t->m_TEX0.PSM != PSMCT32 || !sbw || !t->m_TEX0.TBW ||
		(t->m_base_block & 31u) || r[0] < 0 || r[1] < 0)
		return false;
	so = gs_offset_make(&si->info, sbp, sbw, spsm);
	to = gs_offset_make(&ti->info, 0, 1, PSMCT32);
	for (y = 0; y < 8; y++)
		for (x = 0; x < 8; x++)
			inverse[gs_offset_pa(&to, x, y) & 63u] = (u8)(y * 8 + x);
	for (y = 0; y < 32; y += 8)
		for (x = 0; x < 64; x += 8)
			blocks[gs_offset_bn_nowrap(&to, x, y)] = (u8)(y + x / 8);
	block_mask = t->m_block_shift == 15 ? 2u * GS_MAX_BLOCKS - 1u : GS_MAX_BLOCKS - 1u;
	tbw = t->m_TEX0.TBW;
	end = gs_tc_surface_unwrapped_end((const gs_tc_surface*)t);
	for (by = r[1] & ~15; by < r[3]; by += 16)
		for (bx = r[0] & ~15; bx < r[2]; bx += 16)
		{
			const u32 rel = (gs_offset_bn_nowrap(&so, bx, by) - t->m_base_block) & block_mask;
			const u32 page = rel >> 5;
			int ox, oy;
			if (t->m_base_block + rel > end)
				continue;
			ox = (int)(page % tbw) * 64 + (blocks[rel & 31u] & 7) * 8;
			oy = (int)(page / tbw) * 32 + (blocks[rel & 31u] >> 3) * 8;
			/* A complete indexed block overwrites all four bytes of every word. */
			if (bx >= r[0] && by >= r[1] && bx + 16 <= r[2] && by + 16 <= r[3])
			{
				int part[4];
				tc_set(part, ox, oy, ox + 8, oy + 8);
				tc_dirty_valid(t, part, 15u);
				continue;
			}
			memset(masks, 0, sizeof(masks));
			for (y = tc_max(by, r[1]); y < tc_min(by + 16, r[3]); y++)
				for (x = tc_max(bx, r[0]); x < tc_min(bx + 16, r[2]); x++)
				{
					const u32 a = gs_offset_pa(&so, x, y);
					masks[inverse[(a >> 2) & 63u]] |= (u8)(1u << (a & 3u));
				}
			for (y = 0; y < 8; y++)
				for (x = 0; x < 8;)
				{
					const u32 mask = masks[y * 8 + x];
					int part[4], x0 = x++;
					while (x < 8 && masks[y * 8 + x] == mask)
						x++;
					if (!mask)
						continue;
					tc_set(part, ox + x0, oy + y, ox + x, oy + y + 1);
					tc_dirty_valid(t, part, mask);
				}
		}
	return true;
}

void gs_tc_dirty_rect_by_page(u32 sbp, u32 spsm, u32 sbw, gs_tc_target* t, const int src_r[4])
{
	const gs_psm_attr* src_info = &gs_psm[spsm];
	const gs_psm_attr* const dst_info = &gs_psm[t->m_TEX0.PSM];
	const int dst_width = tc_max((int)(t->m_TEX0.TBW * 64), 64);
	const u32 rgba = gs_util_channel_mask(spsm);
	int src_width = tc_max((int)(sbw * 64), 64);
	int in_rect[4];
	u32 target_bp = t->m_base_block;
	int block_offset = (int)sbp - (int)target_bp;
	int src_pg_width, dst_pg_width, page_offset, start_page, horizontal_pages;
	int x_offset = 0, y_offset = 0;
	int adjusted_src_width, adjusted_dst_width;
	bool page_aligned_rect, block_aligned_rect, matched_format, block_matched_format, req_depth_offset;
	bool address_offset, width_okay;

	if (tc_rempty(src_r))
		return;

	if (tc_dirty_indexed_bytes(sbp, spsm, sbw, t, src_r))
		return;

	/* Resolve small cross-type writes before legacy wrapped range tests. */
	if (t->m_block_shift == 15 && src_info->depth != dst_info->depth &&
		tc_dirty_by_block(sbp, spsm, sbw, t, src_r))
		return;

	/* the whole target: all of it dirty */
	if (gs_psm_start_block(sbp, sbw, spsm, src_r[0], src_r[1]) <= t->m_base_block
		&& gs_psm_end_block(sbp, sbw, spsm, src_r[2], src_r[3]) >= gs_tc_surface_unwrapped_end((const gs_tc_surface*)t))
	{
		/* (FIXME: wrong where the valid area is smaller than the dirty
		 * one and a later draw's expansion wants the data: Kamen Rider -
		 * Seigi no Keifu, were depth clears to come here) */
		int valid[4];
		gs_v4i_storeu(valid, *(const gs_vec4i*)(const void*)&t->m_valid);
		tc_dirty(t, valid, rgba);
		return;
	}

	if (tc_dirty_by_block(sbp, spsm, sbw, t, src_r))
		return;

	memcpy(in_rect, src_r, sizeof(in_rect));
	/* Another format: page aligned (block aligned with a block offset),
	 * its pages and blocks then taken over to the target's format */
	if (src_info->bpp != dst_info->bpp)
	{
		const int src_bpp = src_info->bpp;
		int in_pages[4], in_blocks[4], r[4];

		memcpy(r, in_rect, sizeof(r));
		if (block_offset)
			tc_align_out(in_rect, r, src_info->bs);
		else
			tc_align_out(in_rect, r, src_info->pgs);
		tc_set(in_pages, in_rect[0] / src_info->pgs.x, in_rect[1] / src_info->pgs.y, in_rect[2] / src_info->pgs.x,
			in_rect[3] / src_info->pgs.y);
		in_rect[0] -= in_pages[0] * src_info->pgs.x;
		in_rect[1] -= in_pages[1] * src_info->pgs.y;
		in_rect[2] -= in_pages[2] * src_info->pgs.x;
		in_rect[3] -= in_pages[3] * src_info->pgs.y;
		/* at least a block: 8x8 or 16x8 by format (FIXME: 32 and 8-bit
		 * blocks are laid out unlike the others, 8x4 not 4x8, so a game
		 * may get too much invalidated) */
		tc_set(in_blocks, in_rect[0] / src_info->bs.x, in_rect[1] / src_info->bs.y,
			(in_rect[2] + src_info->bs.x - 1) / src_info->bs.x, (in_rect[3] + src_info->bs.y - 1) / src_info->bs.y);

		spsm = t->m_TEX0.PSM;
		src_info = &gs_psm[spsm];
		tc_set(in_rect, in_pages[0] * src_info->pgs.x + in_blocks[0] * src_info->bs.x,
			in_pages[1] * src_info->pgs.y + in_blocks[1] * src_info->bs.y,
			in_pages[2] * src_info->pgs.x + in_blocks[2] * src_info->bs.x,
			in_pages[3] * src_info->pgs.y + in_blocks[3] * src_info->bs.y);
		if (tc_rempty(in_rect))
			return;

		/* (FIXME: a width of 1, 64 pixels, is half a page in memory) */
		if (src_bpp < 16 || dst_info->bpp < 16)
		{
			if (dst_info->bpp >= 16 && !(src_width & 127))
				src_width = tc_max(src_width / 2, 64);
			else if (dst_info->bpp < 16)
				src_width *= 2;
		}
	}

	/* (pages rounded up for the smaller formats, PSMT8 and PSMT4) */
	src_pg_width = tc_max((src_width + (src_info->pgs.x - 1)) / src_info->pgs.x, 1);
	dst_pg_width = tc_max((dst_width + (dst_info->pgs.x - 1)) / dst_info->pgs.x, 1);

	page_offset = block_offset >> 5;
	/* the horizontal offset taken out, put back later */
	start_page = page_offset + (in_rect[0] / src_info->pgs.x) + ((in_rect[1] / src_info->pgs.y) * tc_max(src_width / 64, 1));
	horizontal_pages = start_page % src_pg_width;
	start_page -= horizontal_pages;

	page_aligned_rect = (in_rect[0] & ~(src_info->pgs.x - 1)) == in_rect[0] && (in_rect[1] & ~(src_info->pgs.y - 1)) == in_rect[1]
		&& (in_rect[2] & ~(src_info->pgs.x - 1)) == in_rect[2] && (in_rect[3] & ~(src_info->pgs.y - 1)) == in_rect[3];
	block_aligned_rect = (in_rect[0] & ~(src_info->bs.x - 1)) == in_rect[0] && (in_rect[1] & ~(src_info->bs.y - 1)) == in_rect[1]
		&& (in_rect[2] & ~(src_info->bs.x - 1)) == in_rect[2] && (in_rect[3] & ~(src_info->bs.y - 1)) == in_rect[3];

	/* the page offset first: the largest stride */
	if (page_offset)
	{
		const int inc_vertical_offset = (page_offset / src_pg_width) * src_info->pgs.y;
		const int inc_horizontal_offset = (page_offset % src_pg_width) * src_info->pgs.x;
		int vertical_offset;
		tc_offset_clamp(in_rect, 0, inc_vertical_offset);
		if (inc_horizontal_offset > 0)
		{
			const int max_horizontal_adjust = tc_min(src_width - in_rect[2], inc_horizontal_offset);
			const int h_page_offset = inc_horizontal_offset / src_info->pgs.x;
			tc_offset_clamp(in_rect, max_horizontal_adjust, 0);
			page_offset -= h_page_offset;
			sbp -= (u32)h_page_offset << 5;
			if (max_horizontal_adjust == 0)
				x_offset = inc_horizontal_offset;
		}
		else if (inc_horizontal_offset < 0)
		{
			const int max_horizontal_adjust = tc_min(in_rect[0], -inc_horizontal_offset);
			const int h_page_offset = max_horizontal_adjust / src_info->pgs.x;
			tc_offset_clamp(in_rect, -max_horizontal_adjust, 0);
			page_offset += h_page_offset;
			sbp += (u32)h_page_offset << 5;
		}
		vertical_offset = (inc_vertical_offset / src_info->pgs.y) * src_pg_width;
		page_offset -= vertical_offset;
		if (start_page < 0 && in_rect[0] == 0 && in_rect[1] == 0)
			start_page -= vertical_offset;
		sbp -= (u32)(vertical_offset * GS_BLOCKS_PER_PAGE);
		block_offset = (int)sbp - (int)target_bp;
	}
	if (!x_offset)
		start_page += horizontal_pages;

	matched_format = src_info->bpp == dst_info->bpp;
	block_matched_format = matched_format && block_aligned_rect;
	req_depth_offset = src_info->depth > 0 && !page_aligned_rect;
	address_offset = block_offset > 0;

	/* a block offset left: adjusted to */
	if (block_matched_format && (block_offset || req_depth_offset))
	{
		const int xblocks = (in_rect[2] - in_rect[0]) / src_info->bs.x;
		const int yblocks = (in_rect[3] - in_rect[1]) / src_info->bs.y;
		/* (a block offset not a multiple of 8 is not right here, but FFX
		 * makes a mess without; per block invalidation would do it, for
		 * two blocks there) */
		if ((block_offset > 0 || req_depth_offset) && ((xblocks <= 4 && yblocks <= 2) || req_depth_offset))
		{
			int b2a[2];
			bool offset_found = false;
			for (b2a[0] = 0; !offset_found && b2a[0] < src_width; b2a[0] += offset_found ? 0 : src_info->bs.x)
				for (b2a[1] = 0; b2a[1] < 2048; b2a[1] += src_info->bs.y)
					if (sbp == gs_swizzle_bn(&src_info->info, b2a[0], b2a[1], target_bp, (u32)src_pg_width))
					{
						offset_found = true;
						break;
					}
			if (offset_found)
			{
				if (b2a[0] && b2a[0] + in_rect[2] > src_width)
				{
					if (b2a[0] + in_rect[2] <= dst_width)
						x_offset += b2a[0];
					b2a[0] = 0;
				}
				address_offset = false;
				tc_offset_clamp(in_rect, b2a[0], b2a[1]);
				if (block_offset > 0 && !req_depth_offset)
				{
					sbp = gs_swizzle_bn(&dst_info->info, b2a[0] + x_offset, b2a[1], target_bp, t->m_TEX0.TBW);
					/* the target's bp where the offset is not */
					target_bp = gs_swizzle_bn(&dst_info->info, b2a[0], b2a[1], target_bp, t->m_TEX0.TBW);
				}
			}
		}
		else
			tc_page_align(in_rect, src_info->pgs);
	}

	/* Widths matched in 64 pixels a page for all formats but PSMT8 and 4,
	 * whose pages are half that: the others doubled, so nothing is lost
	 * comparing */
	adjusted_src_width = src_info->bpp >= 16 ? src_width * 2 : src_width;
	adjusted_dst_width = dst_info->bpp >= 16 ? dst_width * 2 : dst_width;
	width_okay = adjusted_src_width == adjusted_dst_width || (in_rect[2] <= dst_width && in_rect[3] <= src_info->pgs.y);

	/* the rectangle as it is, or page by page */
	if ((matched_format || page_aligned_rect || block_matched_format) && width_okay && sbp == target_bp)
		tc_dirty_valid(t, in_rect, rgba);
	else
	{
		const int page_draw = (tc_max(src_info->pgs.x, in_rect[2] - in_rect[0]) + (src_info->pgs.x - 1)) / src_info->pgs.x;
		const int page_skip = src_pg_width - page_draw;
		const int vertical_pages = tc_max(src_info->pgs.y, in_rect[3] - in_rect[1]) / src_info->pgs.y;
		const int horisontal_pages = tc_max(src_info->pgs.x, in_rect[2] - in_rect[0]) / src_info->pgs.x;
		const int totalpages = vertical_pages * horisontal_pages + page_skip * (vertical_pages - 1);
		const bool single_width = page_draw == 1;
		int new_rect[4];
		int page, drawn = 0;

		/* the offset in the page as x and y */
		if (block_offset || req_depth_offset)
		{
			const int block_x = in_rect[0] & (src_info->pgs.x - 1);
			const int block_y = in_rect[1] & (src_info->pgs.y - 1);
			x_offset += block_x;
			y_offset += block_y;
			if (address_offset)
			{
				const int blocks_wide = src_info->pgs.x / src_info->bs.x;
				x_offset += (block_offset % blocks_wide) * src_info->bs.x;
				y_offset += (block_offset / blocks_wide) * src_info->bs.y;
			}
			in_rect[0] -= block_x;
			in_rect[2] -= block_x;
			in_rect[1] -= block_y;
			in_rect[3] -= block_y;
		}

		/* Page aligned: easier. (An offset sbp with target_bp offset too has
		 * had its offset dealt with.) */
		if ((!(sbp & 31) || sbp == target_bp) && !x_offset && (in_rect[2] <= src_width || (in_rect[2] % src_width) == 0)
			&& (!(src_width & (src_info->pgs.x - 1)) || totalpages == 1) && !(in_rect[0] & (src_info->pgs.x - 1)))
		{
			const int end_page = start_page + totalpages;
			const int width = ((totalpages == 1 || single_width) && matched_format) ? in_rect[2] - in_rect[0] : dst_info->pgs.x;
			const int height = (totalpages == 1 && matched_format) ? in_rect[3] - in_rect[1] : dst_info->pgs.y;
			for (page = start_page; page < end_page; page++)
			{
				new_rect[0] = x_offset + (page % dst_pg_width) * dst_info->pgs.x;
				new_rect[2] = new_rect[0] + width;
				new_rect[1] = y_offset + (page / dst_pg_width) * dst_info->pgs.y;
				new_rect[3] = new_rect[1] + height;
				tc_dirty_valid(t, new_rect, rgba);
				if (++drawn == page_draw)
				{
					drawn = 0;
					page += page_skip;
				}
			}
		}
		else
		{
			int offset_pages, new_start_page, end_page, width, height;
			if (in_rect[0] & (dst_info->pgs.x - 1))
			{
				const int rect_off = in_rect[0] & (dst_info->pgs.x - 1);
				in_rect[0] -= rect_off;
				in_rect[2] -= rect_off;
				x_offset += rect_off;
			}
			if (in_rect[1] & (dst_info->pgs.y - 1))
			{
				const int rect_off = in_rect[1] & (dst_info->pgs.y - 1);
				in_rect[1] -= rect_off;
				in_rect[3] -= rect_off;
				y_offset += rect_off;
			}
			offset_pages = x_offset / dst_info->pgs.x;
			new_start_page = offset_pages + start_page;
			end_page = new_start_page + totalpages;
			width = ((totalpages == 1 || single_width) && matched_format) ? in_rect[2] - in_rect[0] : dst_info->pgs.x;
			height = (totalpages == 1 && matched_format) ? in_rect[3] - in_rect[1] : dst_info->pgs.y;
			x_offset -= offset_pages * dst_info->pgs.x;
			for (page = new_start_page; page < end_page; page++)
			{
				int overflow = 0;
				int x_end_pos;
				new_rect[0] = x_offset + (page % dst_pg_width) * dst_info->pgs.x;
				x_end_pos = new_rect[0] + width;
				if (x_end_pos > dst_width)
				{
					overflow = x_end_pos - dst_width;
					x_end_pos = dst_width;
				}
				new_rect[2] = tc_min(x_end_pos, dst_width);
				new_rect[1] = y_offset + (page / dst_pg_width) * dst_info->pgs.y;
				new_rect[3] = new_rect[1] + height;
				tc_dirty_valid(t, new_rect, rgba);
				/* past the row's end: the rest at the next row's start */
				if (overflow)
				{
					tc_set(new_rect, 0, ((page + 1) / dst_pg_width) * dst_info->pgs.y, overflow,
						((page + 1) / dst_pg_width) * dst_info->pgs.y + height);
					tc_dirty_valid(t, new_rect, rgba);
				}
				if (++drawn == page_draw)
				{
					drawn = 0;
					page += page_skip;
				}
			}
		}
	}
}
