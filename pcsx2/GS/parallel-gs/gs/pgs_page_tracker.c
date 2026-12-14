/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's page tracker (was page_tracker.cpp). Every list it keeps
 * has a ceiling, so all of it is made when the pages are set: a page's
 * cached textures (make_room gives up the oldest past its room), its
 * short-term ones (past their room, the page keeps what they read), the
 * palette's, and the page lists, where each page is once at most. Only
 * the cached textures' slabs and the hash table may grow, as the pool
 * and the map they replace did. tests/pgs/pgs_page_tracker_equiv holds
 * this to that C++. */

#include <stdlib.h>
#include <string.h>

#include "pgs_page_tracker.h"

/* the frontend's log (PGSLog.c), at a RETRO_LOG_* level */
void pgs_log(int level, const char *fmt, ...);

/* A page's lists: the cached textures (room page_room, at most this) and
 * the short-term ones */
#define PGS_PAGE_TEXTURE_ROOM 64u
#define PGS_SHORT_TERM_PAGE_TEXTURE_ROOM 8u

#define PGS_PAGE_STATE_NEEDS_SHADOW_PAGE_BIT 1u
#define PGS_PAGE_STATE_MAY_SUPER_SAMPLE_BIT 2u

/* A cached texture's life: in the lookup; out of it but kept for the
 * pass, a palette clobber having invalidated it; gone */
enum
{
	PGS_TEXTURE_LIVE,
	PGS_TEXTURE_FLOATING,
	PGS_TEXTURE_DEAD
};

struct pgs_cached_texture
{
	uint64_t hash;
	void *image;   /* the host's, one reference; NULL once given back */
	uint32_t refs; /* the list entries holding it */
	uint32_t status;
	pgs_cached_texture *next_free;
};

/* A slab of textures, made when the free ones ran out */
struct pgs_texture_slab
{
	pgs_texture_slab *next;
	pgs_cached_texture textures[1];
};

struct pgs_page_state
{
	/* the cached textures it is part of, the short-term ones of the
	 * pass: on TEXFLUSH, those written to since may have to go */
	pgs_texture_masked *cached;
	pgs_texture_masked *short_term;
	uint32_t cached_count;
	uint32_t short_term_count;

	/* the timelines a host read, a host write must wait for */
	uint64_t host_read_timeline;
	uint64_t host_write_timeline;

	/* hazards of the whole page */
	uint32_t flags;

	/* per block (256 bytes): copies and textures are block aligned, and
	 * per page would be too pessimistic */
	uint32_t copy_write_block_mask;
	uint32_t copy_read_block_mask;
	uint32_t cached_read_block_mask;
	uint32_t texture_cache_needs_invalidate_block_mask;

	uint32_t fb_write_mask;
	uint32_t fb_read_mask;
	uint32_t need_host_read_timeline_mask;
	uint32_t need_host_write_timeline_mask;
	uint32_t punchthrough_host_write_mask;

	uint32_t pending_fb_access_mask;

	/* the bits a copy or a draw wrote (a masked write: no overlap, no
	 * invalidation) */
	uint32_t texture_cache_needs_invalidate_write_mask;

	/* what the pass's short-term textures past the page's list read */
	uint32_t short_term_overflow_block_mask;
	uint32_t short_term_overflow_write_mask;
	/* in short_term_cache_pages */
	int short_term_listed;
};

/* (the block masks of some pages, together) */
typedef struct pgs_block_state
{
	uint32_t copy_write_block_mask;
	uint32_t copy_read_block_mask;
	uint32_t cached_read_block_mask;
} pgs_block_state;

#define PGS_FOR_RECT_PAGES(rect, page)                                                                 \
	for (y_ = 0; y_ < (rect)->page_height; y_++)                                                       \
		for (x_ = 0; x_ < (rect)->page_width; x_++)                                                    \
			if (((page) = ((rect)->base_page + y_ * (rect)->page_stride + x_) & t->page_mask), 1)

/* --- the cached textures ----------------------------------------------- */

static int pgs_tracker_grow_slab(pgs_page_tracker *t)
{
	const uint32_t n = t->max_textures ? t->max_textures : 1;
	pgs_texture_slab *s = (pgs_texture_slab *)malloc(sizeof(pgs_texture_slab) + (n - 1) * sizeof(pgs_cached_texture));
	uint32_t i;
	if (!s)
		return 0;
	s->next  = t->slabs;
	t->slabs = s;
	for (i = n; i-- > 0;)
	{
		s->textures[i].next_free = t->free_textures;
		t->free_textures         = &s->textures[i];
	}
	return 1;
}

static pgs_cached_texture *pgs_tracker_texture_new(pgs_page_tracker *t, uint64_t hash)
{
	pgs_cached_texture *tex;
	if (!t->free_textures && !pgs_tracker_grow_slab(t))
		return NULL;
	tex              = t->free_textures;
	t->free_textures = tex->next_free;
	tex->hash        = hash;
	tex->image       = NULL;
	tex->refs        = 0;
	tex->status      = PGS_TEXTURE_LIVE;
	tex->next_free   = NULL;
	return tex;
}

/* (the last entry let go: the texture back to the free ones, its image
 * released if it still has one) */
static void pgs_tracker_texture_unref(pgs_page_tracker *t, pgs_cached_texture *tex)
{
	if (--tex->refs != 0)
		return;
	if (tex->image)
	{
		t->host.release_image(t->host.ctx, tex->image);
		tex->image = NULL;
	}
	tex->next_free   = t->free_textures;
	t->free_textures = tex;
}

/* --- the lookup: open addressing, linear probing ------------------------ */

static int pgs_tracker_map_alloc(pgs_page_tracker *t, uint32_t size)
{
	t->map = (pgs_cached_texture **)calloc(size, sizeof(*t->map));
	if (!t->map)
		return 0;
	t->map_mask  = size - 1;
	t->map_count = 0;
	return 1;
}

