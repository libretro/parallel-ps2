/* A draw's texture's source looked up (gs_tc_lookup_source, GSTCSources.h).
 * C89. */
#include <string.h>

#include "GSTCSources.h"
#include "GSTCPaletteSource.h"
#include "GSTCSourceUpdate.h"
#include "GSTCTargetOps.h"
#include "GSTCTargets.h"
#include "GSTCTranslate.h"
#include "GSTCRelayout.h"
#include "../../GSOffset.h"
#include "../../GSOptionEnums.h"
#include "../../GSPsm.h"
#include "../../GSState.h"
#include "../../GSUtil.h"

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))
#define PAGE_MASK (GS_BLOCKS_PER_PAGE - 1)

/* Legacy test/host descriptors need no memory owner just to compare ranges. */
static u32 source_memory_bytes(const gs_tc_sources_env* e, const gs_tc_source_args* a)
{
	return a->physical_base_plus_one ? e->rd->mem->m_vm_bytes : VM_SIZE;
}

static int imax(int a, int b) { return a > b ? a : b; }
static u32 umin(u32 a, u32 b) { return a < b ? a : b; }

static void rect_set(int r[4], int x, int y, int z, int w)
{
	r[0] = x;
	r[1] = y;
	r[2] = z;
	r[3] = w;
}

/* r clamped into b, edge by edge (GSVector4i::rintersect) */
static void rect_isect(int out[4], const int r[4], const int b[4])
{
	int i;
	for (i = 0; i < 4; i++)
	{
		const int lo = b[i & 1], hi = b[2 + (i & 1)];
		const int v = r[i] > lo ? r[i] : lo;
		out[i] = v < hi ? v : hi;
	}
}

static bool rect_eq(const int a[4], const int b[4])
{
	return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

/* a clamped into b is c */
static bool rect_isect_is(const int a[4], const int b[4], const int c[4])
{
	int i[4];
	rect_isect(i, a, b);
	return rect_eq(i, c);
}

static bool rect_empty(const int r[4])
{
	return !(r[0] < r[2] && r[1] < r[3]);
}

/* a clamped into b is empty */
static bool isect_empty(const int a[4], const int b[4])
{
	int i[4];
	rect_isect(i, a, b);
	return rect_empty(i);
}

static bool overlaps(const gs_tc_target* t, u32 bp, u32 bw, u32 psm, const int r[4])
{
	return gs_tc_surface_overlaps((const gs_tc_surface*)t, bp, bw, psm, r);
}

static u32 unwrapped_end(const gs_tc_target* t)
{
	return gs_tc_surface_unwrapped_end((const gs_tc_surface*)t);
}

static void dirty_total(const gs_tc_target* t, int w, int h, int out[4])
{
	gs_v4i_storeu(out, gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, t->m_TEX0.PSM, w, h));
}

static bool valid_bits(gs_tc_target* t, u32 psm, const gs_tc_source_args* a)
{
	return gs_tc_target_has_valid_bits(t, psm, a->req_color, a->req_alpha);
}

static void translate(int out[4], const gs_tc_target* t, u32 bp, u32 psm, u32 bw, const int r[4])
{
	gs_tc_translate_rect_by_page(out, t->m_base_block, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, bp, psm, bw, r, false);
}

/* r's whole pages of psm, in t's pages (page_size) */
static void whole_pages(int r[4], u32 psm, const gs_tc_target* t, const gs_int2 page_size, const gs_int2 dst_page_size)
{
	if (gs_psm[psm].bpp != gs_psm[t->m_TEX0.PSM].bpp)
	{
		rect_set(r, r[0] / page_size.x * dst_page_size.x, r[1] / page_size.y * dst_page_size.y,
			(r[2] + (page_size.x - 1)) / page_size.x * dst_page_size.x,
			(r[3] + (page_size.y - 1)) / page_size.y * dst_page_size.y);
	}
	else
	{
		r[0] &= ~(page_size.x - 1);
		r[1] &= ~(page_size.y - 1);
		r[2] = (r[2] + (page_size.x - 1)) & ~(page_size.x - 1);
		r[3] = (r[3] + (page_size.y - 1)) & ~(page_size.y - 1);
	}
}

/* t out of its list and destroyed, its sources first; the index after it,
 * which the walk steps past (as the C++ loop over the list did) */
static u16 drop(const gs_tc_sources_env* e, gs_fast_list* l, u16 i, gs_tc_target* t)
{
	const u16 next = gs_fast_list_next(l, i);
	gs_tc_invalidate_sources_from_target(t);
	gs_fast_list_erase(l, i);
	e->drop_env->destroy(e->drop_env->ctx, t);
	return next;
}

/* Whether the transfers since the draws wrote what is read, at bp in a
 * format with the read's bits */
static bool uploaded(const gs_tc_sources_env* e, const GIFRegTEX0* TEX0, u32 bp, const int req[4])
{
	const gs_upload_queue* const q = GS_ARRAY_ITEMS(e->transfers, gs_upload_queue);
	const int start_draw = q[e->transfers->count - 1].draw;
	u32 n;
	for (n = (u32)e->transfers->count; n-- > 0;)
	{
		const gs_upload_queue* const it = &q[n];
		int ur[4];
		gs_v4i_storeu(ur, it->rect);
		if (bp == it->blit.DBP && gs_util_has_compatible_bits(it->blit.DPSM, TEX0->PSM) && rect_isect_is(req, ur, req))
			return true;
		/* (the recent draws only) */
		if (start_draw - it->draw > 0)
			break;
	}
	return false;
}

