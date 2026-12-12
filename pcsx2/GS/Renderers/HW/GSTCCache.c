/* See GSTCCache.h. C89. */
#include <stdlib.h>
#include <string.h>

#include <memalign.h>

#include "GSTCCache.h"
#include "GSObjectPool.h"
#include "GSTCPaletteSource.h"
#include "GSTCRelayout.h"
#include "GSTCSourceUpdate.h"
#include "GSTCTargetOps.h"
#include "GSTCTargets.h"
#include "GSTCTranslate.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSStableMap.h"
#include "../../GSBackend.h"
#include "../../GSOffset.h"
#include "../../GSOptionEnums.h"
#include "../../GSPsm.h"
#include "../../GSRegs.h"

/* GS_TC_FULL_TRANSFERS builds the core that moves every texture and
 * readback whole, for tests/gstransfer to hold this one's pictures and
 * local memory against */
#ifdef GS_TC_FULL_TRANSFERS
#define GS_TC_PARTIAL_TRANSFERS 0
#else
#define GS_TC_PARTIAL_TRANSFERS 1
#endif

/* (the scratch's alignment, as the vectors') */
#define TC_SCRATCH_ALIGN 32

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))

gs_tc* g_tc;

/* The hash cache's entries, in their stable map's nodes */
static gs_node_pool_t s_hash_nodes =
	GS_NODE_POOL_INIT(GS_STABLE_MAP_NODE_SIZE(sizeof(gs_tc_hash_key), sizeof(gs_tc_hash_entry)), 16);

/* --- the calls the views make --- */

static void src_destroy(gs_tc_source* s)
{
	gs_tc_source_delete(s, &g_tc->source_memory);
}

void gs_tc_target_destroy(gs_tc_target* t)
{
	gs_tc_target_release(t, &g_tc->target_memory);
	gs_tc_target_pool_give(t);
}

gs_tc_update_env gs_tc_update_env_of(gs_tc* tc)
{
	gs_tc_update_env e;
	e.mem = tc->host.mem;
	e.scratch = tc->scratch;
	e.no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e.partial = GS_TC_PARTIAL_TRANSFERS != 0;
	return e;
}

void gs_tc_target_update(gs_tc_target* t, bool cannot_scale)
{
	const gs_tc_update_env e = gs_tc_update_env_of(g_tc);
	gs_tc_target_update_dirty(t, cannot_scale, &e);
}

void gs_tc_target_apply_dirty(gs_tc_target* t)
{
	gs_tc_target_update(t, false);
}

static void update_plain(gs_tc_target* t)
{
	gs_tc_target_update(t, false);
}

static void update_ctx(void* ctx, gs_tc_target* t)
{
	(void)ctx;
	gs_tc_target_update(t, false);
}

static void update_if_dirty(void* ctx, gs_tc_target* t, const int rc[4])
{
	const gs_tc_update_env e = gs_tc_update_env_of((gs_tc*)ctx);
	gs_tc_target_update_if_dirty_intersects(t, rc, &e);
}

static void read_init(void* ctx, void* reads)
{
	(void)ctx;
	((gs_tc_read_batch*)reads)->count = 0;
	((gs_tc_read_batch*)reads)->shared_used = 0;
}

static void read_queue(void* ctx, void* reads, gs_tc_target* t, const int r[4], u32 channels)
{
	gs_tc_read_batch_queue(gs_tc_rb_of((gs_tc*)ctx), (gs_tc_read_batch*)reads, t, r, channels);
}

static void read_store(void* ctx, void* reads)
{
	gs_tc_read_batch_store(gs_tc_rb_of((gs_tc*)ctx), (gs_tc_read_batch*)reads);
}

static void drop_destroy(void* ctx, gs_tc_target* t)
{
	(void)ctx;
	gs_tc_target_destroy(t);
}

static void life_remove_all(void* ctx)
{
	gs_tc_remove_all((gs_tc*)ctx, true, true, false);
}