static void pgs_tracker_map_put(pgs_page_tracker *t, pgs_cached_texture *tex)
{
	uint32_t i = (uint32_t)tex->hash & t->map_mask;
	while (t->map[i])
		i = (i + 1) & t->map_mask;
	t->map[i] = tex;
	t->map_count++;
}

static pgs_cached_texture *pgs_tracker_map_find(const pgs_page_tracker *t, uint64_t hash)
{
	uint32_t i;
	if (!t->map)
		return NULL;
	for (i = (uint32_t)hash & t->map_mask; t->map[i]; i = (i + 1) & t->map_mask)
		if (t->map[i]->hash == hash)
			return t->map[i];
	return NULL;
}

/* A texture in, under its hash: none with that hash in already (as
 * Granite's insert_yield, the one in stays) */
static void pgs_tracker_map_insert(pgs_page_tracker *t, pgs_cached_texture *tex)
{
	if (pgs_tracker_map_find(t, tex->hash))
		return;
	/* (past half full: twice the size, all put again) */
	if ((t->map_count + 1) * 2 > t->map_mask + 1)
	{
		pgs_cached_texture **const old = t->map;
		const uint32_t old_size        = t->map_mask + 1;
		uint32_t i;
		if (!pgs_tracker_map_alloc(t, old_size * 2))
		{
			t->map = old;
			if (t->map_count + 1 > t->map_mask)
				return; /* (no room at all: not cached) */
		}
		else
		{
			for (i = 0; i < old_size; i++)
				if (old[i])
					pgs_tracker_map_put(t, old[i]);
			free(old);
		}
	}
	pgs_tracker_map_put(t, tex);
}

/* The texture under hash out (as Granite's erase, by hash): the ones
 * after it in its run moved back into the hole */
static void pgs_tracker_map_erase(pgs_page_tracker *t, uint64_t hash)
{
	uint32_t i, j;
	for (i = (uint32_t)hash & t->map_mask; t->map[i]; i = (i + 1) & t->map_mask)
		if (t->map[i]->hash == hash)
			break;
	if (!t->map[i])
		return;
	t->map[i] = NULL;
	t->map_count--;
	for (j = (i + 1) & t->map_mask; t->map[j]; j = (j + 1) & t->map_mask)
	{
		const uint32_t home = (uint32_t)t->map[j]->hash & t->map_mask;
		/* (moved back when its home is not between the hole and it) */
		if (((j - home) & t->map_mask) >= ((j - i) & t->map_mask))
		{
			t->map[i] = t->map[j];
			t->map[j] = NULL;
			i         = j;
		}
	}
}

/* --- the lists ----------------------------------------------------------- */

static void pgs_page_list_push(pgs_page_list *l, uint32_t page) { l->pages[l->count++] = page; }

static void pgs_list_push(pgs_texture_masked *list, uint32_t *count, pgs_cached_texture *tex, uint32_t block_mask,
	uint32_t write_mask, uint32_t clut_instance)
{
	pgs_texture_masked *const e = &list[(*count)++];
	tex->refs++;
	e->tex           = tex;
	e->block_mask    = block_mask;
	e->write_mask    = write_mask;
	e->clut_instance = clut_instance;
}

/* A list compacted in place by index, front to back: an entry that goes
 * is swapped with the last one still kept, which is looked at next */
static void pgs_tracker_collect(pgs_page_tracker *t, pgs_texture_masked *list, uint32_t *count)
{
	uint32_t i = 0, n = *count;
	while (i < n)
	{
		if (list[i].tex->status == PGS_TEXTURE_DEAD)
		{
			const pgs_texture_masked e = list[i];
			n--;
			list[i] = list[n];
			list[n] = e;
		}
		else
			i++;
	}
	for (i = n; i < *count; i++)
		pgs_tracker_texture_unref(t, list[i].tex);
	*count = n;
}

static void pgs_tracker_clear_list(pgs_page_tracker *t, pgs_texture_masked *list, uint32_t *count)
{
	uint32_t i;
	for (i = 0; i < *count; i++)
		pgs_tracker_texture_unref(t, list[i].tex);
	*count = 0;
}

/* A texture given up: out of the lookup, its image back to the host
 * (the pass's draws still read it: the host keeps it until the pass is
 * flushed), its hash forgotten by the pass. As a write to its pages does;
 * a palette clobber only floats it, until the pass ends. */
static void pgs_tracker_invalidate_texture(pgs_page_tracker *t, pgs_cached_texture *tex, int is_clut_invalidation)
{
	/* (leaving Live: out of the lookup; handles may stay to the pass end) */
	if (tex->status == PGS_TEXTURE_LIVE)
		pgs_tracker_map_erase(t, tex->hash);

	/* Invalidated only for a clobbered palette, it may stay alive in the
	 * pass's cache, sampled with the same memoized CLUT instance again:
	 * the invalidation deferred until it is used with another palette. */
	t->host.invalidate_texture_hash(t->host.ctx, tex->hash, is_clut_invalidation);
	if (tex->image)
	{
		t->host.recycle_image(t->host.ctx, tex->image);
		tex->image = NULL;
	}

	tex->status = is_clut_invalidation ? PGS_TEXTURE_FLOATING : PGS_TEXTURE_DEAD;
}

