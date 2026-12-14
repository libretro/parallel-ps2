/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's page tracker (pgs_page_tracker.c): per page of GS memory,
 * what the pending render pass, copies and cached textures read and write,
 * so that a hazard flushes what it must and no more; the cached textures
 * by hash; and the timelines that say when the host may read or write a
 * page. The GS interface is its host: what a hazard asks of it goes
 * through pgs_page_tracker_host. */

#ifndef PGS_PAGE_TRACKER_H_
#define PGS_PAGE_TRACKER_H_

#include <stdint.h>
#include "pgs_util.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* What a flush covers */
enum
{
	PGS_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT = 1 << 0,
	/* all host -> local and local -> local copies */
	PGS_TRACKER_FLUSH_COPY_BIT = 1 << 1,
	/* all work copying VRAM into textures */
	PGS_TRACKER_FLUSH_CACHE_BIT = 1 << 2,
	/* the render pass */
	PGS_TRACKER_FLUSH_FB_BIT = 1 << 3,
	PGS_TRACKER_FLUSH_WRITE_BACK_BIT = 1 << 4,
	PGS_TRACKER_FLUSH_FB_ALL = PGS_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT | PGS_TRACKER_FLUSH_CACHE_BIT
		| PGS_TRACKER_FLUSH_COPY_BIT | PGS_TRACKER_FLUSH_FB_BIT,
	PGS_TRACKER_FLUSH_COPY_ALL = PGS_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT | PGS_TRACKER_FLUSH_COPY_BIT,
	PGS_TRACKER_FLUSH_CACHE_ALL = PGS_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT | PGS_TRACKER_FLUSH_COPY_BIT
		| PGS_TRACKER_FLUSH_CACHE_BIT
};

/* Why */
typedef enum pgs_flush_reason
{
	PGS_FLUSH_REASON_FB_POINTER,
	PGS_FLUSH_REASON_OVERFLOW,
	PGS_FLUSH_REASON_TEXTURE_HAZARD,
	PGS_FLUSH_REASON_COPY_HAZARD,
	PGS_FLUSH_REASON_SUBMISSION_FLUSH,
	PGS_FLUSH_REASON_PRESSURE_FLUSH,
	PGS_FLUSH_REASON_HOST_ACCESS
} pgs_flush_reason;

/* How a cached texture is to be uploaded */
typedef enum pgs_upload_strategy
{
	PGS_UPLOAD_GPU,
	PGS_UPLOAD_CPU
} pgs_upload_strategy;

/* A rect of a palette's pages, and the CLUT slots it writes */
typedef struct pgs_page_rect_clut
{
	pgs_page_rect rect;
	uint32_t csa_mask;
} pgs_page_rect_clut;

/* What the tracker asks of its host. An image is the host's, one
 * reference to it handed to the tracker with a cached texture: recycled
 * gives it back when the texture goes, released when the tracker goes. */
typedef struct pgs_page_tracker_host
{
	void *ctx;
	void (*flush)(void *ctx, uint32_t flags, pgs_flush_reason reason);
	void (*sync_host_vram_page)(void *ctx, uint32_t page, uint32_t block_mask);
	void (*sync_vram_host_page)(void *ctx, uint32_t page);
	void (*sync_shadow_page)(void *ctx, uint32_t page);
	void (*invalidate_texture_hash)(void *ctx, uint64_t hash, int clut);
	void (*forget_in_render_pass_memoization)(void *ctx);
	void (*recycle_image)(void *ctx, void *image);
	void (*release_image)(void *ctx, void *image);
	void (*forget_short_term_textures)(void *ctx);
	uint64_t (*query_timeline)(void *ctx);
	void (*mark_texture_state_dirty_with_flush)(void *ctx);
} pgs_page_tracker_host;

typedef struct pgs_cached_texture pgs_cached_texture;

/* A list entry: a texture, the blocks and bits of its pages it reads,
 * and the palette instance it was cached with */
typedef struct pgs_texture_masked
{
	pgs_cached_texture *tex;
	uint32_t block_mask;
	uint32_t write_mask;
	uint32_t clut_instance;
} pgs_texture_masked;

typedef struct pgs_page_state pgs_page_state;
typedef struct pgs_texture_slab pgs_texture_slab;

/* A list of page indices, each page in it at most once */
typedef struct pgs_page_list
{
	uint32_t *pages;
	uint32_t count;
} pgs_page_list;