/* The source's alpha from the target it was made from */
static void alpha_from_target(gs_tc_source* src, const GIFRegTEXA* TEXA)
{
	const gs_tc_target* const ft = src->m_from_target;
	src->m_valid_alpha_minmax = true;
	if (src->m_target_direct)
		src->m_scale = ft->m_scale;

	if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
	{
		src->m_alpha_minmax.min = TEXA->AEM ? 0 : TEXA->TA0;
		src->m_alpha_minmax.max = TEXA->TA0;
	}
	else
	{
		src->m_alpha_minmax.min = ft->m_alpha_min;
		src->m_alpha_minmax.max = ft->m_alpha_max;
		if (!src->m_32_bits_fmt)
		{
			const bool using_both = ((src->m_alpha_minmax.min ^ src->m_alpha_minmax.max) & 128) != 0;
			const bool using_ta1 = (src->m_alpha_minmax.max & 128) != 0;
			const int ta0 = TEXA->TA0, ta1 = TEXA->TA1;
			src->m_alpha_minmax.min = TEXA->AEM ? 0 : (using_both ? (ta1 < ta0 ? ta1 : ta0) : (using_ta1 ? ta1 : ta0));
			src->m_alpha_minmax.max = using_both ? (ta1 > ta0 ? ta1 : ta0) : (using_ta1 ? ta1 : ta0);
		}
	}
}

/* What the walk over the render targets settles on */
typedef struct found
{
	gs_tc_target* dst;
	bool found_t;
	bool half_right;
	bool tex_merge_rt;
	int x_offset, y_offset;
	int page_gather;
} found;

static bool newer(const found* f, const gs_tc_target* t)
{
	return !f->found_t || t->m_last_draw > f->dst->m_last_draw;
}

static void take(found* f, gs_tc_target* t, int x, int y)
{
	f->x_offset = x;
	f->y_offset = y;
	f->dst = t;
	f->tex_merge_rt = false;
	f->found_t = true;
}

/* A read based at a block inside a page of the target, kept to that page:
 * the GS adds the block of each texel to the base, so when none of the
 * read's blocks share a bit with the base's block in the page, the read's
 * texels sit in the page at the base block's place, moved by their own.
 * The width of the read does not matter within one page. A sky gradient
 * drawn into half a page and read by its own base is one. Where in t it
 * is, in tx, ty. */
static bool block_in_page(gs_tc_target* t, u32 bp, u32 psm, const int r[4], int* tx, int* ty)
{
	const gs_psm_attr* const info = &gs_psm[psm];
	const gs_int2 pgs = info->pgs, bs = info->bs;
	const u32 boff = (bp - t->m_base_block) & PAGE_MASK;
	const u32 page = (bp - t->m_base_block) >> 5;
	const u32 tbw = t->m_TEX0.TBW > 1u ? (u32)t->m_TEX0.TBW : 1u;
	int ox = -1, oy = 0, x, y;
	bool clear = r[0] >= 0 && r[1] >= 0 && r[2] <= pgs.x && r[3] <= pgs.y;

	for (y = 0; y < pgs.y && ox < 0; y += bs.y)
		for (x = 0; x < pgs.x; x += bs.x)
			if ((gs_swizzle_bn(&info->info, x, y, 0, 1) & PAGE_MASK) == boff)
			{
				ox = x;
				oy = y;
				break;
			}
	for (y = r[1] & ~(bs.y - 1); clear && y < r[3]; y += bs.y)
		for (x = r[0] & ~(bs.x - 1); x < r[2]; x += bs.x)
			if (gs_swizzle_bn(&info->info, x, y, 0, 1) & boff)
			{
				clear = false;
				break;
			}
	if (ox < 0 || !clear)
		return false;
	*tx = (int)((page % tbw) * (u32)pgs.x) + ox;
	*ty = (int)((page / tbw) * (u32)pgs.y) + oy;
	return true;
}

/* in_target (r moved by x, y) inside t and clean there */
static bool clean_in_target(const gs_tc_target* t, const int r[4], int x, int y)
{
	int in_target[4], d[4];
	rect_set(in_target, r[0] + x, r[1] + y, r[2] + x, r[3] + y);
	if (in_target[2] > t->m_unscaled_size.x || in_target[3] > t->m_unscaled_size.y)
		return false;
	if (t->m_dirty.count == 0)
		return true;
	dirty_total(t, t->m_unscaled_size.x, t->m_unscaled_size.y, d);
	return isect_empty(d, in_target);
}

/* How a walk step ends: on to the next target, or the walk done */
enum
{
	NEXT,
	DONE
};

/* The texture inside the target (texture in RT), not at its base: at an
 * offset found by page or by the surfaces' layouts, or behind it by the
 * region clamp's offset (a target ahead of the read), or the targets
 * merged */