static int pgs_tracker_invalidate_cached_textures(pgs_page_tracker *t, pgs_texture_masked *list, uint32_t *count,
	uint32_t block_mask, uint32_t write_mask, uint32_t clut_instance)
{
	/* A CLUT invalidation is soft: with CLUT memoization getting back to
	 * the original instance, the image is kept, within the pass only */
	const int is_clut_invalidation = clut_instance != UINT32_MAX;
	int did_work = 0;
	uint32_t i = 0, n = *count;

	while (i < n)
	{
		pgs_cached_texture *const tex = list[i].tex;
		const int can_invalidate =
			tex->status == PGS_TEXTURE_LIVE || (tex->status == PGS_TEXTURE_FLOATING && !is_clut_invalidation);

		if (can_invalidate && (list[i].block_mask & block_mask) != 0 && (list[i].write_mask & write_mask) != 0
			&& (clut_instance == UINT32_MAX || list[i].clut_instance != clut_instance))
		{
			pgs_tracker_invalidate_texture(t, tex, is_clut_invalidation);
			did_work = 1;
		}

		/* (reaped only when truly dead) */
		if (tex->status == PGS_TEXTURE_DEAD)
		{
			const pgs_texture_masked e = list[i];
			n--;
			list[i] = list[n];
			list[n] = e;
		}
		else
			i++;
	}

	for (i = n; i < *count; i++)
		pgs_tracker_texture_unref(t, list[i].tex);
	*count = n;
	return did_work;
}

/* Before a list takes one more: the dead ones go, and with its room still
 * full the oldest is given up, never the list grown */
static void pgs_tracker_make_room(pgs_page_tracker *t, pgs_texture_masked *list, uint32_t *count, uint32_t room)
{
	pgs_cached_texture *oldest;
	pgs_tracker_collect(t, list, count);
	if (*count < room)
		return;
	oldest = list[0].tex;
	pgs_tracker_invalidate_texture(t, oldest, 0);
	memmove(list, list + 1, (*count - 1) * sizeof(*list));
	(*count)--;
	pgs_tracker_texture_unref(t, oldest);
	t->textures_given_up++;
}

/* A write to a page: the short-term textures read from it forgotten by
 * the pass, all of the pass's if one left out of the page's list read
 * what is written */
static int pgs_tracker_invalidate_short_term_textures(pgs_page_tracker *t, pgs_page_state *state, uint32_t block_mask,
	uint32_t write_mask)
{
	int did_work = 0;
	if (state->short_term_count)
		did_work = pgs_tracker_invalidate_cached_textures(t, state->short_term, &state->short_term_count, block_mask,
			write_mask, UINT32_MAX);
	if ((state->short_term_overflow_block_mask & block_mask) != 0
		&& (state->short_term_overflow_write_mask & write_mask) != 0)
	{
		t->host.forget_short_term_textures(t->host.ctx);
		t->short_term_forgets++;
		did_work = 1;
	}
	return did_work;
}

/* --- the page lists ------------------------------------------------------ */

static void pgs_tracker_register_potential_invalidated(pgs_page_tracker *t, uint32_t page)
{
	if (t->pages[page].texture_cache_needs_invalidate_block_mask == 0)
		pgs_page_list_push(&t->potential_invalidated, page);
}

static void pgs_tracker_register_accessed_cache_page(pgs_page_tracker *t, uint32_t page)
{
	if (t->pages[page].cached_read_block_mask == 0)
		pgs_page_list_push(&t->accessed_cache_pages, page);
}

static void pgs_tracker_register_accessed_readback_page(pgs_page_tracker *t, uint32_t page)
{
	const pgs_page_state *const s = &t->pages[page];
	if (s->need_host_write_timeline_mask == 0 && s->need_host_read_timeline_mask == 0
		&& s->punchthrough_host_write_mask == 0)
		pgs_page_list_push(&t->accessed_readback_pages, page);
}

static void pgs_tracker_register_accessed_fb_page(pgs_page_tracker *t, uint32_t page)
{
	const pgs_page_state *const s = &t->pages[page];
	if (s->fb_read_mask == 0 && s->fb_write_mask == 0)
		pgs_page_list_push(&t->accessed_fb_pages, page);
}

static void pgs_tracker_register_accessed_copy_page(pgs_page_tracker *t, uint32_t page)
{
	const pgs_page_state *const s = &t->pages[page];
	if (s->copy_read_block_mask == 0 && s->copy_write_block_mask == 0)
		pgs_page_list_push(&t->accessed_copy_pages, page);
}

/* --- made and freed --------------------------------------------------- */

void pgs_page_tracker_init(pgs_page_tracker *t, const pgs_page_tracker_host *host)
{
	memset(t, 0, sizeof(*t));
	t->host                    = *host;
	t->page_room               = PGS_PAGE_TEXTURE_ROOM;
	t->pending_fb_write_page_lo = UINT32_MAX;
	t->pending_fb_write_page_hi = UINT32_MAX;
}

static void pgs_tracker_release_all(pgs_page_tracker *t)
{
	uint32_t i;
	if (t->pages)
		for (i = 0; i <= t->page_mask; i++)
		{
			pgs_tracker_clear_list(t, t->pages[i].cached, &t->pages[i].cached_count);
			pgs_tracker_clear_list(t, t->pages[i].short_term, &t->pages[i].short_term_count);
		}
	if (t->palette)
		pgs_tracker_clear_list(t, t->palette, &t->palette_count);
	while (t->slabs)
	{
		pgs_texture_slab *const next = t->slabs->next;
		free(t->slabs);
		t->slabs = next;
	}
	t->free_textures = NULL;
	free(t->map);
	free(t->lists);
	free(t->pages);
	free(t->page_lists);
	t->map        = NULL;
	t->lists      = NULL;
	t->palette    = NULL;
	t->pages      = NULL;
	t->page_lists = NULL;
}

void pgs_page_tracker_free(pgs_page_tracker *t)
{
	if (t->textures_given_up || t->short_term_forgets)
		pgs_log(1 /* RETRO_LOG_INFO */, "Page tracker: %lu textures given up for a page's room, %lu writes forgot a "
			"pass's short-term textures.\n",
			(unsigned long)t->textures_given_up, (unsigned long)t->short_term_forgets);
	pgs_tracker_release_all(t);
}

