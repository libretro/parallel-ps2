/* See GSTCInvalidate.h. C89. */
#include <string.h>

#include "GSTCInvalidate.h"
#include "GSTCTranslate.h"
#include "GSTCRelayout.h"
#include "../../GSLocalMemoryMaps.h"
#include "../../GSLocalMemory.h"
#include "../../GSOffset.h"
#include "../../GSOptionEnums.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))
#define SRC_ITEM(l, i) (*(gs_tc_source**)gs_fast_list_data((l), (i)))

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

static bool rect_zero(const int r[4])
{
	return !r[0] && !r[1] && !r[2] && !r[3];
}

/* The pages of r in a buffer, each once, until fn answers false */
typedef bool (*page_fn)(void* ctx, u32 page);
static void each_page(u32 bp, u32 bw, u32 psm, const int r[4], page_fn fn, void* ctx)
{
	const gs_offset o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	gs_page_looper l;
	gs_page_rows rows;
	u32 start, end, pos;

	gs_offset_page_looper(&l, &o, r[0], r[1], r[2], r[3]);
	gs_page_rows_init(&rows, &l);
	if (l.slow)
	{
		u32 touched[GS_MAX_PAGES / 32];
		memset(touched, 0, sizeof(touched));
		while (gs_page_rows_next(&rows, &start, &end))
			for (pos = start; pos < end; pos++)
			{
				const u32 page = pos % GS_MAX_PAGES;
				const u32 idx = page / 32, mask = 1u << (page % 32);
				if (touched[idx] & mask)
					continue;
				if (!fn(ctx, page))
					return;
				touched[idx] |= mask;
			}
	}
	else
	{
		while (gs_page_rows_next(&rows, &start, &end))
			for (pos = start; pos < end; pos++)
				if (!fn(ctx, pos % GS_MAX_PAGES))
					return;
	}
}

/* The bits of a 32-bit word a read in this format takes */
static u32 psm_word_bits(u32 psm)
{
	switch (psm)
	{
		case PSMT8H:
			return 0xff000000u;
		case PSMT4HL:
			return 0x0f000000u;
		case PSMT4HH:
			return 0xf0000000u;
		case PSMCT24:
		case PSMZ24:
			return 0x00ffffffu;
		default:
			return 0xffffffffu;
	}
}

/* A 32-bit draw whose frame mask keeps every bit a source reads leaves
 * that source as it was: a depth clear drawn through a CT32 frame with
 * the alpha byte masked, say, over the 8H texture living in that byte. */
static bool write_leaves_source(u32 write_psm, u32 fbmsk, u32 src_psm)
{
	u32 bits;
	if (fbmsk == 0 || gs_psm[write_psm].trbpp != 32)
		return false;
	bits = psm_word_bits(src_psm);
	return (fbmsk & bits) == bits;
}

/* The sources of a page at bp (or of a half-target block) the write
 * shares bits with go */
static void drop_sources_at(const gs_tc_invalidate_env* e, u32 page, u32 bp, u32 psm, u32 fbmsk, bool from_target)
{
	gs_fast_list* const l = &e->src->map[page];
	u16 i = gs_fast_list_first(l);
	while (i)
	{
		gs_tc_source* const s = SRC_ITEM(l, i);
		i = gs_fast_list_next(l, i);
		if (write_leaves_source(psm, fbmsk, s->m_TEX0.PSM))
			continue;
		if (gs_util_has_shared_bits_bp(bp, psm, s->m_base_block, s->m_TEX0.PSM) ||
			(from_target && gs_util_has_shared_bits_bp(bp, psm, s->m_from_target_TEX0.TBP0, s->m_TEX0.PSM) && s->m_target))
			gs_tc_source_map_remove_at(e->src, s, e->src_destroy);
	}
}

typedef struct write_pages
{
	const gs_tc_invalidate_env* e;
	u32 bp, bw, psm, fbmsk;
	const int* rect;
} write_pages;