static int inside_target(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_region region, gs_tc_target* t,
	const int req_rect[4], const int bbr[4], u32 tex_color_psm, found* f)
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const u32 bp = gs_tc_source_args_base(a), psm = TEX0.PSM, bw = TEX0.TBW;
	const bool ps = a->possible_shuffle;
	int rect[4];
	u32 src_psm = psm;

	memcpy(rect, req_rect, sizeof(rect));
	/* A C16 read of what is a 32-bit shuffle: its size corrected */
	if ((tex_color_psm & 0xF) <= PSMCT24 && (psm & 0x7) == PSMCT16 && ps)
	{
		src_psm = t->m_TEX0.PSM;
		/* (double the width for the shuffle: halved) */
		if ((int)bw == (int)t->m_TEX0.TBW * 2)
		{
			rect[0] /= 2;
			rect[2] /= 2;
		}
		else
		{
			rect[1] /= 2;
			rect[3] /= 2;
		}
	}

	if (bp > t->m_base_block)
	{
		int new_rect[4];
		gs_tc_surface_offset so;
		memcpy(new_rect, ps ? bbr : rect, sizeof(new_rect));
		if (a->linear)
		{
			new_rect[2] -= 1;
			new_rect[3] -= 1;
		}
		/* At a valid offset in the target (Jak's eyes, Xenosaga 3's last
		 * dungeon, The Getaway's pause menu) */
		if (gs_tc_can_translate(bp, bw, src_psm, new_rect, t->m_base_block, t->m_TEX0.PSM, t->m_TEX0.TBW))
		{
			const gs_int2 page_size = gs_psm[t->m_TEX0.PSM].pgs;
			int valid[4];
			if (gs_psm[src_psm].depth == gs_psm[t->m_TEX0.PSM].depth)
			{
				translate(rect, t, bp, src_psm, bw, new_rect);
				rect[0] -= new_rect[0];
				rect[1] -= new_rect[1];
			}
			else
			{
				/* Not page aligned: the whole pages it covers, to be safe */
				whole_pages(new_rect, psm, t, page_size, gs_psm[t->m_TEX0.PSM].pgs);
				translate(rect, t, bp & ~PAGE_MASK, src_psm, bw, new_rect);
				rect[0] -= new_rect[0] & ~(page_size.x - 1);
				rect[1] -= new_rect[1] & ~(page_size.y - 1);
			}

			gs_v4i_storeu(valid, t->m_valid);
			rect_isect(rect, rect, valid);
			if (rect_empty(rect))
				return NEXT;
			if (t->m_dirty.count != 0)
			{
				int d[4];
				dirty_total(t, rect[2], rect[3], d);
				if (rect_isect_is(d, rect, rect))
					return NEXT;
			}
			take(f, t, rect[0], rect[1]);
			return t->m_base_block == a->frame_fbp && ps ? DONE : NEXT;
		}

		so = gs_tc_surface_offset_in_target(e->offsets, bp, bw, src_psm, new_rect, t);
		/* (Beyond Good & Evil's shadow) */
		if (!so.is_valid && gs_tc_surface_wraps((const gs_tc_surface*)t))
			so = gs_tc_surface_offset_in_target(e->offsets, bp + GS_TC_MAX_BP + 0x1, bw, src_psm, new_rect, t);
		if (!so.is_valid)
			return NEXT;
		/* (on: an exact match may follow, a frame drawn inside a frame) */
		take(f, t, so.b2a[0], so.b2a[1]);
		return t->m_base_block == a->frame_fbp && ps ? DONE : NEXT;
	}
	else
	{
		/* Behind the target, the coordinates offset to make up for it,
		 * by about a page, with region clamp at the offset (Tomb Raider:
		 * Underworld, Destroy All Humans): the region's corner is the
		 * target's base. No end block check: they channel shuffle into
		 * targets never drawn to otherwise. */
		const gs_int2 page_size = gs_psm[src_psm].pgs;
		const gs_offset o = gs_offset_make(&gs_psm[src_psm].info, bp, bw, psm);
		const int min_x = gs_tc_region_min_x(region), min_y = gs_tc_region_min_y(region);
		if (bp < t->m_base_block && gs_tc_region_has_x(region) && gs_tc_region_has_y(region) &&
			(min_x & (page_size.x - 1)) == 0 && (min_y & (page_size.y - 1)) == 0 &&
			(gs_offset_bn_nowrap(&o, min_x, min_y) & (source_memory_bytes(e, a) / 256u - 1u)) == t->m_base_block)
		{
			take(f, t, -min_x, -min_y);
			/* Catwoman offsets the frame as well (a page apart) */
			if (e->frame_block(e->ctx) == bp)
			{
				const s32 page_offset = ((s32)t->m_base_block - (s32)bp) >> 5;
				e->offset_draw(e->ctx, page_offset, page_offset, f->x_offset, f->y_offset);
				return DONE;
			}
			return t->m_base_block == a->frame_fbp && ps ? DONE : NEXT;
		}
		/* Guitar Hero III's crowd textures, merged */
		if (e->tex_in_rt >= GS_TEXINRT_MERGE_TARGETS && !f->tex_merge_rt)
		{
			f->dst = t;
			f->x_offset = 0;
			f->y_offset = 0;
			f->tex_merge_rt = true;
			/* (one inside is better) */
			f->found_t = false;
			return t->m_base_block == a->frame_fbp && ps ? DONE : NEXT;
		}
	}
	return NEXT;
}

/* The render targets walked for the texture: the target it is read from,
 * with where, in f */