int pgs_page_tracker_set_num_pages(pgs_page_tracker *t, uint32_t num_pages, uint32_t max_textures)
{
	const char *test = getenv("LRPS2_TEST_PGS_PAGE_TEXTURES");
	const uint32_t stride = PGS_PAGE_TEXTURE_ROOM + PGS_SHORT_TERM_PAGE_TEXTURE_ROOM;
	pgs_page_list *lists[7];
	uint32_t i, map_size;

	lists[0] = &t->accessed_fb_pages;
	lists[1] = &t->accessed_cache_pages;
	lists[2] = &t->accessed_copy_pages;
	lists[3] = &t->accessed_readback_pages;
	lists[4] = &t->accessed_shadow_pages;
	lists[5] = &t->short_term_cache_pages;
	lists[6] = &t->potential_invalidated;

	pgs_tracker_release_all(t);
	t->page_mask    = num_pages - 1;
	t->max_textures = max_textures;

	/* The textures a page is part of, and those a palette load drops:
	 * room made now, one past it giving up the oldest (make_room).
	 * LRPS2_TEST_PGS_PAGE_TEXTURES makes a page's room that small. A
	 * page's short-term list does not grow either. */
	t->page_room = PGS_PAGE_TEXTURE_ROOM;
	if (test && atoi(test) > 0 && (uint32_t)atoi(test) < t->page_room)
		t->page_room = (uint32_t)atoi(test);

	t->pages      = (pgs_page_state *)calloc(num_pages, sizeof(*t->pages));
	t->lists      = (pgs_texture_masked *)malloc(((size_t)num_pages * stride + max_textures + 1) * sizeof(*t->lists));
	t->page_lists = (uint32_t *)malloc((size_t)num_pages * 7 * sizeof(*t->page_lists));
	for (map_size = 16; map_size < max_textures * 2; map_size <<= 1)
		;
	if (!t->pages || !t->lists || !t->page_lists || !pgs_tracker_map_alloc(t, map_size) || !pgs_tracker_grow_slab(t))
	{
		pgs_tracker_release_all(t);
		return 0;
	}

	for (i = 0; i < num_pages; i++)
	{
		t->pages[i].cached     = t->lists + (size_t)i * stride;
		t->pages[i].short_term = t->pages[i].cached + PGS_PAGE_TEXTURE_ROOM;
	}
	t->palette       = t->lists + (size_t)num_pages * stride;
	t->palette_count = 0;
	for (i = 0; i < 7; i++)
	{
		lists[i]->pages = t->page_lists + (size_t)num_pages * i;
		lists[i]->count = 0;
	}
	return 1;
}

/* --- queries over a rect's pages ---------------------------------------- */

static int pgs_tracker_page_has_host_write_timeline_update(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
		if ((t->pages[page].need_host_write_timeline_mask & rect->block_mask) != 0)
			return 1;
	return 0;
}

static int pgs_tracker_page_has_host_read_timeline_update(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
		if ((t->pages[page].need_host_read_timeline_mask & rect->block_mask) != 0)
			return 1;
	return 0;
}

int pgs_page_tracker_page_has_fb_read_write(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		const pgs_page_state *const s = &t->pages[page];
		if (((s->fb_write_mask | s->fb_read_mask) & rect->block_mask) != 0
			&& (s->pending_fb_access_mask & rect->write_mask) != 0)
			return 1;
	}
	return 0;
}

int pgs_page_tracker_page_has_fb_write(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		const pgs_page_state *const s = &t->pages[page];
		if ((s->fb_write_mask & rect->block_mask) != 0 && (s->pending_fb_access_mask & rect->write_mask) != 0)
			return 1;
	}
	return 0;
}

int pgs_page_tracker_page_is_copy_cached_sensitive(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		const pgs_page_state *const s = &t->pages[page];
		if (((s->cached_read_block_mask | s->copy_write_block_mask | s->copy_read_block_mask) & rect->block_mask) != 0)
			return 1;
	}
	return 0;
}

static pgs_block_state pgs_tracker_get_block_state(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	pgs_block_state b;
	uint32_t x_, y_, page;
	b.copy_write_block_mask  = 0;
	b.copy_read_block_mask   = 0;
	b.cached_read_block_mask = 0;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		const pgs_page_state *const s = &t->pages[page];
		b.cached_read_block_mask |= s->cached_read_block_mask;
		b.copy_write_block_mask |= s->copy_write_block_mask;
		b.copy_read_block_mask |= s->copy_read_block_mask;
	}
	return b;
}

static int pgs_tracker_has_punchthrough_host_write(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		/* (a heuristic, quite hacky) */
		const pgs_page_state *const s = &t->pages[page];
		if (s->punchthrough_host_write_mask == 0 || s->copy_write_block_mask != 0 || s->cached_read_block_mask != 0)
			return 0;
	}
	return 1;
}

int pgs_page_tracker_texture_may_super_sample(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	/* the base page only: the rest may be false positives, W and H
	 * rounded up to a power of two */
	return (t->pages[rect->base_page & t->page_mask].flags & PGS_PAGE_STATE_MAY_SUPER_SAMPLE_BIT) != 0;
}

/* --- flushes -------------------------------------------------------------- */

void pgs_page_tracker_clear_copy_pages(pgs_page_tracker *t)
{
	uint32_t i;
	for (i = 0; i < t->accessed_copy_pages.count; i++)
	{
		pgs_page_state *const s = &t->pages[t->accessed_copy_pages.pages[i]];
		s->copy_read_block_mask  = 0;
		s->copy_write_block_mask = 0;
	}
	t->accessed_copy_pages.count = 0;

	for (i = 0; i < t->accessed_shadow_pages.count; i++)
		t->pages[t->accessed_shadow_pages.pages[i]].flags &= ~PGS_PAGE_STATE_NEEDS_SHADOW_PAGE_BIT;
	t->accessed_shadow_pages.count = 0;
}