/* A lookup's arguments, as the C++ defaults had them */
static void lookup_args(const gs_tc* tc, gs_tc_lookup_args* a, GIFRegTEX0 TEX0, const int size[2], float scale, int type, bool is_frame,
	const gs_tc_target* keep)
{
	memset(a, 0, sizeof(*a));
	a->TEX0 = TEX0;
	a->base_block = TEX0.TBP0;
	a->vm_bytes = tc->host.mem && tc->host.mem->m_vm_bytes == 2u * VM_SIZE ? 2u * VM_SIZE : VM_SIZE;
	a->size[0] = size[0];
	a->size[1] = size[1];
	a->scale = scale;
	a->type = type;
	a->used = true;
	a->is_frame = is_frame;
	a->preload = GSConfig.PreloadFrameWithGSData;
	a->preserve_rgb = true;
	a->preserve_alpha = true;
	a->keep = keep;
}

static gs_tc_target* lookup_display(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale)
{
	gs_tc_lookup_args a;
	lookup_args((const gs_tc*)ctx, &a, TEX0, size, scale, GS_TC_RENDER_TARGET, true, NULL);
	return gs_tc_find_target(gs_tc_lookup_env_of((gs_tc*)ctx), &a);
}

gs_tc_target* gs_tc_target_for(gs_tc* tc, GIFRegTEX0 TEX0, const int size[2], float scale, int type, const gs_tc_target* keep)
{
	static const int zero[4] = {0, 0, 0, 0};
	gs_tc_lookup_args a;
	gs_tc_target* t;
	lookup_args(tc, &a, TEX0, size, scale, type, false, keep);
	t = gs_tc_find_target(gs_tc_lookup_env_of(tc), &a);
	if (!t)
		t = gs_tc_new_target(gs_tc_create_env_of(tc), TEX0, size, size, scale, type, true, 0, false, GSConfig.PreloadFrameWithGSData,
			true, zero, NULL);
	return t;
}

static gs_tc_target* move_target_for(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale, int type, const gs_tc_target* keep)
{
	return gs_tc_target_for((gs_tc*)ctx, TEX0, size, scale, type, keep);
}

static void move_invalidate(void* ctx, u32 bp, u32 bw, u32 psm, const int r[4])
{
	/* (at the width local memory's offset rounds it to) */
	const gs_offset o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	gs_tc_invalidate_write(gs_tc_invalidate_env_of((gs_tc*)ctx), bp, gs_offset_bw(&o), psm, r, false, NULL, 0);
}

static void move_shuffle_draw(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg)
{
	gs_tc* const tc = (gs_tc*)ctx;
	tc->host.shuffle_draw(tc->host.ctx, t, bbox, read_ba, write_rg);
}

/* --- the views --- */

gs_tc_readback* gs_tc_rb_of(gs_tc* tc)
{
	tc->rb.half_pixel_offset = GSConfig.UserHacks_HalfPixelOffset;
	tc->rb.partial = GS_TC_PARTIAL_TRANSFERS != 0;
	return &tc->rb;
}

gs_tc_hash_read gs_tc_hash_read_of(gs_tc* tc, const struct gs_draw_query* q)
{
	gs_tc_hash_read rd;
	rd.mem = tc->host.mem;
	rd.q = q;
	rd.scratch = tc->scratch;
	rd.preloading = GSConfig.TexturePreloading;
	rd.mipmap_mode = GSConfig.HWMipmapMode;
	rd.partial = GS_TC_PARTIAL_TRANSFERS;
	return rd;
}

const gs_tc_drop_env* gs_tc_drop_env_of(gs_tc* tc)
{
	gs_tc_drop_env* const e = &tc->drop_env;
	e->ctx = tc;
	e->lists[0] = &tc->dst[0];
	e->lists[1] = &tc->dst[1];
	e->page_read_draw = tc->rb.page_read_draw;
	e->upper_page_read_draw = tc->rb.upper_page_read_draw;
	e->download = GSConfig.HWDownloadMode == GS_DOWNLOAD_ENABLED;
	e->reads = &tc->drop_reads;
	e->read_init = read_init;
	e->read_queue = read_queue;
	e->read_store = read_store;
	e->destroy = drop_destroy;
	e->memory = &tc->target_memory;
	return e;
}

const gs_tc_life_env* gs_tc_life_env_of(gs_tc* tc)
{
	gs_tc_life_env* const e = &tc->life_env;
	e->drop_env = gs_tc_drop_env_of(tc);
	e->drop = &tc->drop;
	e->park = &tc->park;
	e->snap = &tc->snap;
	e->upscale = tc->host.upscale(tc->host.ctx);
	e->remove_all = life_remove_all;
	return e;
}