static void walk_targets(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_region region,
	const int req_rect[4], const int bbr[4], found* f)
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const u32 bp = gs_tc_source_args_base(a), psm = TEX0.PSM, bw = TEX0.TBW;
	const bool ps = a->possible_shuffle;
	const int* const r = a->r;
	const gs_psm_attr* const psm_s = &gs_psm[psm];
	gs_fast_list* const l = e->lists[GS_TC_RENDER_TARGET];
	u16 i;

	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		const gs_psm_attr* const tpsm = &gs_psm[t->m_TEX0.PSM];
		bool width_match, rect_clean, tex_overlaps, real_fmt_match, overlapping_dirty, t_clean, can_convert;
		u32 t_psm, color_psm, tex_color_psm;

		if (!t->m_used)
			continue;

		/* A block-offset base is unlikely to be a target, but a HW move
		 * makes them (Baldur's Gate: Dark Alliance; not Tomb Raider:
		 * Legend's offset). A read at a block inside a page of a
		 * page-aligned target, kept to that page, is looked at below. */
		if (((bp & PAGE_MASK) != (t->m_base_block & PAGE_MASK)) && (bp & PAGE_MASK) &&
			!((t->m_base_block & PAGE_MASK) == 0 && psm == t->m_TEX0.PSM && psm_s->bpp == 32 && !ps && req_rect[0] >= 0 &&
				req_rect[1] >= 0 && req_rect[2] <= psm_s->pgs.x && req_rect[3] <= psm_s->pgs.y))
			continue;

		/* Without the CPU conversion, a 4-bit read only looks at a 32-bit
		 * target holding the texture's first page */
		if (psm == PSMT4 && !e->cpu_fb_conversion &&
			(tpsm->bpp != 32 || bp < t->m_base_block || bp >= unwrapped_end(t) || ((bp - t->m_base_block) & PAGE_MASK)))
			continue;

		/* What is needed there, and not where an offset target already
		 * found is more likely (Tomb Raider: Legend, Project Snowblind) */
		if (!overlaps(t, bp, bw, psm, bbr) ||
			(f->found_t && f->dst->m_base_block >= bp && (gs_state_n - f->dst->m_last_draw) < (gs_state_n - t->m_last_draw)))
			continue;

		width_match = (imax(64, (int)(bw * 64u)) >> psm_s->info.page_shift_x) ==
		              (imax(64, (int)(t->m_TEX0.TBW * 64u)) >> tpsm->info.page_shift_x);

		/* Its base written by the EE since the draws: no use */
		if (bp == t->m_base_block && t->m_dirty.count != 0 && gs_util_channel_mask(psm) == gs_util_channel_mask(t->m_TEX0.PSM) &&
			e->transfers->count > 0)
		{
			int total[4], valid[4];
			dirty_total(t, t->m_unscaled_size.x, t->m_unscaled_size.y, total);
			gs_v4i_storeu(valid, t->m_valid);
			if (!ps && !(gs_psm[TEX0.PSM].bpp == 16 && tpsm->bpp == 32) && !width_match && !rect_eq(total, valid) &&
				uploaded(e, &TEX0, bp, req_rect))
			{
				i = drop(e, l, i, t);
				continue;
			}
		}

		/* MGS3's blue cloud: a target drawn as 32 bits, then as 24 bits, its
		 * alpha read as an index. One with its alpha is 32 bits; one drawn
		 * with alpha masked has none. */
		t_psm = (t->m_valid_alpha_low | t->m_valid_alpha_high) ? (u32)(t->m_TEX0.PSM & ~0x1)
		                                                        : (t->m_TEX0.PSM == PSMCT32 ? (u32)PSMCT24 : t->m_TEX0.PSM);
		rect_clean = gs_util_has_same_swizzle_bits(psm, t_psm) || (t_psm == PSMCT32 && psm_s->bpp == 16 && ps);
		tex_overlaps = bp >= t->m_base_block && bp < unwrapped_end(t);
		real_fmt_match = (psm_s->trbpp == 16) == (t->m_32_bits_fmt == false);
		if (rect_clean && tex_overlaps && t->m_dirty.count != 0 && width_match)
		{
			const u32 channel_mask = gs_util_channel_mask(psm);
			int new_rect[4];
			bool partial = false;
			u32 channels, k;

			memcpy(new_rect, req_rect, sizeof(new_rect));
			if (a->linear)
			{
				new_rect[2] -= 1;
				new_rect[3] -= 1;
			}
			/* Compatible and page aligned: by page, quicker, and right
			 * where surface offsets are wrong (PSMT8H at 0x1c80 of a C32
			 * at 0x1d80, 0,128 -> 128,256: 0,0 -> 128,128, not 0,128 ->
			 * 128,128) */
			if (bp > t->m_base_block)
			{
				if (gs_tc_can_translate(bp, bw, psm, new_rect, t->m_base_block, t->m_TEX0.PSM, t->m_TEX0.TBW))
				{
					static const int zero[4] = {0, 0, 0, 0};
					if (psm_s->depth == tpsm->depth)
						translate(new_rect, t, bp, psm, bw, new_rect);
					else
					{
						whole_pages(new_rect, psm, t, tpsm->pgs, psm_s->pgs);
						translate(new_rect, t, bp & ~PAGE_MASK, psm, bw, new_rect);
					}
					rect_clean = !rect_eq(new_rect, zero);
				}
				else
				{
					gs_tc_area aa, ab;
					gs_tc_surface_offset so;
					aa.psm = psm;
					aa.bp = bp;
					aa.bw = bw;
					memcpy(aa.rect, new_rect, sizeof(aa.rect));
					ab.psm = t->m_TEX0.PSM;
					ab.bp = t->m_base_block;
					ab.bw = t->m_TEX0.TBW;
					gs_v4i_storeu(ab.rect, t->m_valid);
					so = gs_tc_surface_offset_find(e->offsets, &aa, &ab);
					if (so.is_valid)
						memcpy(new_rect, so.b2a, sizeof(new_rect));
				}
			}

			if (rect_clean)
				for (k = 0; k < t->m_dirty.count; k++)
				{
					int dr[4];
					gs_v4i_storeu(dr, gs_dirty_rect_get(&t->m_dirty.items[k], t->m_TEX0.PSM, 1));
					if (!isect_empty(dr, new_rect))
					{
						rect_clean = false;
						partial |= !rect_isect_is(new_rect, dr, new_rect) || rect_eq(dr, new_rect);
						break;
					}
				}

			channels = gs_dirty_channels(t->m_dirty.items, t->m_dirty.count) & channel_mask;

			/* Read from the target: big enough */
			if (!ps && gs_util_has_compatible_bits(psm, t->m_TEX0.PSM) && real_fmt_match && overlaps(t, bp, bw, psm, new_rect))
				gs_tc_resize_target(t, new_rect, bp, psm, bw);
			/* Some channels dirty, or part of the rect: brought up to date */
			if ((channels & channel_mask) != channel_mask || partial)
			{
				e->update_target(t);
				rect_clean = true;
			}
		}
		else
		{
			rect_clean = t->m_dirty.count == 0;
			if (!ps && a->frame_fbp != t->m_base_block && rect_clean && bp == t->m_base_block &&
				gs_util_has_compatible_bits(psm, t->m_TEX0.PSM) && width_match && real_fmt_match && !f->tex_merge_rt &&
				overlaps(t, bp, bw, psm, req_rect))
				gs_tc_resize_target(t, req_rect, bp, psm, bw);
		}

		/* Inside the target at another width, straddling its rows: probably
		 * a bad overlapping target */
		if (t->m_base_block != a->frame_fbp && !ps && bp > t->m_base_block && overlaps(t, bp, bw, psm, req_rect) &&
			gs_util_channel_mask(psm) == gs_util_channel_mask(t->m_TEX0.PSM) && !width_match)
		{
			int new_rect[4];
			const int page_offset = ((int)bp - (int)t->m_base_block) >> 5;
			int start_page, src_page_width, dst_page_width;
			memcpy(new_rect, req_rect, sizeof(new_rect));
			if (a->linear)
			{
				new_rect[2] -= 1;
				new_rect[3] -= 1;
			}
			start_page = page_offset + (new_rect[0] / psm_s->pgs.x) + ((new_rect[1] / psm_s->pgs.y) * imax((int)bw, 1));
			src_page_width = imax((int)((bw * 64) / (u32)psm_s->pgs.x), 1);
			dst_page_width = imax((int)((t->m_TEX0.TBW * 64u) / (u32)tpsm->pgs.x), 1);
			if (((start_page % dst_page_width) + src_page_width) > dst_page_width)
			{
				const u32 read_start = gs_psm_start_block_for_memory(bp, bw, psm, new_rect[0], new_rect[1], source_memory_bytes(e, a));
				const u32 read_end = gs_psm_end_block_for_memory(bp, bw, psm, new_rect[2], new_rect[3], source_memory_bytes(e, a));
				if (read_start > t->m_base_block && read_end < t->m_end_block)
				{
					i = drop(e, l, i, t);
					continue;
				}
			}
		}

		overlapping_dirty = true;
		if (!rect_clean)
		{
			const u32 read_start = gs_psm_start_block_for_memory(bp, bw, psm, bbr[0], bbr[1], source_memory_bytes(e, a));
			const u32 read_end = gs_psm_end_block_unwrapped_for_memory(bp, bw, psm, bbr[2], bbr[3], source_memory_bytes(e, a));
			int d[4];
			u32 dirty_start, dirty_end;
			dirty_total(t, t->m_unscaled_size.x, t->m_unscaled_size.y, d);
			dirty_start = gs_psm_start_block_for_memory(t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM, d[0], d[1], source_memory_bytes(e, a));
			dirty_end = gs_psm_end_block_unwrapped_for_memory(t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM, d[2], d[3], source_memory_bytes(e, a));
			overlapping_dirty = read_start <= dirty_end && read_end >= dirty_start;
			if (overlapping_dirty && (psm == PSMT8 || psm == PSMT4))
				continue;
		}

		t_clean = ((gs_dirty_channels(t->m_dirty.items, t->m_dirty.count) & gs_util_channel_mask(psm)) == 0) || rect_clean;
		color_psm = ((psm & 0x30) == 0x30) ? (psm & ~0x30u) : psm;
		tex_color_psm = ((t->m_TEX0.PSM & 0x30) == 0x30) ? (t->m_TEX0.PSM & ~0x30u) : t->m_TEX0.PSM;
		can_convert = (gs_util_has_compatible_bits(psm, t_psm) && ((bw == t->m_TEX0.TBW) || (bw <= 1 && req_rect[3] <= psm_s->pgs.y))) ||
		              (ps && ((bw == t->m_TEX0.TBW) || (bw == (u32)(t->m_TEX0.TBW * 2) || bw <= 2)) && tpsm->bpp == 32);

		if (t->m_was_dst_matched)
		{
			/* Not needing alpha, or the alpha valid: the RGB from depth */
			const bool any_alpha = (t->m_valid_alpha_low || t->m_valid_alpha_high);
			const bool indexed_format = psm_s->trbpp < 16;
			const bool alpha_ok = (!indexed_format && (!a->req_alpha || a->req_alpha == any_alpha)) || (indexed_format && any_alpha);
			if (((!indexed_format && a->req_color) || (psm == PSMT8 || psm == PSMT4)) && alpha_ok && !t->m_valid_rgb)
			{
				gs_fast_list* const ds = e->lists[GS_TC_DEPTH_STENCIL];
				u16 j;
				for (j = gs_fast_list_first(ds); j; j = gs_fast_list_next(ds, j))
				{
					gs_tc_target* const dm = TC_ITEM(ds, j);
					if (dm->m_base_block != t->m_base_block || !dm->m_valid_rgb)
						continue;
					/* (none to copy to: what is valid is read back) */
					gs_tc_copy_rgb_from_depth(t, dm, e->update_target, e->target_memory, e->heights);
					t->m_valid_rgb = true;
					break;
				}
			}
		}

		/* A match, unless one was already found in the target */
		if (((!t_clean && can_convert) || t_clean || !overlapping_dirty) && gs_util_has_shared_bits_bp(bp, psm, t->m_base_block, t_psm))
		{
			if (f->found_t && (bw != t->m_TEX0.TBW || t->m_TEX0.PSM != psm))
				continue;

			/* 4 and 8-bit reads converted on the CPU, slow but right at any
			 * scale and on any device (Stuntman reads 4 bits; Harry Potter's
			 * corner cases): what was drawn is read back first, and retired
			 * once it is in local memory */
			if (e->cpu_fb_conversion && (psm == PSMT4 || psm == PSMT8))
			{
				int drawn[4];
				gs_v4i_storeu(drawn, t->m_drawn_since_read);
				if (!rect_empty(drawn))
				{
					gs_tc_target_rt_alpha(t, false);
					if (gs_tc_read(e->rb, t, drawn))
						t->m_drawn_since_read = gs_v4i_set4(0, 0, 0, 0);
				}
			}
			else
			{
				const bool outside_target = !overlaps(t, bp, bw, psm, r);

				/* (no shader for these: an 8-bit view of a 32-bit target,
				 * a 4-bit one from its first page) */
				if (!ps && TEX0.PSM == PSMT8 && (tpsm->bpp != 32 || outside_target))
					continue;
				if (TEX0.PSM == PSMT4 && (ps || tpsm->bpp != 32 || outside_target || bp != t->m_base_block))
					continue;

				if (!valid_bits(t, psm, a) && !(ps && psm_s->bpp == 16 && tpsm->bpp == 32) &&
					!(ps && psm == PSMT8 && tpsm->bpp == 32 && t->m_valid_rgb))
					continue;

				f->dst = t;
				f->found_t = true;
				f->x_offset = 0;
				f->y_offset = 0;
				/* At the target's base in its format at another width: its
				 * pages where its width put them, the first row its own and
				 * any past it gathered (a frame halved into two page columns
				 * read back at half the width). The last draw laid the pages
				 * out at the target's width. A 16-bit target's pages read as
				 * 16 bits are its own whatever the draw, so a shuffle (of a
				 * 32-bit target) does not stop it. */
				f->page_gather = (bp == t->m_base_block && psm == t->m_TEX0.PSM && bw != t->m_TEX0.TBW && bw > 0 &&
				                     t->m_drawn_at_width && psm_s->bpp >= 16 && (!ps || !t->m_32_bits_fmt) &&
				                     ((r[3] - 1) / psm_s->pgs.y > 0 ||
				                         (gs_tc_read_end_x(bw, psm, r) - 1) / psm_s->pgs.x >= (int)t->m_TEX0.TBW) &&
				                     gs_tc_pages_in_target(t, bp, bw, psm, r)) ? 1 : 0;

				if (e->tex_in_rt >= GS_TEXINRT_MERGE_TARGETS &&
					gs_psm_end_block_unwrapped_for_memory(bp, bw, psm, req_rect[2], req_rect[3], source_memory_bytes(e, a)) > f->dst->m_end_block)
					continue;
				f->tex_merge_rt = false;
				return;
			}
		}
		/* Half the render target down (the Snowblind engine): a page is 64
		 * pixels wide, so TBW/2 pages of 8KB are 0x10 blocks a TBW. (The
		 * 4-bit conversion reads from a page, not a half.) */
		else if (t->m_TEX0.TBW >= 16 && gs_util_has_shared_bits_bp(bp, psm, t->m_base_block + t->m_TEX0.TBW * 0x10u, t->m_TEX0.PSM) &&
			(psm != PSMT4 || e->cpu_fb_conversion))
		{
			if (!valid_bits(t, psm, a) && !(ps && psm_s->bpp == 16 && tpsm->bpp == 32))
				continue;
			f->half_right = true;
			take(f, t, 0, 0);
			return;
		}
		/* Pages of the target at its own layout through another base: the
		 * rect's first page is one of the target's, the offset its texel.
		 * Ridge Racer V reads its lamp glows through the display buffer's
		 * address page rows down (the base before the target); Haunting
		 * Ground reads each half of a half-height glow buffer by its own
		 * base (inside). */
		else if (bp != t->m_base_block && psm == t->m_TEX0.PSM && bw == t->m_TEX0.TBW && bw > 0 && psm_s->bpp == 32 &&
			t->m_age <= 1 && newer(f, t))
		{
			const gs_int2 pgs = psm_s->pgs;
			const gs_offset o = gs_offset_make(&psm_s->info, bp, bw, psm);
			const int page_x = r[0] & ~(pgs.x - 1);
			const int page_y = r[1] & ~(pgs.y - 1);
			const u32 rect_bp = page_y >= 0 && page_x >= 0 ? (gs_offset_bn_nowrap(&o, page_x, page_y) & (source_memory_bytes(e, a) / 256u - 1u)) : 0;
			u32 page;
			int tx, ty;
			if (rect_bp < t->m_base_block || rect_bp >= unwrapped_end(t) || ((rect_bp - t->m_base_block) & PAGE_MASK))
				continue;
			if (!valid_bits(t, psm, a))
				continue;
			page = (rect_bp - t->m_base_block) >> 5;
			tx = (int)((page % bw) * (u32)pgs.x) - page_x;
			ty = (int)((page / bw) * (u32)pgs.y) - page_y;
			if (!clean_in_target(t, r, tx, ty))
				continue;
			take(f, t, tx, ty);
			f->page_gather = 0;
		}
		else if (bp > t->m_base_block && bp < unwrapped_end(t) && psm == t->m_TEX0.PSM && ((bp - t->m_base_block) & PAGE_MASK) != 0 &&
			psm_s->bpp == 32 && t->m_age <= 1 && newer(f, t) && !ps)
		{
			int tx, ty;
			if (!block_in_page(t, bp, psm, r, &tx, &ty))
				continue;
			if (!valid_bits(t, psm, a))
				continue;
			if (!clean_in_target(t, r, tx, ty))
				continue;
			take(f, t, tx, ty);
			f->page_gather = 0;
		}
		/* Pages of the target at another width: page n of the read is a
		 * page of the target where its width put it, gathered at the
		 * read's width (a bloom pyramid drawn two pages wide, read back a
		 * page wide a level at a time) */
		else if (bp != t->m_base_block && psm == t->m_TEX0.PSM && bw != t->m_TEX0.TBW && bw > 0 && psm_s->bpp >= 16 &&
			(!ps || !t->m_32_bits_fmt) && t->m_age <= 1 && newer(f, t) && gs_tc_pages_in_target(t, bp, bw, psm, r))
		{
			if (!valid_bits(t, psm, a))
				continue;
			take(f, t, 0, 0);
			f->page_gather = 1;
		}
		/* Inside the target (not before it: a source is not grown
		 * backwards, all of it comes from the target; Guitar Hero 3), for
		 * channel shuffles and lookups not indexed */
		else if (e->tex_in_rt >= GS_TEXINRT_INSIDE_TARGETS &&
			(gs_psm[color_psm].bpp >= 16 || (ps && gs_psm[color_psm].bpp == 8 && tpsm->bpp == 32)) && t->m_age <= 1 &&
			newer(f, t) && gs_tc_can_translate(bp, bw, psm, bbr, t->m_base_block, t->m_TEX0.PSM, t->m_TEX0.TBW))
		{
			if (!valid_bits(t, psm, a) && !(ps && psm_s->bpp == 16 && tpsm->bpp == 32))
				continue;
			if (inside_target(e, a, region, t, req_rect, bbr, tex_color_psm, f) == DONE)
				return;
		}
		/* An 8-bit read of a page inside a 32-bit target: the indexed
		 * conversion works in page addresses, and needs only the page the
		 * texture starts on. A 4-bit read the same, where the device can. */
		else if (!e->cpu_fb_conversion && (psm == PSMT8 || (psm == PSMT4 && !ps && e->indexed4)) && tpsm->bpp == 32 &&
			bp > t->m_base_block && bp < unwrapped_end(t) && ((bp - t->m_base_block) & PAGE_MASK) == 0 && t->m_age <= 1 &&
			newer(f, t))
		{
			const u32 pgw = t->m_TEX0.TBW > 1u ? (u32)t->m_TEX0.TBW : 1u;
			const u32 first_page = (bp - t->m_base_block) >> 5;
			const u32 last_page =
				(umin(gs_psm_end_block_unwrapped_for_memory(bp, bw, psm, req_rect[2], req_rect[3], source_memory_bytes(e, a)), unwrapped_end(t)) - t->m_base_block) >> 5;
			int pages_rect[4];
			/* (a shuffle fetches a colour channel: the alpha need not be) */
			if (ps ? !t->m_valid_rgb : !valid_bits(t, psm, a))
				continue;
			rect_set(pages_rect, 0, (int)((first_page / pgw) * 32), (int)(pgw * 64), (int)((last_page / pgw + 1) * 32));
			if (t->m_dirty.count != 0)
			{
				int d[4];
				dirty_total(t, t->m_unscaled_size.x, t->m_unscaled_size.y, d);
				if (!isect_empty(d, pages_rect))
					continue;
			}
			take(f, t, (int)((first_page % pgw) * 64), (int)((first_page / pgw) * 32));
		}
	}
}