/* A page written: its sources' tiles there invalid, or they go */
static bool write_page(void* ctx, u32 page)
{
	const write_pages* const w = (const write_pages*)ctx;
	const gs_tc_invalidate_env* const e = w->e;
	gs_fast_list* const l = &e->src->map[page];
	u16 i = gs_fast_list_first(l);

	while (i)
	{
		gs_tc_source* const s = SRC_ITEM(l, i);
		i = gs_fast_list_next(l, i);

		if (write_leaves_source(w->psm, w->fbmsk, s->m_TEX0.PSM))
			continue;
		if (!gs_util_has_shared_bits(w->psm, s->m_TEX0.PSM))
			continue;
		if (!s->m_target)
		{
			/* (no point keeping an invalidated one with the hash cache: it
			 * is hashed again and made from the cached texture) */
			if (s->m_from_hash_cache || (e->partial_off && s->m_repeating))
				gs_tc_source_map_remove_at(e->src, s, e->src_destroy);
			else
			{
				u32* const valid = s->m_valid;
				if (s->m_valid_init && !gs_tc_can_preload_size(s->m_TEX0.TW, s->m_TEX0.TH, e->preloading))
				{
					if (s->m_repeating && !s->m_p2t)
						memset(valid, 0, sizeof(s->m_valid)); /* (no tile map: every tile) */
					else if (s->m_repeating)
					{
						/* (a hot path: Snowblind engine games) */
						const gs_int2* k = s->m_p2t->entries + s->m_p2t->first[page];
						const gs_int2* const ke = s->m_p2t->entries + s->m_p2t->first[page + 1];
						for (; k != ke; k++)
							valid[k->x] &= (u32)k->y;
					}
					else
						valid[page] = 0;
				}
				s->m_complete_layers = 0;
			}
		}
		else
		{
			/* A render target read as a texture */
			bool b = w->bp == s->m_base_block || w->bp == s->m_from_target_TEX0.TBP0;
			if (!b)
				b = gs_tc_surface_overlaps((const gs_tc_surface*)s, w->bp, w->bw, w->psm, w->rect);
			if (b)
				gs_tc_source_map_remove_at(e->src, s, e->src_destroy);
		}
	}
	return true;
}

/* t out of its list (at i) and destroyed, its sources first */
static void drop_target(const gs_tc_drop_env* de, gs_fast_list* l, u16 i, gs_tc_target* t)
{
	gs_tc_invalidate_sources_from_target(t);
	gs_fast_list_erase(l, i);
	de->destroy(de->ctx, t);
}

/* A physical page can occur in multiple unwrapped rows. Clearing its
 * validity is idempotent, including each repeating-texture tile mask. */
static void invalidate_source_page(gs_tc_source* source, u32 pos)
{
	if (source->m_repeating)
	{
		const gs_int2* k = source->m_p2t->entries + source->m_p2t->first[pos];
		const gs_int2* const ke = source->m_p2t->entries + source->m_p2t->first[pos + 1];
		for (; k != ke; k++)
			source->m_valid[k->x] &= (u32)k->y;
	}
	else
		source->m_valid[pos] = 0;
}

/* Expanded backing has a physical page domain larger than the legacy
 * source index. Index candidates by their complete physical footprint;
 * invalidate a whole overlapping source rather than aliasing its tiles.
 * The four-MiB indexed/partial-invalidation path stays unchanged. */