const gs_tc_create_env* gs_tc_create_env_of(gs_tc* tc)
{
	gs_tc_create_env* const e = &tc->create_env;
	e->life = gs_tc_life_env_of(tc);
	e->transfers = tc->host.transfers;
	e->rb = &tc->rb;
	e->offsets = &tc->offsets;
	e->no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e->update = update_ctx;
	e->lookup_display = lookup_display;
	e->ctx = tc;
	return e;
}

const gs_tc_lookup_env* gs_tc_lookup_env_of(gs_tc* tc)
{
	gs_tc_lookup_env* const e = &tc->lookup_env;
	e->create = gs_tc_create_env_of(tc);
	e->heights = &tc->heights;
	e->update_target = update_plain;
	e->native_palette_draw = GSConfig.UserHacks_NativePaletteDraw;
	e->hpo_native = GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NATIVE;
	e->clip_control = g_gs_device_c->m_features.clip_control;
	return e;
}

const gs_tc_invalidate_env* gs_tc_invalidate_env_of(gs_tc* tc)
{
	gs_tc_invalidate_env* const e = &tc->invalidate_env;
	e->src = &tc->src;
	e->src_destroy = src_destroy;
	e->drop_env = gs_tc_drop_env_of(tc);
	e->park = &tc->park;
	e->rb = gs_tc_rb_of(tc);
	e->offsets = &tc->offsets;
	e->preloading = GSConfig.TexturePreloading;
	e->partial_off = GSConfig.UserHacks_DisablePartialInvalidation;
	e->downloads = GSConfig.HWDownloadMode == GS_DOWNLOAD_ENABLED;
	e->no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e->update = update_ctx;
	e->ctx = tc;
	return e;
}

const gs_tc_move_env* gs_tc_move_env_of(gs_tc* tc)
{
	gs_tc_move_env* const e = &tc->move_env;
	e->ctx = tc;
	e->lists[0] = &tc->dst[0];
	e->lists[1] = &tc->dst[1];
	e->heights = &tc->heights;
	e->offsets = &tc->offsets;
	e->remaps = &tc->move_remaps;
	e->state = &tc->move_state;
	e->no_partial_copy = GSConfig.Renderer == GS_RENDERER_DX11 || GSConfig.Renderer == GS_RENDERER_DX12;
	e->update = update_ctx;
	e->update_if_dirty = update_if_dirty;
	e->target_for = move_target_for;
	e->invalidate = move_invalidate;
	e->shuffle_draw = move_shuffle_draw;
	return e;
}

const gs_tc_sources_env* gs_tc_sources_env_of(gs_tc* tc)
{
	gs_tc_sources_env* const e = &tc->sources_env;
	tc->sources_rd = gs_tc_hash_read_of(tc, NULL);
	e->src = &tc->src;
	e->src_destroy = src_destroy;
	e->drop_env = gs_tc_drop_env_of(tc);
	e->lists[GS_TC_RENDER_TARGET] = &tc->dst[GS_TC_RENDER_TARGET];
	e->lists[GS_TC_DEPTH_STENCIL] = &tc->dst[GS_TC_DEPTH_STENCIL];
	e->palettes = &tc->palette_map;
	e->clut = tc->host.clut;
	e->gpu_clut = tc->host.gpu_clut(tc->host.ctx);
	e->rd = &tc->sources_rd;
	e->temporary = &tc->temporary;
	e->source_memory = &tc->source_memory;
	e->target_memory = &tc->target_memory;
	e->heights = &tc->heights;
	e->update_target = update_plain;
	e->offsets = &tc->offsets;
	e->hash = &tc->hash;
	e->park = &tc->park;
	e->drop = &tc->drop;
	e->rb = gs_tc_rb_of(tc);
	e->transfers = tc->host.transfers;
	e->no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e->tex_in_rt = (int)GSConfig.UserHacks_TextureInsideRt;
	e->cpu_fb_conversion = GSConfig.UserHacks_CPUFBConversion;
	e->indexed4 = g_gs_device_c->m_features.indexed4_conversion;
	e->gpu_palette = GSConfig.GPUPaletteConversion;
	e->preload_frame = GSConfig.PreloadFrameWithGSData;
	e->frame_or_z = tc->host.frame_or_z;
	e->frame_block = tc->host.frame_block;
	e->zbuf_block = tc->host.zbuf_block;
	e->frame_fbmsk = tc->host.frame_fbmsk;
	e->offset_draw = tc->host.offset_draw;
	e->frame_shares_texture = tc->host.frame_shares_texture;
	e->channel_shuffle = tc->host.channel_shuffle;
	e->draw_query = tc->host.draw_query;
	e->ctx = tc->host.ctx;
	return e;
}