void pgs_page_tracker_clear_cache_pages(pgs_page_tracker *t)
{
	uint32_t i;
	for (i = 0; i < t->accessed_cache_pages.count; i++)
		t->pages[t->accessed_cache_pages.pages[i]].cached_read_block_mask = 0;
	t->accessed_cache_pages.count = 0;

	/* memoized earlier in the pass: forgotten and queried again (copy ->
	 * sample -> copy -> sample) */
	t->host.forget_in_render_pass_memoization(t->host.ctx);
}

static void pgs_tracker_clear_fb_pages(pgs_page_tracker *t)
{
	uint32_t i;
	for (i = 0; i < t->accessed_fb_pages.count; i++)
	{
		pgs_page_state *const s = &t->pages[t->accessed_fb_pages.pages[i]];
		s->fb_read_mask           = 0;
		s->fb_write_mask          = 0;
		s->pending_fb_access_mask = 0;
	}
	t->accessed_fb_pages.count = 0;

	t->pending_fb_write_page_lo = UINT32_MAX;
	t->pending_fb_write_page_hi = 0;
	t->pending_fb_write_mask    = 0;

	/* with the FB flushed, these references are dead */
	for (i = 0; i < t->short_term_cache_pages.count; i++)
	{
		pgs_page_state *const s = &t->pages[t->short_term_cache_pages.pages[i]];
		pgs_tracker_clear_list(t, s->short_term, &s->short_term_count);
		s->short_term_overflow_block_mask = 0;
		s->short_term_overflow_write_mask = 0;
		s->short_term_listed              = 0;
	}
	t->short_term_cache_pages.count = 0;

	/* nor can floating palette-cached images be held on to */
	for (i = 0; i < t->palette_count; i++)
		if (t->palette[i].tex->status == PGS_TEXTURE_FLOATING)
			t->palette[i].tex->status = PGS_TEXTURE_DEAD;
}

static void pgs_tracker_flush_copy(pgs_page_tracker *t)
{
	t->host.flush(t->host.ctx, PGS_TRACKER_FLUSH_COPY_ALL, PGS_FLUSH_REASON_COPY_HAZARD);
	pgs_page_tracker_clear_copy_pages(t);
}

static void pgs_tracker_flush_cached(pgs_page_tracker *t)
{
	t->host.flush(t->host.ctx, PGS_TRACKER_FLUSH_CACHE_ALL, PGS_FLUSH_REASON_TEXTURE_HAZARD);
	pgs_page_tracker_clear_copy_pages(t);
	pgs_page_tracker_clear_cache_pages(t);
}

void pgs_page_tracker_flush_render_pass(pgs_page_tracker *t, pgs_flush_reason reason)
{
	pgs_page_tracker_clear_cache_pages(t);
	pgs_page_tracker_clear_copy_pages(t);
	pgs_tracker_clear_fb_pages(t);
	/* TEXFLUSH is needed, and plenty of content does not do it properly */
	pgs_page_tracker_invalidate_texture_cache(t, UINT32_MAX);

	/* (after the texture cache's invalidation: textures recycled sooner) */
	t->host.flush(t->host.ctx, PGS_TRACKER_FLUSH_FB_ALL, reason);
}

/* --- marks ---------------------------------------------------------------- */

void pgs_page_tracker_mark_external_write(pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		pgs_page_state *const s = &t->pages[page];
		pgs_tracker_register_accessed_readback_page(t, page);
		pgs_tracker_register_potential_invalidated(t, page);
		s->need_host_read_timeline_mask |= rect->block_mask;
		s->need_host_write_timeline_mask |= rect->block_mask;
		s->texture_cache_needs_invalidate_block_mask |= rect->block_mask;
		s->texture_cache_needs_invalidate_write_mask |= rect->block_mask;
	}

	pgs_page_tracker_invalidate_texture_cache(t, UINT32_MAX);
}

void pgs_page_tracker_mark_fb_write(pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page, hi;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		pgs_page_state *const s = &t->pages[page];
		pgs_tracker_register_accessed_fb_page(t, page);
		pgs_tracker_register_accessed_readback_page(t, page);

		s->fb_read_mask |= rect->block_mask;
		s->fb_write_mask |= rect->block_mask;
		s->need_host_write_timeline_mask |= rect->block_mask;
		s->need_host_read_timeline_mask |= rect->block_mask;
		s->flags |= PGS_PAGE_STATE_MAY_SUPER_SAMPLE_BIT;

		if (s->texture_cache_needs_invalidate_block_mask == 0)
			pgs_page_list_push(&t->potential_invalidated, page);
		s->texture_cache_needs_invalidate_block_mask |= UINT32_MAX;
		s->texture_cache_needs_invalidate_write_mask |= UINT32_MAX;
		s->pending_fb_access_mask |= rect->write_mask;
	}

	/* For mark_texture_read's early out (hot in profiles); not wrapped
	 * on purpose */
	if (rect->base_page < t->pending_fb_write_page_lo)
		t->pending_fb_write_page_lo = rect->base_page;
	hi = rect->base_page + (rect->page_height - 1) * rect->page_stride + rect->page_width - 1;
	if (hi > t->pending_fb_write_page_hi)
		t->pending_fb_write_page_hi = hi;
	t->pending_fb_write_mask |= rect->write_mask;
}

void pgs_page_tracker_mark_fb_read(pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		pgs_page_state *const s = &t->pages[page];
		pgs_tracker_register_accessed_fb_page(t, page);
		pgs_tracker_register_accessed_readback_page(t, page);
		s->fb_read_mask |= rect->block_mask;
		s->need_host_write_timeline_mask |= rect->block_mask;
		s->pending_fb_access_mask |= rect->write_mask;
	}
}