/* A depth buffer read as colour (God of War): the pixels scrambled, but
 * fetched as depth when it holds the read, rather than made and rescaled
 * (only this frame's: postprocessing, likely). Arc the Lad finds the
 * wrong one here. */
static gs_tc_source* depth_as_colour(const gs_tc_sources_env* e, const gs_tc_source_args* a, const int req_rect[4])
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const u32 bp = gs_tc_source_args_base(a), psm = TEX0.PSM, bw = TEX0.TBW;
	const gs_psm_attr* const psm_s = &gs_psm[psm];
	gs_fast_list* const ds = e->lists[GS_TC_DEPTH_STENCIL];
	gs_tc_source_args da = *a;
	int new_rect[4];
	u16 i;

	/* (the texture's min/max is past it, sometimes) */
	memcpy(new_rect, req_rect, sizeof(new_rect));
	new_rect[2] -= 2;
	new_rect[3] -= 2;
	memcpy(da.r, req_rect, sizeof(da.r));
	for (i = gs_fast_list_first(ds); i; i = gs_fast_list_next(ds, i))
	{
		gs_tc_target* const t = TC_ITEM(ds, i);
		gs_tc_source* src;
		bool as_colour;
		if (t->m_age > 1 || !t->m_used || t->m_dirty.count != 0 || !gs_util_has_shared_bits(psm, t->m_TEX0.PSM) ||
			!gs_tc_surface_inside((const gs_tc_surface*)t, bp, bw, psm, new_rect))
			continue;
		if (psm_s->bpp > 8)
		{
			/* (in the depth format) */
			da.TEX0.U32[0] = TEX0.U32[0] | (0x30u << 20u);
			da.TEX0.U32[1] = TEX0.U32[1];
			src = gs_tc_lookup_depth_source(e, &da, false, false, &as_colour);
		}
		else
		{
			/* (no 4-bit view of a depth buffer) */
			if ((!a->possible_shuffle && TEX0.PSM == PSMT8 && gs_psm[t->m_TEX0.PSM].bpp != 32) ||
				(TEX0.PSM == PSMT4 && !e->cpu_fb_conversion))
				continue;
			src = gs_tc_lookup_depth_source(e, &da, false, true, &as_colour);
		}
		if (src)
		{
			/* (its palette, for the GPU's conversion) */
			if (TEX0.PSM == PSMT8H)
				gs_tc_source_attach_palette(src, e->palettes, e->clut, psm_s->pal, true, true);
			return src;
		}
	}
	return NULL;
}