u64 gs_tc_target_budget(void)
{
	const float scale = GSConfig.UpscaleMultiplier > 0.0f ? GSConfig.UpscaleMultiplier : 1.0f;
	return (u64)((float)VM_SIZE * scale * scale) * GS_TC_TARGET_LIVE_SETS;
}

/* --- made and freed --- */

void gs_tc_init(gs_tc* tc, const gs_tc_host* host)
{
	memset(tc, 0, sizeof(*tc));
	tc->host = *host;
	g_tc = tc;
	tc->move_state.expected_src_bp = -1;
	tc->move_state.remembered_src_bp = -1;
	tc->move_state.expected_dst_bp = -1;
	tc->move_state.remembered_dst_bp = -1;
	gs_tc_source_map_init(&tc->src);
	if (host->mem && host->mem->m_vm_bytes == 2u * VM_SIZE)
		(void)gs_tc_source_map_init_physical(&tc->src);
	gs_fast_list_init(&tc->dst[0], sizeof(gs_tc_target*));
	gs_fast_list_init(&tc->dst[1], sizeof(gs_tc_target*));
	tc->lists[0] = &tc->dst[0];
	tc->lists[1] = &tc->dst[1];
	gs_fast_list_init(&tc->heights, sizeof(gs_tc_target_height));

	gs_tc_source_pool_init(sizeof(gs_tc_source), GS_TC_SOURCE_POOL_SIZE);
	gs_tc_target_pool_init(sizeof(gs_tc_target), GS_TC_TARGET_POOL_SIZE);
	gs_tc_palette_pools_init();
	gs_tc_palette_map_init(&tc->palette_map, &tc->source_memory);
	/* a hash cache entry for every texture the pools hold */
	gs_node_pool_reserve(&s_hash_nodes, GS_TEXTURE_OBJECTS);
	gs_tc_target_ops_init();
	gs_tc_relayout_bind(&tc->target_memory, &tc->heights);
	gs_tc_merged_init();
	gs_tc_target_update_init();
	gs_tc_move_scratch_init();
	/* (the target lists' arrays from the source map's heap: they are
	 * emptied before it goes) */
	if (tc->src.heap.base)
	{
		gs_fast_list_use_heap(&tc->dst[0], &tc->src.heap);
		gs_fast_list_use_heap(&tc->dst[1], &tc->src.heap);
		gs_fast_list_use_heap(&tc->heights, &tc->src.heap);
	}
	gs_tc_snapshots_init(&tc->snap, &tc->src.heap);
	tc->scratch = (u8*)memalign_alloc(TC_SCRATCH_ALIGN, GS_TC_SCRATCH_SIZE);
	gs_tc_surface_offset_cache_init(&tc->offsets);
	gs_tc_readback_init(&tc->rb);
	/* The host backing is immutable for this cache lifetime. Bind before
	 * an initial state restore, even when no readback view was requested. */
	tc->rb.mem = tc->host.mem;
	/* (all of each now, for none of it mid-game: an entry holds a
	 * texture, and there are no more than the device's objects) */
	gs_tc_hash_init(&tc->hash, &s_hash_nodes, GS_TEXTURE_OBJECTS);
	/* (LRPS2_TEST_NO_AUTO_INDEX: every palette expanded, as before, for
	 * the tests to hold the index textures against) */
	tc->hash.auto_index = !getenv("LRPS2_TEST_NO_AUTO_INDEX");
}