int pgs_page_tracker_mark_transfer_copy(pgs_page_tracker *t, const pgs_page_rect *dst, const pgs_page_rect *src)
{
	const pgs_block_state dst_block = pgs_tracker_get_block_state(t, dst);
	const pgs_block_state src_block = pgs_tracker_get_block_state(t, src);
	int need_tex_invalidate = 0, has_hazard = 0;
	uint32_t x_, y_, page;

	if (pgs_page_tracker_page_has_fb_read_write(t, dst) || pgs_page_tracker_page_has_fb_write(t, src))
		pgs_page_tracker_flush_render_pass(t, PGS_FLUSH_REASON_COPY_HAZARD);
	else if ((dst_block.cached_read_block_mask & dst->block_mask) != 0)
	{
		pgs_tracker_flush_cached(t);
		need_tex_invalidate = 1;
	}
	else if ((dst_block.copy_read_block_mask & dst->block_mask) != 0
		|| (src_block.copy_write_block_mask & src->block_mask) != 0)
		pgs_tracker_flush_copy(t);

	/* write-after-write between copies is handled with atomics: only
	 * write-after-read and read-after-write here */
	PGS_FOR_RECT_PAGES(dst, page)
	{
		pgs_page_state *const s = &t->pages[page];
		pgs_tracker_register_accessed_readback_page(t, page);
		pgs_tracker_register_accessed_copy_page(t, page);
		pgs_tracker_register_potential_invalidated(t, page);

		s->need_host_write_timeline_mask |= dst->block_mask;
		s->need_host_read_timeline_mask |= dst->block_mask;
		s->copy_write_block_mask |= dst->block_mask;
		s->texture_cache_needs_invalidate_block_mask |= dst->block_mask;
		s->texture_cache_needs_invalidate_write_mask |= dst->write_mask;
		s->flags &= ~PGS_PAGE_STATE_MAY_SUPER_SAMPLE_BIT;

		if (pgs_tracker_invalidate_short_term_textures(t, s, dst->block_mask, dst->write_mask))
			pgs_tracker_flush_cached(t);
	}

	PGS_FOR_RECT_PAGES(src, page)
	{
		pgs_page_state *const s = &t->pages[page];
		pgs_tracker_register_accessed_copy_page(t, page);
		pgs_tracker_register_accessed_readback_page(t, page);

		/* (a copy reading what one wrote: overlapping, handled carefully) */
		if ((src->block_mask & s->copy_write_block_mask) != 0)
			has_hazard = 1;

		s->need_host_write_timeline_mask |= src->block_mask;
		s->copy_read_block_mask |= src->block_mask;
	}

	if (has_hazard)
		PGS_FOR_RECT_PAGES(src, page)
		{
			pgs_page_state *const s = &t->pages[page];
			if ((s->flags & PGS_PAGE_STATE_NEEDS_SHADOW_PAGE_BIT) == 0)
			{
				s->flags |= PGS_PAGE_STATE_NEEDS_SHADOW_PAGE_BIT;
				t->host.sync_shadow_page(t->host.ctx, page);
				pgs_page_list_push(&t->accessed_shadow_pages, page);
			}
		}

	if (need_tex_invalidate)
		pgs_page_tracker_invalidate_texture_cache(t, UINT32_MAX);

	return has_hazard;
}

void pgs_page_tracker_mark_texture_read(pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t start_page, end_page;

	/* (no hazard possible: out early) */
	if ((rect->write_mask & t->pending_fb_write_mask) == 0)
		return;

	start_page = rect->base_page;
	end_page   = rect->base_page + (rect->page_height - 1) * rect->page_stride + rect->page_width - 1;

	/* The ranges are not wrapped: one that runs past the end of GS memory
	 * comes round to its start, and is not compared this way. */
	if (end_page <= t->page_mask && t->pending_fb_write_page_hi <= t->page_mask
		&& (end_page < t->pending_fb_write_page_lo || start_page > t->pending_fb_write_page_hi))
		return;

	/* Minimal caching, strictly: lots of content forgets TEXFLUSH, put in
	 * on a read after a write */
	if (pgs_page_tracker_page_has_fb_write(t, rect))
		pgs_page_tracker_flush_render_pass(t, PGS_FLUSH_REASON_TEXTURE_HAZARD);
}

void pgs_page_tracker_register_cached_clut_clobber(pgs_page_tracker *t, const pgs_page_rect_clut *clut)
{
	const pgs_page_rect *const rect = &clut->rect;
	uint32_t x_, y_, page;
	t->csa_written_mask |= clut->csa_mask;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		pgs_page_state *const s = &t->pages[page];
		/* (a write-after-read hazard to resolve) */
		pgs_tracker_register_accessed_cache_page(t, page);
		pgs_tracker_register_accessed_readback_page(t, page);
		s->need_host_write_timeline_mask |= rect->block_mask;
		s->cached_read_block_mask |= rect->block_mask;
	}
}