static void invalidate_expanded_sources(const gs_tc_invalidate_env* e, u32 bp, u32 bw,
	u32 psm, const int rect[4], bool cpu_write, u32 fbmsk)
{
	const gs_offset off = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	gs_page_looper pages;
	gs_page_rows rows;
	u32 written[32], candidates[GS_TC_PHYSICAL_SOURCE_WORDS], start, end, pos, i;
	unsigned cursor = GS_TC_PHYSICAL_SOURCE_WORDS;
	const int indexed = e->src->physical != NULL;
	if (rect_empty(rect))
		return;
	memset(written, 0, sizeof(written));
	gs_offset_page_looper(&pages, &off, rect[0], rect[1], rect[2], rect[3]);
	gs_page_rows_init(&rows, &pages);
	while (gs_page_rows_next(&rows, &start, &end))
		gs_tc_physical_range(written, start, end);
	if (indexed && !gs_tc_physical_query(e->src->physical, written, candidates))
		return;
	i = e->src->count;
	for (;;)
	{
		gs_tc_source* source;
		bool overlaps = false, lower_only = true;
		const u32 half_bp = bp + bw * 0x10u;
		bool replace_base;
		if (indexed)
		{
			i = gs_tc_physical_next(candidates, &cursor);
			if (i == 0xFFFFFFFFu)
				break;
		}
		else
		{
			if (!i)
				break;
			--i;
		}
		source = e->src->surfaces[i];
		replace_base = !cpu_write && (source->m_base_block == bp ||
										 (bw >= 16 && half_bp < 16384 && source->m_base_block == half_bp));
		if (write_leaves_source(psm, fbmsk, source->m_TEX0.PSM) ||
			!gs_util_has_shared_bits(psm, source->m_TEX0.PSM))
			continue;
		if (indexed)
		{
			overlaps = true;
			lower_only = e->src->physical->lower_only[i] != 0;
		}
		else
		{
			gs_page_rows_init(&rows, &source->m_pages);
			while (gs_page_rows_next(&rows, &start, &end))
			{
				if (end > GS_MAX_PAGES)
					lower_only = false;
				if (!overlaps)
					for (pos = start; pos < end; pos++)
						if (written[(pos & 1023u) >> 5] & (1u << (pos & 31u)))
						{
							overlaps = true;
							break;
						}
			}
		}
		if (!overlaps)
			continue;
		/* Writes away from the base may keep a normal texture whose physical
		 * domain fits the legacy tile bitmap. Upper/cross-bank textures,
		 * target snapshots and hash entries still go as whole sources. */
		if (lower_only && !replace_base && !source->m_target && !source->m_from_hash_cache &&
			!(e->partial_off && source->m_repeating))
		{
			if (source->m_valid_init && !gs_tc_can_preload_size(source->m_TEX0.TW, source->m_TEX0.TH, e->preloading))
			{
				if (source->m_repeating && !source->m_p2t)
					memset(source->m_valid, 0, sizeof(source->m_valid));
				else if (indexed)
				{
					u32 w, v, bit;
					const u32* const footprint = e->src->physical->footprint[i];
					/* lower_only guarantees a legacy tile index. Walk only
					 * pages present in both cached source and write footprints. */
					for (w = 0; w < GS_MAX_PAGES / 32u; w++)
					{
						v = written[w] & footprint[w];
						while (v)
						{
							bit = gs_tc_physical_high_bit(v);
							v &= ~(1u << bit);
							invalidate_source_page(source, w * 32u + bit);
						}
					}
				}
				else
				{
					gs_page_rows_init(&rows, &source->m_pages);
					while (gs_page_rows_next(&rows, &start, &end))
						for (pos = start; pos < end; pos++)
							if (written[pos >> 5] & (1u << (pos & 31u)))
								invalidate_source_page(source, pos);
				}
			}
			source->m_complete_layers = 0;
		}
		else
			gs_tc_source_map_remove_at(e->src, source, e->src_destroy);
	}
}