void gs_tc_free(gs_tc* tc)
{
	gs_tc_remove_all(tc, true, true, true);
	gs_tc_snapshots_free(&tc->snap);
	gs_tc_readback_release(&tc->rb);
	gs_tc_move_remaps_clear(&tc->move_remaps);
	gs_tc_hash_free(&tc->hash);
	gs_tc_palette_map_free(&tc->palette_map);
	gs_flat_map_free(&tc->offsets);
	memalign_free(tc->scratch);
	tc->scratch = NULL;
	gs_tc_target_ops_free();
	gs_tc_merged_free();
	gs_tc_target_update_free();
	gs_tc_move_scratch_free();
	/* (the lists before the heap they came from) */
	gs_fast_list_clear(&tc->heights);
	gs_fast_list_clear(&tc->dst[1]);
	gs_fast_list_clear(&tc->dst[0]);
	gs_tc_source_map_free(&tc->src);
	if (g_tc == tc)
		g_tc = NULL;
}

/* --- the cache as a whole --- */

void gs_tc_drop_temporary(gs_tc* tc)
{
	if (!tc->temporary)
		return;
	/* (it holds its hash cache entry as one in the map does) */
	if (tc->temporary->m_from_hash_cache)
		gs_tc_hash_release(tc->temporary->m_from_hash_cache);
	gs_tc_source_delete(tc->temporary, &tc->source_memory);
	tc->temporary = NULL;
}

void gs_tc_drop_sources_of(gs_tc* tc, const gs_tc_target* t)
{
	u32 i;
	/* (the temporary is the one source not in the map) */
	if (tc->temporary && tc->temporary->m_from_target == t)
		gs_tc_drop_temporary(tc);
	/* (downwards: a source taken out has the last moved into its place) */
	for (i = tc->src.count; i-- > 0;)
	{
		gs_tc_source* const s = tc->src.surfaces[i];
		if (s->m_from_target == t)
			gs_tc_source_map_remove_at(&tc->src, s, src_destroy);
	}
}

void gs_tc_invalidate_sources_from_target(const gs_tc_target* t)
{
	gs_tc_drop_sources_of(g_tc, t);
}

void gs_tc_remove_all(gs_tc* tc, bool sources, bool targets, bool hash_cache)
{
	if (sources || targets)
	{
		/* (the temporary first: it is not in the map, and holds a target
		 * that may be about to go) */
		gs_tc_drop_temporary(tc);
		gs_tc_source_map_remove_all(&tc->src, src_destroy);
		gs_tc_palette_map_clear(&tc->palette_map);
		tc->source_memory = 0;
	}

	if (targets)
	{
		int type;
		u32 slot;
		for (type = 0; type < 2; type++)
		{
			u16 i;
			for (i = gs_fast_list_first(&tc->dst[type]); i; i = gs_fast_list_next(&tc->dst[type], i))
				gs_tc_target_destroy(TC_ITEM(&tc->dst[type], i));
			gs_fast_list_clear(&tc->dst[type]);
		}
		gs_fast_list_clear(&tc->heights);
		gs_flat_map_clear(&tc->offsets);
		gs_tc_park_delete(&tc->park, gs_tc_drop_env_of(tc));
		tc->target_memory = 0;
		gs_tc_move_remaps_clear(&tc->move_remaps);
		gs_tc_page_reads_clear(&tc->rb);
		if (!tc->snap.keep)
			for (slot = 0; slot < GS_TC_TARGET_SNAPSHOTS; slot++)
				gs_tc_snapshot_discard(gs_tc_life_env_of(tc), slot);
	}

	if (hash_cache)
		gs_tc_hash_clear(&tc->hash);
}

void gs_tc_release_device(gs_tc* tc)
{
	const bool keep = tc->snap.keep;
	tc->snap.keep = false;
	gs_tc_remove_all(tc, true, true, true);
	tc->snap.keep = keep;
	gs_tc_readback_release(&tc->rb);
}

void gs_tc_readback_all(gs_tc* tc)
{
	const gs_tc_drop_env* const env = gs_tc_drop_env_of(tc);
	gs_tc_drop* d;
	int type;

	gs_tc_park_flush(&tc->park, &tc->drop, 0, 0xFFFFFFFFu, env);
	if (!(d = gs_tc_drop_begin(&tc->drop, env)))
		return;
	for (type = 0; type < 2; type++)
	{
		u16 i;
		for (i = gs_fast_list_first(&tc->dst[type]); i; i = gs_fast_list_next(&tc->dst[type], i))
			gs_tc_drop_queue(d, TC_ITEM(&tc->dst[type], i), env);
	}
	gs_tc_read_batch_store(gs_tc_rb_of(tc), &tc->drop_reads);
	gs_tc_drop_end(d);
}