gs_tc_source* gs_tc_lookup_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_color)
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const gs_psm_attr* const psm_s = &gs_psm[TEX0.PSM];
	void* const gpu_clut = psm_s->pal > 0 ? e->gpu_clut : NULL;
	const gs_tc_region region = gs_tc_region_create(TEX0, a->CLAMP);
	const u32 bp = gs_tc_source_args_base(a);
	const u32 lookup_page = (bp >> 5) % GS_MAX_PAGES;
	int lod[2];
	bool fixed;
	gs_tc_source* src = NULL;
	found f;

	/* A TW/TH past 10 with no region: rubbish */
	if ((TEX0.TW > 10 && !gs_tc_region_has_x(region)) || (TEX0.TH > 10 && !gs_tc_region_has_y(region)))
		return NULL;

	lod[0] = a->lod ? a->lod[0] : 0;
	lod[1] = a->lod ? a->lod[1] : 0;
	fixed = gs_tc_region_fixed(region, 1 << TEX0.TW, 1 << TEX0.TH);
	/* (a region's texture may be in another page: there first) */
	if (gs_tc_region_min_x(region) != 0 || gs_tc_region_min_y(region) != 0)
	{
		const gs_offset o = gs_offset_make(&psm_s->info, bp, TEX0.TBW, TEX0.PSM);
		const u32 region_page = (gs_offset_bn_nowrap(&o, gs_tc_region_min_x(region), gs_tc_region_min_y(region)) >> 5) % GS_MAX_PAGES;
		if (lookup_page != region_page)
			src = gs_tc_find_source_at(&e->src->map[region_page], &TEX0, &a->TEXA, e->clut, gpu_clut, lod, region, fixed, bp);
	}
	if (!src)
		src = gs_tc_find_source_at(&e->src->map[lookup_page], &TEX0, &a->TEXA, e->clut, gpu_clut, lod, region, fixed, bp);

	/* (past the end of the target it came from: merged instead) */
	if (src && src->m_from_target && e->tex_in_rt >= GS_TEXINRT_MERGE_TARGETS &&
		gs_psm_end_block_unwrapped_for_memory(bp, TEX0.TBW, TEX0.PSM, a->r[2], a->r[3], source_memory_bytes(e, a)) > src->m_from_target->m_end_block)
	{
		gs_tc_source_map_remove_at(e->src, src, e->src_destroy);
		src = NULL;
	}

	memset(&f, 0, sizeof(f));