void gs_tc_invalidate_write(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int rect[4], bool target,
	const gs_tc_target* keep, u32 fbmsk)
{
	const gs_tc_drop_env* const de = e->drop_env;
	const gs_psm_attr* const p = &gs_psm[psm];
	write_pages w;
	u32 start_bp, end_bp;
	RGBAMask rgba;
	int type;

	if (e->rb && e->rb->mem && e->rb->mem->m_vm_bytes == 2u * VM_SIZE)
	{
		invalidate_expanded_sources(e, bp, bw, psm, rect, target, fbmsk);
		if (!target)
			return;
	}
	else if (!target)
	{
		/* Sources at the base pointer of the draw's buffers: the draw
		 * dirties them */
		const u32 bbp = bp + bw * 0x10;
		drop_sources_at(e, bp >> 5, bp, psm, fbmsk, true);
		/* Half a render target down (Snowblind engine games): a page is
		 * always 64 pixels wide, so TBW/2 pages of 8KB in 256-byte blocks */
		if (bw >= 16 && bbp < 16384)
			drop_sources_at(e, bbp >> 5, bbp, psm, fbmsk, false);
	}

	/* (once aligned to pages or blocks: too big a rect, in WRC games) */
	w.e = e;
	w.bp = bp;
	w.bw = bw;
	w.psm = psm;
	w.fbmsk = fbmsk;
	w.rect = rect;
	if (!(e->rb && e->rb->mem && e->rb->mem->m_vm_bytes == 2u * VM_SIZE))
		each_page(bp, bw, psm, rect, write_page, &w);

	if (!target)
		return;

	/* The blocks written, for the targets wholly inside. A wrong draw rect
	 * underflows its end: one block then. */
	start_bp = gs_psm_start_block(bp, bw, psm, rect[0], rect[1]);
	end_bp = rect_empty(rect) ? start_bp : gs_psm_end_block_unwrapped(bp, bw, psm, rect[2], rect[3]);
	rgba._u32 = gs_util_channel_mask(psm);

	for (type = 0; type < 2; type++)
	{
		gs_fast_list* const l = de->lists[type];
		u16 i = gs_fast_list_first(l);
		while (i)
		{
			gs_tc_target* const t = TC_ITEM(l, i);
			const u16 j = i;
			i = gs_fast_list_next(l, i);

			/* Not overlapping the write, or the caller's own */
			if ((bp < t->m_base_block && end_bp < t->m_base_block) || bp > gs_tc_surface_unwrapped_end((const gs_tc_surface*)t) || t == keep)
				continue;

			if (gs_util_has_shared_bits(psm, t->m_TEX0.PSM))
			{
				if (bp == t->m_base_block && gs_util_has_compatible_bits(psm, t->m_TEX0.PSM) &&
					bw == (t->m_TEX0.TBW > 1u ? (u32)t->m_TEX0.TBW : 1u))
				{
					/* Quadrant draws placed by page (Final Fantasy X) */
					if (p->depth && rect[2] - rect[0] <= (p->pgs.x >> 1) && rect[3] - rect[1] <= (p->pgs.y >> 1))
						gs_tc_dirty_rect_by_page(bp, psm, bw, t, rect);
					else
						gs_tc_target_add_dirty(t, rect, psm, bw, rgba);
					if (gs_tc_full_rect_dirty(t))
						drop_target(de, l, j, t);
					continue;
				}
				if (gs_tc_surface_overlaps((const gs_tc_surface*)t, bp, bw, psm, rect))
				{
					/* The hard way, for a partial write */
					gs_tc_dirty_rect_by_page(bp, psm, bw, t, rect);
					if (gs_tc_full_rect_dirty_mask(t, rgba._u32))
						drop_target(de, l, j, t);
				}
			}
			/* An upload to alpha a format has none of: the alpha not valid
			 * (Juiced shuffles Z24 depth, its alpha valid data) */
			else if (gs_util_channel_mask(psm) == 0x8 && gs_util_channel_mask(t->m_TEX0.PSM) == 0x7 &&
				gs_tc_surface_overlaps((const gs_tc_surface*)t, bp, bw, psm, rect))
			{
				t->m_valid_alpha_high &= !(psm == PSMT8H || psm == PSMT4HH);
				t->m_valid_alpha_low &= !(psm == PSMT8H || psm == PSMT4HL);
			}
		}
	}

	gs_tc_park_retire(e->park, bp, bw, psm, rect, de);
}

/* Where a read lands in t: what it drew since the last read when reads
 * repeat, the read's pages laid onto it, or all it drew */