void gs_tc_inc_age(gs_tc* tc)
{
	/* Targets a second unused go (they are not destroyed while covered:
	 * Xenosaga 2 needs 240 frames, FFX's intro and Disgaea 2's FMV leave
	 * old images a few frames); remembered sizes after two seconds,
	 * enough for loading screens */
	const int max_rt_age = 60;
	const u32 max_size_age = 120;

	gs_tc_source_map_age(&tc->src, GSConfig.TexturePreloading, src_destroy);
	gs_tc_source_map_trim(&tc->src, GS_TC_SOURCE_KEEP, src_destroy);
	gs_tc_hash_age(&tc->hash);
	gs_tc_age_targets(&tc->park, &tc->drop, max_rt_age, gs_tc_drop_env_of(tc));
	gs_tc_enforce_budget(&tc->park, &tc->drop, gs_tc_target_budget(), &tc->budget_warned_mb, gs_tc_drop_env_of(tc));
	gs_tc_target_heights_age(&tc->heights, max_size_age);
}

void gs_tc_drop_sub_targets(gs_tc* tc, const gs_tc_target* rt)
{
	gs_fast_list* const l = &tc->dst[GS_TC_RENDER_TARGET];
	u16 i;
	if (!rt)
		return;
	for (i = gs_fast_list_first(l); i;)
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		const u16 next = gs_fast_list_next(l, i);
		if (t->m_base_block > rt->m_base_block && t->m_end_block < rt->m_end_block && t->m_TEX0.TBW == rt->m_TEX0.TBW &&
			t->m_base_block < t->m_end_block)
		{
			/* (the sources it made go with it) */
			gs_tc_drop_sources_of(tc, t);
			gs_fast_list_erase(l, i);
			gs_tc_target_destroy(t);
		}
		i = next;
	}
}

static u64 tex_bytes(const gs_texture* t)
{
	return (u64)(u32)(t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4));
}

void gs_tc_replace_source_texture(gs_tc* tc, gs_tc_source* s, GS_TC_TEX* tex, float scale, int w, int h, gs_tc_hash_entry* hc,
	bool shared)
{
	if (s->m_from_hash_cache)
		gs_tc_hash_release(s->m_from_hash_cache);
	else if (!s->m_shared_texture)
	{
		tc->source_memory -= tex_bytes((const gs_texture*)s->m_texture);
		gs_device_recycle(g_gs_device_c, (gs_texture*)s->m_texture);
	}

	s->m_texture = tex;
	s->m_shared_texture = shared;
	s->m_from_hash_cache = hc;
	s->m_unscaled_size.x = w;
	s->m_unscaled_size.y = h;
	s->m_scale = scale;

	if (s->m_from_hash_cache)
		s->m_from_hash_cache->refcount++;
	else if (!s->m_shared_texture)
		tc->source_memory += tex_bytes((const gs_texture*)s->m_texture);
}

gs_tc_target* gs_tc_page_owner(gs_tc* tc, u32 BP, u32 BW, u32 PSM, int* x, int* y, int page_in_draw)
{
	gs_fast_list* const l = &tc->dst[GS_TC_RENDER_TARGET];
	u16 stale;
	gs_tc_target* const owner = gs_tc_find_page_owner(l, BP, BW, PSM, x, y, page_in_draw, &stale);
	if (owner && stale)
	{
		/* an older target of the same layout at the draw's base goes */
		gs_tc_target* const t = TC_ITEM(l, stale);
		gs_tc_drop_sources_of(tc, t);
		gs_fast_list_erase(l, stale);
		gs_tc_target_destroy(t);
	}
	return owner;
}

void gs_tc_flush_parked_rect(gs_tc* tc, u32 bp, u32 bw, u32 psm, const int r[4])
{
	if (!tc->park.count || !(r[0] < r[2] && r[1] < r[3]))
		return;
	gs_tc_park_flush(&tc->park, &tc->drop, gs_psm_start_block(bp, bw, psm, r[0], r[1]),
		gs_psm_end_block_unwrapped(bp, bw, psm, r[2], r[3]), gs_tc_drop_env_of(tc));
}