typedef struct pgs_page_tracker
{
	pgs_page_tracker_host host;
	pgs_page_state *pages;
	uint32_t page_mask;
	uint32_t page_room;    /* a page's cached textures at most */
	uint32_t max_textures; /* the palette list's at most */
	/* one allocation: every page's two lists, then the palette list */
	pgs_texture_masked *lists;
	pgs_texture_masked *palette;
	uint32_t palette_count;
	/* the cached textures: slabs of free slots, and the live ones by hash */
	pgs_texture_slab *slabs;
	pgs_cached_texture *free_textures;
	pgs_cached_texture **map;
	uint32_t map_mask;
	uint32_t map_count;
	uint64_t timeline;
	uint32_t csa_written_mask;
	uint32_t pending_fb_write_page_lo;
	uint32_t pending_fb_write_page_hi;
	uint32_t pending_fb_write_mask;
	/* one allocation: the page lists below */
	uint32_t *page_lists;
	pgs_page_list accessed_fb_pages;
	pgs_page_list accessed_cache_pages;
	pgs_page_list accessed_copy_pages;
	pgs_page_list accessed_readback_pages;
	pgs_page_list accessed_shadow_pages;
	pgs_page_list short_term_cache_pages;
	pgs_page_list potential_invalidated;
	int memory_pressure;
	uint64_t textures_given_up;  /* textures given up for a list's room */
	uint64_t short_term_forgets; /* writes that forgot a pass's short-term textures */
} pgs_page_tracker;

/* Made with its host, holding nothing until pages are set */
void pgs_page_tracker_init(pgs_page_tracker *t, const pgs_page_tracker_host *host);
/* Everything given back, every image still held released */
void pgs_page_tracker_free(pgs_page_tracker *t);
/* num_pages (a power of two) pages, and room for max_textures cached
 * textures, all made now: false where there was no memory */
int pgs_page_tracker_set_num_pages(pgs_page_tracker *t, uint32_t num_pages, uint32_t max_textures);

void pgs_page_tracker_clear_cache_pages(pgs_page_tracker *t);
void pgs_page_tracker_clear_copy_pages(pgs_page_tracker *t);

void pgs_page_tracker_mark_external_write(pgs_page_tracker *t, const pgs_page_rect *rect);
void pgs_page_tracker_mark_fb_write(pgs_page_tracker *t, const pgs_page_rect *rect);
void pgs_page_tracker_mark_fb_read(pgs_page_tracker *t, const pgs_page_rect *rect);
void pgs_page_tracker_mark_transfer_write(pgs_page_tracker *t, const pgs_page_rect *rect);
/* Whether the copy reads what it writes (a shadow page then) */
int pgs_page_tracker_mark_transfer_copy(pgs_page_tracker *t, const pgs_page_rect *dst, const pgs_page_rect *src);
void pgs_page_tracker_invalidate_texture_cache(pgs_page_tracker *t, uint32_t clut_instance_match);
void pgs_page_tracker_invalidate_fb_write_short_term_references(pgs_page_tracker *t);
void pgs_page_tracker_mark_texture_read(pgs_page_tracker *t, const pgs_page_rect *rect);
void pgs_page_tracker_register_cached_clut_clobber(pgs_page_tracker *t, const pgs_page_rect_clut *rect);

/* A texture cached by hash over level_rects, image (one of the host's
 * references, layers its array layers) kept until it goes; a hash not
 * cached already (find_cached_texture first) */
pgs_upload_strategy pgs_page_tracker_register_cached_texture(pgs_page_tracker *t, const pgs_page_rect *level_rects,
	uint32_t num_levels, uint32_t csa_mask, uint32_t clut_instance, uint64_t hash, void *image, uint32_t layers);
/* A texture of the render pass only, with no image */
void pgs_page_tracker_register_short_term_cached_texture(pgs_page_tracker *t, const pgs_page_rect *level_rects,
	uint32_t num_levels, uint64_t hash);
/* The image of the texture cached by hash (still the tracker's), NULL */
void *pgs_page_tracker_find_cached_texture(const pgs_page_tracker *t, uint64_t hash);

uint64_t pgs_page_tracker_get_host_read_timeline(const pgs_page_tracker *t, const pgs_page_rect *rect);
uint64_t pgs_page_tracker_get_host_write_timeline(const pgs_page_tracker *t, const pgs_page_rect *rect);
uint64_t pgs_page_tracker_get_submitted_host_write_timeline(const pgs_page_tracker *t, const pgs_page_rect *rect);
int pgs_page_tracker_acquire_host_write(const pgs_page_tracker *t, const pgs_page_rect *rect, uint64_t max_timeline);
void pgs_page_tracker_commit_host_write(pgs_page_tracker *t, const pgs_page_rect *rect);
void pgs_page_tracker_commit_punchthrough_host_write(pgs_page_tracker *t, const pgs_page_rect *rect);

void pgs_page_tracker_flush_render_pass(pgs_page_tracker *t, pgs_flush_reason reason);
uint64_t pgs_page_tracker_mark_submission_timeline(pgs_page_tracker *t, pgs_flush_reason reason);

int pgs_page_tracker_texture_may_super_sample(const pgs_page_tracker *t, const pgs_page_rect *rect);
int pgs_page_tracker_page_has_fb_read_write(const pgs_page_tracker *t, const pgs_page_rect *rect);
int pgs_page_tracker_page_has_fb_write(const pgs_page_tracker *t, const pgs_page_rect *rect);
int pgs_page_tracker_page_is_copy_cached_sensitive(const pgs_page_tracker *t, const pgs_page_rect *rect);

void pgs_page_tracker_mark_memory_pressure(pgs_page_tracker *t);
void pgs_page_tracker_flush_if_memory_pressure(pgs_page_tracker *t);

#ifdef __cplusplus
}
}
#endif

#endif