static void read_rect(const gs_tc_invalidate_env* e, gs_tc_target* t, u32 bp, u32 bw, u32 psm, const int r[4], bool full_flush,
	int out[4])
{
	const gs_int2 page_size = gs_psm[t->m_TEX0.PSM].pgs;
	if (full_flush || t->readbacks_since_draw > 1 ||
		!gs_tc_can_translate(bp, bw, psm, r, t->m_base_block, t->m_TEX0.PSM, t->m_TEX0.TBW))
	{
		gs_v4i_storeu(out, t->m_drawn_since_read);
		return;
	}
	if (gs_psm[psm].depth == gs_psm[t->m_TEX0.PSM].depth)
		gs_tc_translate_rect_by_page(out, t->m_base_block, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, bp, psm, bw, r, true);
	else
	{
		/* Not page aligned: the whole pages it covers, to be safe. */
		int nr[4];
		memcpy(nr, r, sizeof(nr));
		if (gs_psm[psm].bpp != gs_psm[t->m_TEX0.PSM].bpp)
		{
			const gs_int2 dst_page_size = gs_psm[psm].pgs;
			rect_set(nr, nr[0] / page_size.x, nr[1] / page_size.y, (nr[2] + (page_size.x - 1)) / page_size.x,
				(nr[3] + (page_size.y - 1)) / page_size.y);
			rect_set(nr, nr[0] * dst_page_size.x, nr[1] * dst_page_size.y, nr[2] * dst_page_size.x, nr[3] * dst_page_size.y);
		}
		else
		{
			nr[0] &= ~(page_size.x - 1);
			nr[1] &= ~(page_size.y - 1);
			nr[2] = (r[2] + (page_size.x - 1)) & ~(page_size.x - 1);
			nr[3] = (r[3] + (page_size.y - 1)) & ~(page_size.y - 1);
		}
		if (rect_zero(nr))
		{
			gs_tc_area a, b;
			gs_tc_surface_offset so;
			a.psm = psm;
			a.bp = bp;
			a.bw = bw;
			memcpy(a.rect, r, sizeof(a.rect));
			b.psm = t->m_TEX0.PSM;
			b.bp = t->m_base_block;
			b.bw = t->m_TEX0.TBW;
			gs_v4i_storeu(b.rect, t->m_valid);
			so = gs_tc_surface_offset_find(e->offsets, &a, &b);
			memcpy(nr, so.b2a, sizeof(nr));
		}
		gs_tc_translate_rect_by_page(out, t->m_base_block, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, bp & ~((1u << 5) - 1),
			psm, bw, nr, true);
	}
}

static void dirty_total(const gs_tc_target* t, int out[4])
{
	gs_v4i_storeu(out, gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, t->m_TEX0.PSM, t->m_unscaled_size.x,
		t->m_unscaled_size.y));
}

/* Whether every page of the read is dirty in t */
typedef struct dirty_pages
{
	const gs_tc_target* t;
	const int* dirty;
	bool only_dirty;
} dirty_pages;

static bool page_dirty(void* ctx, u32 page)
{
	dirty_pages* const d = (dirty_pages*)ctx;
	int pr[4];
	gs_lm_rect_for_page_offset(d->t->m_base_block, page * GS_BLOCKS_PER_PAGE, d->t->m_TEX0.TBW, d->t->m_TEX0.PSM, pr);
	if (!rect_isect_is(d->dirty, pr, pr))
	{
		d->only_dirty = false;
		return false;
	}
	return true;
}