void gs_tc_sync_local_mem(gs_tc* tc, u32 bp, u32 bw, u32 psm, const int r[4], bool full_flush)
{
	gs_tc_read_batch b;
	gs_tc_flush_parked_rect(tc, bp, bw, psm, r);
	b.count = 0;
	b.shared_used = 0;
	gs_tc_invalidate_reads(gs_tc_invalidate_env_of(tc), bp, bw, psm, r, full_flush, &b);
	gs_tc_read_batch_store(gs_tc_rb_of(tc), &b);
}

/* --- the C API the HW state uses (GSRendererHWState.h) --- */

gs_tc_target* gs_tc_lookup_target(const GIFRegTEX0* TEX0, gs_point size, float scale, int type)
{
	int sz[2];
	gs_tc_lookup_args a;
	sz[0] = size.x;
	sz[1] = size.y;
	lookup_args(g_tc, &a, *TEX0, sz, scale, type, false, NULL);
	return gs_tc_find_target(gs_tc_lookup_env_of(g_tc), &a);
}

gs_tc_target* gs_tc_lookup_target_ex(const GIFRegTEX0* TEX0, gs_point size, float scale, int type, bool used, u32 fbmask,
	bool is_frame, bool preload, bool preserve_rgb, bool preserve_alpha, const int draw_rc[4])
{
	int sz[2];
	gs_tc_lookup_args a;
	sz[0] = size.x;
	sz[1] = size.y;
	lookup_args(g_tc, &a, *TEX0, sz, scale, type, is_frame, NULL);
	a.used = used;
	a.fbmask = fbmask;
	a.preload = preload;
	a.preserve_rgb = preserve_rgb;
	a.preserve_alpha = preserve_alpha;
	memcpy(a.draw_rect, draw_rc, sizeof(a.draw_rect));
	return gs_tc_find_target(gs_tc_lookup_env_of(g_tc), &a);
}

gs_tc_target* gs_tc_create_target(const GIFRegTEX0* TEX0, gs_point size, gs_point valid_size, float scale, int type, bool used,
	u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rc[4])
{
	int sz[2], vs[2];
	sz[0] = size.x;
	sz[1] = size.y;
	vs[0] = valid_size.x;
	vs[1] = valid_size.y;
	return gs_tc_new_target(gs_tc_create_env_of(g_tc), *TEX0, sz, vs, scale, type, used, fbmask, is_frame, preload,
		preserve_target, draw_rc, NULL);
}

GS_TC_TEX* gs_tc_lookup_palette_object(const u32* clut, u16 pal, bool need_gs_texture)
{
	/* (the reference given straight back: the map owns the palette, and
	 * no caller outlives the draw) */
	gs_tc_palette* const palette = gs_tc_palette_map_lookup(&g_tc->palette_map, clut, pal, need_gs_texture);
	if (!palette)
		return NULL;
	gs_tc_palette_release(palette);
	return palette->m_tex_palette;
}

void gs_tc_invalidate_video_mem_type(int type, u32 bp)
{
	gs_tc_invalidate_type(gs_tc_drop_env_of(g_tc), type, bp, PSMCT32, 0, false, NULL);
}

void gs_tc_invalidate_temporary_source(void)
{
	gs_tc_drop_temporary(g_tc);
}

void gs_tc_target_scale_rt_alpha(gs_tc_target* t)
{
	gs_tc_target_rt_alpha(t, true);
}

void gs_tc_flush_parked(u32 bp, u32 end_bp)
{
	gs_tc_park_flush(&g_tc->park, &g_tc->drop, bp, end_bp, gs_tc_drop_env_of(g_tc));
}

void gs_tc_invalidate_video_mem(const gs_offset* off, const int r[4])
{
	gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), off->bp, gs_offset_bw(off), off->psm, r, true, NULL, 0);
}

void gs_tc_invalidate_local_mem(const gs_offset* off, const int r[4])
{
	gs_tc_sync_local_mem(g_tc, off->bp, gs_offset_bw(off), off->psm, r, false);
}