void pgs_page_tracker_register_short_term_cached_texture(pgs_page_tracker *t, const pgs_page_rect *level_rects,
	uint32_t num_levels, uint64_t hash)
{
	pgs_cached_texture *const tex = pgs_tracker_texture_new(t, hash);
	uint32_t level, x_, y_, page;

	if (!tex)
		return;
	/* (held for the function, as the C++'s handle was) */
	tex->refs++;
	for (level = 0; level < num_levels; level++)
	{
		const pgs_page_rect *const rect = &level_rects[level];
		PGS_FOR_RECT_PAGES(rect, page)
		{
			pgs_page_state *const s = &t->pages[page];
			/* (a write-after-read hazard to resolve) */
			pgs_tracker_register_accessed_readback_page(t, page);
			pgs_tracker_register_accessed_cache_page(t, page);
			s->need_host_write_timeline_mask |= rect->block_mask;
			s->cached_read_block_mask |= rect->block_mask;

			pgs_tracker_collect(t, s->short_term, &s->short_term_count);

			/* (once until the lists are cleared: at most every page) */
			if (!s->short_term_listed)
			{
				pgs_page_list_push(&t->short_term_cache_pages, page);
				s->short_term_listed = 1;
			}
			/* Past the list's room, the page keeps what the ones left out
			 * read: a write there forgets every short-term texture of the
			 * pass. */
			if (s->short_term_count < PGS_SHORT_TERM_PAGE_TEXTURE_ROOM)
				pgs_list_push(s->short_term, &s->short_term_count, tex, rect->block_mask, rect->write_mask, UINT32_MAX);
			else
			{
				s->short_term_overflow_block_mask |= rect->block_mask;
				s->short_term_overflow_write_mask |= rect->write_mask;
			}
		}
	}
	pgs_tracker_texture_unref(t, tex);
}

pgs_upload_strategy pgs_page_tracker_register_cached_texture(pgs_page_tracker *t, const pgs_page_rect *level_rects,
	uint32_t num_levels, uint32_t csa_mask, uint32_t clut_instance, uint64_t hash, void *image, uint32_t layers)
{
	pgs_cached_texture *const tex = pgs_tracker_texture_new(t, hash);
	uint32_t level, x_, y_, page;
	int promote_to_cpu;

	if (!tex)
	{
		/* (no memory for it: the image back, uploaded on the GPU) */
		t->host.release_image(t->host.ctx, image);
		return PGS_UPLOAD_GPU;
	}
	tex->image = image;
	/* (find_cached_texture is always asked first: none with this hash) */
	pgs_tracker_map_insert(t, tex);
	/* (held for the function, as the C++'s handle was) */
	tex->refs++;

	/* Small uploads only: with no hazard, the CPU's VRAM is safe to read,
	 * and the pages' cached reads go unmarked. Super-sampled images read
	 * GPU-only sample planes, so keep those reads tracked even with the
	 * resolved page available on the CPU. */
	promote_to_cpu = layers == 1 && num_levels == 1 && level_rects[0].page_width == 1
		&& level_rects[0].page_height == 1
		&& (pgs_tracker_has_punchthrough_host_write(t, &level_rects[0])
			|| pgs_page_tracker_get_host_read_timeline(t, &level_rects[0]) <= t->host.query_timeline(t->host.ctx));

	for (level = 0; level < num_levels; level++)
	{
		const pgs_page_rect *const rect = &level_rects[level];
		PGS_FOR_RECT_PAGES(rect, page)
		{
			pgs_page_state *const s = &t->pages[page];
			if (!promote_to_cpu)
			{
				/* (a write-after-read hazard to resolve) */
				pgs_tracker_register_accessed_readback_page(t, page);
				pgs_tracker_register_accessed_cache_page(t, page);
				s->need_host_write_timeline_mask |= rect->block_mask;
				s->cached_read_block_mask |= rect->block_mask;
			}

			pgs_tracker_make_room(t, s->cached, &s->cached_count, t->page_room);
			pgs_list_push(s->cached, &s->cached_count, tex, rect->block_mask, rect->write_mask, clut_instance);
		}
	}

	/* a clobbered CLUT invalidates it too */
	if (csa_mask != 0)
	{
		pgs_tracker_make_room(t, t->palette, &t->palette_count, t->max_textures);
		pgs_list_push(t->palette, &t->palette_count, tex, csa_mask, UINT32_MAX, clut_instance);
	}

	pgs_tracker_texture_unref(t, tex);
	return promote_to_cpu ? PGS_UPLOAD_CPU : PGS_UPLOAD_GPU;
}

void pgs_page_tracker_invalidate_fb_write_short_term_references(pgs_page_tracker *t)
{
	uint32_t i;
	for (i = 0; i < t->accessed_fb_pages.count; i++)
	{
		pgs_page_state *const s = &t->pages[t->accessed_fb_pages.pages[i]];
		pgs_tracker_invalidate_short_term_textures(t, s, UINT32_MAX, s->fb_write_mask);
	}
}

void pgs_page_tracker_mark_transfer_write(pgs_page_tracker *t, const pgs_page_rect *rect)
{
	/* hazards with pending work dispatched after or alongside */
	const pgs_block_state block = pgs_tracker_get_block_state(t, rect);
	int need_tex_invalidate = 0;
	uint32_t x_, y_, page;

	if (pgs_page_tracker_page_has_fb_read_write(t, rect))
		pgs_page_tracker_flush_render_pass(t, PGS_FLUSH_REASON_COPY_HAZARD);
	else if ((block.cached_read_block_mask & rect->block_mask) != 0)
	{
		pgs_tracker_flush_cached(t);
		need_tex_invalidate = 1;
	}
	else if ((block.copy_read_block_mask & rect->block_mask) != 0)
		pgs_tracker_flush_copy(t);

	/* write-after-write between copies is handled with atomics: only
	 * write-after-read and read-after-write here */
	PGS_FOR_RECT_PAGES(rect, page)
	{
		pgs_page_state *const s = &t->pages[page];
		pgs_tracker_register_accessed_readback_page(t, page);
		pgs_tracker_register_accessed_copy_page(t, page);
		pgs_tracker_register_potential_invalidated(t, page);

		s->need_host_write_timeline_mask |= rect->block_mask;
		s->need_host_read_timeline_mask |= rect->block_mask;
		s->copy_write_block_mask |= rect->block_mask;
		s->texture_cache_needs_invalidate_block_mask |= rect->block_mask;
		s->texture_cache_needs_invalidate_write_mask |= rect->write_mask;
		s->flags &= ~PGS_PAGE_STATE_MAY_SUPER_SAMPLE_BIT;

		if (pgs_tracker_invalidate_short_term_textures(t, s, rect->block_mask, rect->write_mask))
			pgs_tracker_flush_cached(t);
	}

	if (need_tex_invalidate)
		pgs_page_tracker_invalidate_texture_cache(t, UINT32_MAX);
}