#ifdef DISABLE_HW_TEXTURE_CACHE
	if (0)
#else
	/* A 4-bit read looks at the targets only where something can make the
	 * 4-bit view of one: the CPU conversion, or a device whose indexed
	 * conversion has the PSMT4 layout */
	if (!src && (e->cpu_fb_conversion || TEX0.PSM != PSMT4 || e->indexed4))
#endif
	{
		int req_rect[4], bbr[4];
		/* The read from the start of the space (an offset read area) */
		memcpy(req_rect, a->r, sizeof(req_rect));
		req_rect[0] = gs_tc_region_has_x(region) ? gs_tc_region_min_x(region) : 0;
		req_rect[1] = gs_tc_region_has_y(region) ? gs_tc_region_min_y(region) : 0;
		/* Up to the next block boundary, for bilinear and inclusive rects */
		memcpy(bbr, req_rect, sizeof(bbr));
		bbr[2] = imax(req_rect[0] + 1, (bbr[2] + (psm_s->bs.x - 2)) & ~(psm_s->bs.x - 1));
		bbr[3] = imax(req_rect[1] + 1, (bbr[3] + (psm_s->bs.y - 2)) & ~(psm_s->bs.y - 1));

		walk_targets(e, a, region, req_rect, bbr, &f);

		if (!f.found_t && !f.dst && !e->no_depth && is_color)
		{
			src = depth_as_colour(e, a, req_rect);
			if (src)
				return src;
		}

		if (f.tex_merge_rt)
			src = a->physical_base_plus_one ?
					  gs_tc_create_merged_source_at(e, TEX0, a->TEXA, region, f.dst->m_scale, bp) :
					  gs_tc_create_merged_source(e, TEX0, a->TEXA, region, f.dst->m_scale);
	}

	if (!src)
	{
		src = gs_tc_create_source(e, a, f.dst, f.half_right, f.x_offset, f.y_offset, f.page_gather, region, gpu_clut);
		if (!src)
			return NULL;
	}
	else
	{
		/* An old one from a target, not a palette: the alpha up to date
		 * (it changes draw to draw in 16/24-bit formats); merged targets
		 * do not link */
		if (!src->m_palette && src->m_target && src->m_from_target)
			alpha_from_target(src, &a->TEXA);

		if (gpu_clut)
			gs_tc_source_attach_gpu_clut(src, (GS_TC_TEX*)gpu_clut);
		else if (src->m_palette && (!src->m_palette_obj || !gs_tc_source_clut_match(src, e->clut, psm_s->pal)))
			gs_tc_source_attach_palette(src, e->palettes, e->clut, psm_s->pal, true, true);
	}

	gs_tc_source_update(src, a->r, 0, e->rd);
	return src;
}