void gs_tc_invalidate_reads(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int r[4], bool full_flush,
	gs_tc_read_batch* b)
{
	const gs_tc_drop_env* const de = e->drop_env;
	const u32 read_start = gs_swizzle_bn(&gs_psm[psm].info, r[0], r[1], bp, bw);
	const u32 read_end = gs_swizzle_bn(&gs_psm[psm].info, r[2] - 1, r[3] - 1, bp, bw);
	const u32 page_mask = (1u << 5) - 1;
	gs_fast_list* const rts = de->lists[GS_TC_RENDER_TARGET];
	int pass;

	/* Z24/32 read back as CT32, maybe (Gundam Battle Assault 3) */
	if (gs_psm[psm].bpp >= 16)
	{
		bool z_found = false;

		if (!e->downloads)
			return;

		if (!e->no_depth)
		{
			gs_fast_list* const dss = de->lists[GS_TC_DEPTH_STENCIL];
			u16 i;
			/* least to most recently used */
			for (i = gs_fast_list_last(dss); i; i = gs_fast_list_prev(dss, i))
			{
				gs_tc_target* const t = TC_ITEM(dss, i);
				bool bpp_match, expecting_this_tex;
				int targetr[4], draw_rect[4], dirty_rect[4], drawn[4], valid[4], isect[4];

				if (t->m_32_bits_fmt && t->m_TEX0.PSM > PSMZ24)
					t->m_TEX0.PSM = PSMZ32;

				/* Not at or inside this texture: probably not what is wanted */
				bpp_match = gs_psm[t->m_TEX0.PSM].bpp == gs_psm[psm].bpp && (gs_util_channel_mask(psm) & gs_util_channel_mask(t->m_TEX0.PSM));
				expecting_this_tex = bpp_match && (((read_start & ~page_mask) == t->m_base_block) ||
					(bp >= t->m_base_block && ((read_end + page_mask) & ~page_mask) <= ((t->m_end_block + page_mask) & ~page_mask)));
				if (!expecting_this_tex)
					continue;

				t->readbacks_since_draw++;
				read_rect(e, t, bp, bw, psm, r, full_flush, targetr);

				gs_v4i_storeu(drawn, t->m_drawn_since_read);
				if (t->readbacks_since_draw > 1)
					memcpy(draw_rect, drawn, sizeof(draw_rect));
				else
					rect_isect(draw_rect, targetr, drawn);
				dirty_total(t, dirty_rect);
				/* Just made dirty here: nothing to read */
				if (rect_isect_is(draw_rect, dirty_rect, draw_rect))
					return;

				/* Nothing drawn since the last read: done if the read is all
				 * in what this target holds. An empty rect, which is what a
				 * second read gets, says nothing of where the read is. */
				if (rect_zero(drawn))
				{
					gs_v4i_storeu(valid, t->m_valid);
					if (!rect_empty(draw_rect) && rect_isect_is(draw_rect, valid, draw_rect))
						return;
					continue;
				}

				if (!rect_empty(draw_rect))
				{
					bool did_read;
					/* Drawn over what is read: the target brought up to date
					 * first, the reads before it stored (it reads local memory) */
					rect_isect(isect, dirty_rect, targetr);
					if (t->m_base_block == bp && !rect_empty(isect))
					{
						gs_tc_read_batch_store(e->rb, b);
						e->update(e->ctx, t);
					}

					did_read = gs_tc_read_batch_queue(e->rb, b, t, draw_rect, 0xf);

					/* Getaway (J) keeps a Z texture at 0x2800, then the next
					 * frame a reflection map there: not expecting Z, the
					 * render targets are looked at too. */
					z_found = read_start >= t->m_base_block && read_end <= t->m_end_block && gs_psm[psm].depth == gs_psm[t->m_TEX0.PSM].depth;

					gs_v4i_storeu(drawn, t->m_drawn_since_read);
					if (did_read && rect_isect_is(draw_rect, drawn, drawn))
						t->m_drawn_since_read = gs_v4i_set4(0, 0, 0, 0);
				}
			}
		}
		if (z_found)
			return;
	}

	/* Games that read so, for effects and transfers: Silent Hill Shattered
	 * Memories, Chaos Legion, Busin 0: Wizardry Alternative, Kingdom
	 * Hearts 2, Final Fantasy X, Dark Cloud 2, Dog's Life, SOCOM 2, the
	 * Fatal Frame series. Pass 0, exact matches; 1, partial. */
	for (pass = 0; pass < 2; pass++)
	{
		u16 i;
		/* least to most recently used */
		for (i = gs_fast_list_last(rts); i; i = gs_fast_list_prev(rts, i))
		{
			gs_tc_target* const t = TC_ITEM(rts, i);
			const bool exact_bp = t->m_base_block == bp;
			int targetr[4], dirty_rect[4], drawn[4], valid[4];

			if (t->m_32_bits_fmt && t->m_TEX0.PSM > PSMCT24)
				t->m_TEX0.PSM = PSMCT32;

			if (pass == 0)
			{
				const bool bpp_match = gs_psm[t->m_TEX0.PSM].bpp == gs_psm[psm].bpp && (gs_util_channel_mask(psm) & gs_util_channel_mask(t->m_TEX0.PSM));
				const bool exact_mem_match = (read_start & ~page_mask) == (t->m_base_block & ~page_mask) &&
					((read_end + page_mask) & ~page_mask) == ((t->m_end_block + page_mask) & ~page_mask);
				const bool expecting_this_tex = exact_mem_match || (bpp_match && bw == t->m_TEX0.TBW &&
					(((read_start & ~page_mask) == t->m_base_block) ||
					(bp >= t->m_base_block && ((read_end + page_mask) & ~page_mask) <= ((t->m_end_block + page_mask) & ~page_mask))));
				if (!expecting_this_tex)
					continue;
			}
			else if (!gs_tc_surface_overlaps((const gs_tc_surface*)t, bp, bw, psm, r) || !gs_util_has_shared_bits(psm, t->m_TEX0.PSM))
				continue; /* (loose matches, for what is still missing) */

			t->readbacks_since_draw++;
			read_rect(e, t, bp, bw, psm, r, full_flush, targetr);

			/* As above. A target matched in both passes is on its second
			 * read in the second, and returning there left the targets
			 * after it in local memory unread. */
			gs_v4i_storeu(drawn, t->m_drawn_since_read);
			if (rect_zero(drawn))
			{
				gs_v4i_storeu(valid, t->m_valid);
				if (!rect_empty(targetr) && rect_isect_is(targetr, valid, targetr) && exact_bp)
					return;
				continue;
			}

			/* Just made dirty here: nothing to read */
			dirty_total(t, dirty_rect);
			if (rect_isect_is(targetr, dirty_rect, targetr))
			{
				if (exact_bp)
					return;
				continue;
			}

			/* The drawn area first: Shadow Hearts From the New World double
			 * buffers, a new target made for the draw inside the other,
			 * and a misdetection must not break it or skip the download. */
			rect_isect(targetr, targetr, drawn);
			if (rect_empty(targetr))
				continue;

			/* Every page read dirty: no download */
			if (t->m_dirty.count != 0)
			{
				dirty_pages d;
				d.t = t;
				d.dirty = dirty_rect;
				d.only_dirty = true;
				each_page(bp, bw, psm, r, page_dirty, &d);
				if (d.only_dirty)
				{
					if (exact_bp)
						return;
					continue;
				}
			}

			if (!e->downloads)
				continue;

			{
				int isect[4];
				bool did_read;
				/* Drawn over what is read: brought up to date first */
				rect_isect(isect, dirty_rect, targetr);
				if (exact_bp && !rect_empty(isect))
				{
					gs_tc_read_batch_store(e->rb, b);
					e->update(e->ctx, t);
				}

				did_read = gs_tc_read_batch_queue(e->rb, b, t, targetr, 0xf);

				/* Less read next time where it can be: Fatal Frame reads in
				 * vertical strips, SOCOM 2 in horizontal ones. Nothing
				 * written: the region still needs reading. */
				gs_v4i_storeu(drawn, t->m_drawn_since_read);
				if (!did_read)
				{
				}
				else if (rect_isect_is(drawn, targetr, drawn))
					t->m_drawn_since_read = gs_v4i_set4(0, 0, 0, 0);
				else if (targetr[0] == drawn[0] && targetr[2] == drawn[2] && targetr[3] >= drawn[1])
				{
					if (targetr[1] <= drawn[1])
						drawn[1] = targetr[3];
					else if (targetr[3] >= drawn[3])
						drawn[3] = targetr[1];
					t->m_drawn_since_read = gs_v4i_loadu(drawn);
				}
				else if (targetr[1] == drawn[1] && targetr[3] == drawn[3] && targetr[2] >= drawn[0])
				{
					if (targetr[0] <= drawn[0])
						drawn[0] = targetr[2];
					else if (targetr[2] >= drawn[2])
						drawn[2] = targetr[0];
					t->m_drawn_since_read = gs_v4i_loadu(drawn);
				}

				if (exact_bp && read_end <= t->m_end_block)
					return;
			}
		}
	}
}