/* --- the host's timelines -------------------------------------------------- */

int pgs_page_tracker_acquire_host_write(const pgs_page_tracker *t, const pgs_page_rect *rect, uint64_t max_timeline)
{
	/* not committed to a host write timeline yet: reads or writes are
	 * unflushed */
	if (pgs_tracker_page_has_host_write_timeline_update(t, rect))
		return 0;
	return pgs_page_tracker_get_submitted_host_write_timeline(t, rect) <= max_timeline;
}

void pgs_page_tracker_commit_host_write(pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		pgs_page_state *const s = &t->pages[page];
		t->host.sync_host_vram_page(t->host.ctx, page, rect->block_mask);
		s->flags &= ~PGS_PAGE_STATE_MAY_SUPER_SAMPLE_BIT;

		pgs_tracker_register_potential_invalidated(t, page);
		s->texture_cache_needs_invalidate_block_mask |= UINT32_MAX;
		s->texture_cache_needs_invalidate_write_mask |= UINT32_MAX;
	}
}

void pgs_page_tracker_commit_punchthrough_host_write(pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
	{
		pgs_tracker_register_accessed_readback_page(t, page);
		t->pages[page].punchthrough_host_write_mask |= rect->block_mask;
	}
}

uint64_t pgs_page_tracker_get_host_read_timeline(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint64_t read_timeline = 0;
	uint32_t x_, y_, page;
	/* not committed to a host read timeline yet: writes are unflushed */
	if (pgs_tracker_page_has_host_read_timeline_update(t, rect))
		return UINT64_MAX;
	PGS_FOR_RECT_PAGES(rect, page)
		if (t->pages[page].host_read_timeline > read_timeline)
			read_timeline = t->pages[page].host_read_timeline;
	return read_timeline;
}

uint64_t pgs_page_tracker_get_submitted_host_write_timeline(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	uint64_t write_timeline = 0;
	uint32_t x_, y_, page;
	PGS_FOR_RECT_PAGES(rect, page)
		if (t->pages[page].host_write_timeline > write_timeline)
			write_timeline = t->pages[page].host_write_timeline;
	return write_timeline;
}

uint64_t pgs_page_tracker_get_host_write_timeline(const pgs_page_tracker *t, const pgs_page_rect *rect)
{
	/* not committed to a host write timeline yet: writes or reads are
	 * unflushed */
	if (pgs_tracker_page_has_host_write_timeline_update(t, rect))
		return UINT64_MAX;
	return pgs_page_tracker_get_submitted_host_write_timeline(t, rect);
}

void *pgs_page_tracker_find_cached_texture(const pgs_page_tracker *t, uint64_t hash)
{
	const pgs_cached_texture *const tex = pgs_tracker_map_find(t, hash);
	return tex ? tex->image : NULL;
}

void pgs_page_tracker_invalidate_texture_cache(pgs_page_tracker *t, uint32_t clut_instance)
{
	int invalidated = 0;
	uint32_t i;

	for (i = 0; i < t->potential_invalidated.count; i++)
	{
		pgs_page_state *const s = &t->pages[t->potential_invalidated.pages[i]];
		if (s->cached_count)
		{
			const int did_work = pgs_tracker_invalidate_cached_textures(t, s->cached, &s->cached_count,
				s->texture_cache_needs_invalidate_block_mask, s->texture_cache_needs_invalidate_write_mask, UINT32_MAX);
			invalidated = invalidated || did_work;
		}
		s->texture_cache_needs_invalidate_block_mask = 0;
		s->texture_cache_needs_invalidate_write_mask = 0;
	}
	t->potential_invalidated.count = 0;

	if (t->csa_written_mask)
	{
		const int did_work = pgs_tracker_invalidate_cached_textures(t, t->palette, &t->palette_count,
			t->csa_written_mask, UINT32_MAX, clut_instance);
		invalidated = invalidated || did_work;
		t->csa_written_mask = 0;
	}

	if (invalidated)
		t->host.mark_texture_state_dirty_with_flush(t->host.ctx);
}

uint64_t pgs_page_tracker_mark_submission_timeline(pgs_page_tracker *t, pgs_flush_reason reason)
{
	uint32_t i;
	++t->timeline;

	pgs_page_tracker_flush_render_pass(t, reason);

	for (i = 0; i < t->accessed_readback_pages.count; i++)
	{
		const uint32_t index    = t->accessed_readback_pages.pages[i];
		pgs_page_state *const s = &t->pages[index];

		if (s->need_host_read_timeline_mask != 0)
		{
			s->host_read_timeline = t->timeline;
			t->host.sync_vram_host_page(t->host.ctx, index);
		}
		if (s->need_host_write_timeline_mask != 0)
			s->host_write_timeline = t->timeline;

		s->need_host_read_timeline_mask  = 0;
		s->need_host_write_timeline_mask = 0;
		s->punchthrough_host_write_mask  = 0;
	}
	t->accessed_readback_pages.count = 0;

	t->host.flush(t->host.ctx, PGS_TRACKER_FLUSH_WRITE_BACK_BIT, reason);
	return t->timeline;
}

void pgs_page_tracker_mark_memory_pressure(pgs_page_tracker *t) { t->memory_pressure = 1; }

void pgs_page_tracker_flush_if_memory_pressure(pgs_page_tracker *t)
{
	if (t->memory_pressure)
	{
		t->memory_pressure = 0;
		pgs_page_tracker_flush_render_pass(t, PGS_FLUSH_REASON_PRESSURE_FLUSH);
	}
}
