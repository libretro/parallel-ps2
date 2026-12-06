// SPDX-FileCopyrightText: 2002-2023 PCSX2 Dev Team
// SPDX-License-Identifier: LGPL-3.0+

#include "common/Pcsx2Defs.h"
#include <memalign.h>
#include <limits.h>
#include <math.h>
#include <string.h>
#include <inttypes.h>
#ifdef __APPLE__
#include <stdlib.h>
#else
#include <malloc.h>
#endif

#include "common/Align.h"
#include "GS/Renderers/Common/GSKeyHash.h"
#include "common/MathUtils.h"

#include "GSTextureCache.h"
#include "GS/GSAlphaRange.h"
#include "GSSurfaceSearch.h"
#include "../Common/GSScratch.h"
#include "GSTargetBudget.h"
#include "GSObjectPool.h"
#include "GSRendererHW.h"

#include "../../GSState.h"
#include "../../GSUtil.h"
#include <encodings/xxh3.h>
#include <new>

GSTextureCache* g_texture_cache = nullptr;

/* What reads go through: up to a whole target, 2048x2048 pixels of four
 * bytes, block aligned and at a vector-aligned pitch, which 2048 already
 * is (GS_TC_SCRATCH_SIZE) */
static u8* s_unswizzle_buffer;

/* GS_TC_FULL_TRANSFERS builds the core that moves every texture and
 * readback whole, for tests/gstransfer to hold this one's pictures and
 * local memory against. */
#ifdef GS_TC_FULL_TRANSFERS
#define GS_TC_PARTIAL_TRANSFERS 0
#else
#define GS_TC_PARTIAL_TRANSFERS 1
#endif

/* The hash cache's entries, in their GSStableMap's nodes. */
static gs_node_pool_t s_hash_cache_nodes = GS_NODE_POOL_INIT(
	GS_STABLE_MAP_NODE_SIZE(sizeof(gs_tc_hash_key), sizeof(gs_tc_hash_entry)), 16);

/* Where the copy builders put their lists of copies, which are sized by
 * page counts and dirty lists rather than anything the stack can be
 * trusted with (GSScratch.h). One per site, so none holds another's. */
static struct gs_scratch s_scratch_merged_done;
static struct gs_scratch s_scratch_merged_queue;

/* (as many copies as a page move or a merged target can have: 63 pages
 * by 64 rows of them; made with the cache) */
#define GS_TC_SCRATCH_PAGES 4096

/* --- the pools ----------------------------------------------------------
 * The pool itself is C (GSObjectPool.c). Sources and targets get a pool
 * apiece rather than sharing one by size, so a target can never land in
 * a slot sized for a source. Made with the first cache, kept after. */
/* (the C makes and destroys sources as their C struct) */
static_assert(sizeof(GSTextureCache::Source) == sizeof(gs_tc_source), "a source is its C struct");
/* (the C target lifecycle makes and copies targets as their C struct) */
static_assert(sizeof(GSTextureCache::Target) == sizeof(gs_tc_target), "a target is its C struct");
static_assert(GS_TC_PALETTE_POOL_SIZE > GSTextureCache::SOURCE_POOL_SIZE + 1,
	"a palette no source holds is always there to make room");

GSTextureCache::GSTextureCache()
{
	gs_tc_source_pool_init(sizeof(Source), SOURCE_POOL_SIZE);
	gs_tc_target_pool_init(sizeof(Target), TARGET_POOL_SIZE);
	gs_tc_palette_pools_init();
	gs_tc_palette_map_init(&m_palette_map, &m_source_memory_usage);
	/* a hash cache entry for every texture the pools hold */
	gs_node_pool_reserve(&s_hash_cache_nodes, GS_TEXTURE_OBJECTS);
	gs_tc_target_ops_init();
	gs_tc_relayout_bind(&m_target_memory_usage, m_target_heights.C());
	gs_scratch_get(&s_scratch_merged_done, GS_TC_SCRATCH_PAGES / 8);
	gs_scratch_get(&s_scratch_merged_queue, sizeof(GSDevice::MultiStretchRect) * GS_TC_SCRATCH_PAGES * 2);
	gs_tc_target_update_init();
	gs_tc_move_scratch_init();
	/* (the target lists' arrays from the source map's heap: they are
	 * emptied before it goes, declared after it) */
	if (m_src.Heap()->base)
	{
		m_dst[0].use_heap(m_src.Heap());
		m_dst[1].use_heap(m_src.Heap());
		m_target_heights.use_heap(m_src.Heap());
	}
	gs_tc_snapshots_init(&m_snap, m_src.Heap());
	s_unswizzle_buffer = (u8*)memalign_alloc(VECTOR_ALIGNMENT, GS_TC_SCRATCH_SIZE);
	gs_tc_surface_offset_cache_init(&m_surface_offset_cache);
	gs_tc_readback_init(&m_rb);
	/* (all of each now, for none of it mid-game: an entry holds a
	 * texture, and there are no more than the device's objects) */
	gs_tc_hash_init(&m_hash_cache, &s_hash_cache_nodes, GS_TEXTURE_OBJECTS);
	/* (LRPS2_TEST_NO_AUTO_INDEX: every palette expanded, as before, for
	 * the tests to hold the index textures against) */
	m_hash_cache.auto_index = !getenv("LRPS2_TEST_NO_AUTO_INDEX");
}


GSTextureCache::~GSTextureCache()
{
	RemoveAll(true, true, true);
	gs_tc_snapshots_free(&m_snap);
	gs_tc_readback_release(&m_rb);
	gs_tc_move_remaps_clear(&m_move_remaps);
	gs_tc_hash_free(&m_hash_cache);
	gs_tc_palette_map_free(&m_palette_map);
	gs_flat_map_free(&m_surface_offset_cache);

	memalign_free(s_unswizzle_buffer);
	gs_tc_target_ops_free();
	gs_scratch_free(&s_scratch_merged_done);
	gs_scratch_free(&s_scratch_merged_queue);
	gs_tc_target_update_free();
	gs_tc_move_scratch_free();
}

/* Every target goes to local memory by the drop rule, so that what each
 * page holds is the newest target's, channel by channel, as a target
 * leaving the cache would have put it: a depth buffer over a colour
 * target's pages leaves their alpha to the colour target. The targets
 * stay. The reads of a batch are recorded first and the GPU waited for
 * once; the stores follow in the same order. */
void GSTextureCache::ReadbackAll()
{
	DropBatch* drop;
	int type;

	FlushParked(0, 0xFFFFFFFFu);
	if (!(drop = DropBegin()))
		return;
	for (type = 0; type < 2; type++)
	{
		FastListIterator<Target*> it = m_dst[type].begin();
		const FastListIterator<Target*> end = m_dst[type].end();
		for (; it != end; ++it)
			DropQueue(drop, *it);
	}
	ReadBatchStore(&m_drop_reads);
	DropEnd(drop);
}

void GSTextureCache::RemoveAll(bool sources, bool targets, bool hash_cache)
{
	if (sources || targets)
	{
		/* The temporary source is not in m_surfaces - it is the one source
		 * that is never Added - so RemoveAll walked straight past it: the
		 * Source leaked, and with it its texture and its share of a
		 * palette, every time the cache was purged or destroyed with one
		 * live. Worse where targets go too, since it holds an
		 * m_from_target that the loop below is about to delete. */
		InvalidateTemporarySource();

		m_src.RemoveAll();
		gs_tc_palette_map_clear(&m_palette_map);
		m_source_memory_usage = 0;
	}

	if (targets)
	{
		for (int type = 0; type < 2; type++)
		{
			for (auto t : m_dst[type])
				delete t;

			m_dst[type].clear();
		}

		m_target_heights.clear();
		gs_flat_map_clear(&m_surface_offset_cache);
		DeleteParked();
		m_target_memory_usage = 0;
		gs_tc_move_remaps_clear(&m_move_remaps);
		ClearPageReadDraws();

		if (!m_snap.keep)
			for (u32 slot = 0; slot < TARGET_SNAPSHOTS; slot++)
				DiscardSnapshot(slot);
	}

	if (hash_cache)
	{
		gs_tc_hash_clear(&m_hash_cache);
	}
}

void GSTextureCache::ReleaseDevice()
{
	const bool keep = m_snap.keep;
	m_snap.keep = false;
	RemoveAll(true, true, true);
	m_snap.keep = keep;
	gs_tc_readback_release(&m_rb);
}

GSTextureCache::Source* GSTextureCache::LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha, bool palette)
{
	gs_tc_source_args a;
	bool as_colour;
	SourceArgs(&a, TEX0, TEXA, CLAMP, r, nullptr, possible_shuffle, linear, frame_fbp, req_color, req_alpha);
	Source* const src = static_cast<Source*>(gs_tc_lookup_depth_source(SourcesEnv(), &a, is_depth, palette, &as_colour));
	if (!as_colour)
		return src;
	/* (it could load junk from local memory, but better than no draw) */
	return LookupSource(false, TEX0, TEXA, CLAMP, r, nullptr, possible_shuffle, linear, frame_fbp, req_color, req_alpha);
}

const gs_tc_sources_env* GSTextureCache::SourcesEnv()
{
	gs_tc_sources_env* const e = &m_sources_env;
	m_sources_rd = HashRead(nullptr);
	e->src = &m_src.m;
	e->src_destroy = SourceMap::DestroyFn();
	e->drop_env = DropEnv();
	e->lists[RenderTarget] = m_dst[RenderTarget].C();
	e->lists[DepthStencil] = m_dst[DepthStencil].C();
	e->palettes = &m_palette_map;
	e->clut = g_gs_renderer->m_mem.m_clut;
	e->gpu_clut = g_gs_renderer->m_mem.m_clut.GetGPUTexture();
	e->rd = &m_sources_rd;
	e->temporary = reinterpret_cast<gs_tc_source**>(&m_temporary_source);
	e->target_memory = &m_target_memory_usage;
	e->heights = m_target_heights.C();
	e->update_target = UpdateTarget;
	e->offsets = &m_surface_offset_cache;
	e->rb = RB();
	e->transfers = &GSRendererHW::GetInstance()->m_draw_transfers;
	e->no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e->tex_in_rt = static_cast<int>(GSConfig.UserHacks_TextureInsideRt);
	e->cpu_fb_conversion = GSConfig.UserHacks_CPUFBConversion;
	e->indexed4 = g_gs_device->Features().indexed4_conversion;
	e->frame_or_z = FrameOrZ;
	e->frame_block = SourceFrameBlock;
	e->offset_draw = SourceOffsetDraw;
	e->create = SourceCreate;
	e->create_merged = SourceCreateMerged;
	e->ctx = this;
	return e;
}

bool GSTextureCache::FrameOrZ(void* ctx, u32 tbp)
{
	(void)ctx;
	return GSRendererHW::GetInstance()->IsTBPFrameOrZ(tbp);
}

GSTextureCache::Source* GSTextureCache::LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp, bool req_color, bool req_alpha)
{
	gs_tc_source_args a;
	SourceArgs(&a, TEX0, TEXA, CLAMP, r, lod, possible_shuffle, linear, frame_fbp, req_color, req_alpha);
	return static_cast<Source*>(gs_tc_lookup_source(SourcesEnv(), &a, is_color));
}

void GSTextureCache::SourceArgs(gs_tc_source_args* a, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
	const GSVector4i& r, const GSVector2i* lod, bool possible_shuffle, bool linear, u32 frame_fbp, bool req_color, bool req_alpha)
{
	a->TEX0 = TEX0;
	a->TEXA = TEXA;
	a->CLAMP = CLAMP;
	memcpy(a->r, r.v, sizeof(a->r));
	a->linear = linear;
	a->lod = lod ? lod->v : nullptr;
	a->possible_shuffle = possible_shuffle;
	a->frame_fbp = frame_fbp;
	a->req_color = req_color;
	a->req_alpha = req_alpha;
}

gs_tc_source* GSTextureCache::SourceCreate(void* ctx, const gs_tc_source_args* a, gs_tc_target* dst, bool half_right,
	int x_offset, int y_offset, int page_gather, gs_tc_region region, void* gpu_clut)
{
	const GSVector4i r(a->r[0], a->r[1], a->r[2], a->r[3]);
	SourceRegion sr;
	sr.bits = region.bits;
	return static_cast<GSTextureCache*>(ctx)->CreateSource(a->TEX0, a->TEXA, static_cast<Target*>(dst), half_right, x_offset,
		y_offset, reinterpret_cast<const GSVector2i*>(a->lod), &r, static_cast<GSTexture*>(gpu_clut), sr, page_gather);
}

gs_tc_source* GSTextureCache::SourceCreateMerged(void* ctx, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, gs_tc_region region, float scale)
{
	SourceRegion sr;
	sr.bits = region.bits;
	return static_cast<GSTextureCache*>(ctx)->CreateMergedSource(TEX0, TEXA, sr, scale);
}

u32 GSTextureCache::SourceFrameBlock(void* ctx)
{
	(void)ctx;
	return GSRendererHW::GetInstance()->GetCachedCtx()->FRAME.Block();
}

void GSTextureCache::SourceOffsetDraw(void* ctx, s32 fbp_offset, s32 zbp_offset, s32 x, s32 y)
{
	(void)ctx;
	GSRendererHW::GetInstance()->OffsetDraw(fbp_offset, zbp_offset, x, y);
}

GSTextureCache::Target* GSTextureCache::FindTargetOverlap(Target* target, int type, int psm)
{
	return static_cast<Target*>(gs_tc_find_target_overlap(m_dst[type].C(), target, static_cast<u32>(psm)));
}

const gs_tc_lookup_env* GSTextureCache::LookupEnv()
{
	gs_tc_lookup_env* const e = &m_lookup_env;
	e->create = CreateEnv();
	e->heights = m_target_heights.C();
	e->update_target = UpdateTarget;
	e->native_palette_draw = GSConfig.UserHacks_NativePaletteDraw;
	e->hpo_native = GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NATIVE;
	e->clip_control = g_gs_device->Features().clip_control;
	return e;
}

const gs_tc_create_env* GSTextureCache::CreateEnv()
{
	gs_tc_create_env* const e = &m_create_env;
	e->life = LifeEnv();
	e->transfers = &GSRendererHW::GetInstance()->m_draw_transfers;
	e->rb = &m_rb;
	e->offsets = &m_surface_offset_cache;
	e->no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e->update = UpdateTargetCtx;
	e->lookup_display = CreateLookupDisplay;
	e->ctx = this;
	return e;
}

gs_tc_target* GSTextureCache::CreateLookupDisplay(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale)
{
	return static_cast<GSTextureCache*>(ctx)->LookupTarget(TEX0, GSVector2i(size[0], size[1]), scale, RenderTarget, true, 0, true);
}

const gs_tc_invalidate_env* GSTextureCache::InvalidateEnv()
{
	gs_tc_invalidate_env* const e = &m_invalidate_env;
	e->src = &m_src.m;
	e->src_destroy = SourceMap::DestroyFn();
	e->drop_env = DropEnv();
	e->park = &m_park;
	e->rb = RB();
	e->offsets = &m_surface_offset_cache;
	e->preloading = GSConfig.TexturePreloading;
	e->partial_off = GSConfig.UserHacks_DisablePartialInvalidation;
	e->downloads = GSConfig.HWDownloadMode == GS_DOWNLOAD_ENABLED;
	e->no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e->update = UpdateTargetCtx;
	e->ctx = this;
	return e;
}

// Goal: retrieve the data from the GPU to the GS memory.
// Called each time you want to read from the GS memory.
// full_flush is set when it's a Local->Local stransfer and both src and destination are the same.
void GSTextureCache::InvalidateLocalMem(const GSOffset& off, const GSVector4i& r, bool full_flush)
{
	ReadBatch b;
	FlushParkedRect(off, r);
	b.count       = 0;
	b.shared_used = 0;
	InvalidateLocalMemReads(off, r, full_flush, &b);
	ReadBatchStore(&b);
}

const gs_tc_move_env* GSTextureCache::MoveEnv()
{
	gs_tc_move_env* const e = &m_move_env;
	e->ctx = this;
	e->lists[0] = m_dst[0].C();
	e->lists[1] = m_dst[1].C();
	e->heights = m_target_heights.C();
	e->offsets = &m_surface_offset_cache;
	e->remaps = &m_move_remaps;
	e->state = &m_move_state;
	e->no_partial_copy = GSConfig.Renderer == GS_RENDERER_DX11 || GSConfig.Renderer == GS_RENDERER_DX12;
	e->update = MoveUpdate;
	e->update_if_dirty = MoveUpdateIfDirty;
	e->target_for = MoveTargetFor;
	e->invalidate = MoveInvalidate;
	e->shuffle_draw = MoveShuffleDraw;
	return e;
}

void GSTextureCache::MoveUpdate(void* ctx, gs_tc_target* t)
{
	(void)ctx;
	static_cast<Target*>(t)->Update();
}

void GSTextureCache::MoveUpdateIfDirty(void* ctx, gs_tc_target* t, const int rc[4])
{
	(void)ctx;
	static_cast<Target*>(t)->UpdateIfDirtyIntersects(GSVector4i(rc[0], rc[1], rc[2], rc[3]));
}

gs_tc_target* GSTextureCache::MoveTargetFor(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale, int type, const gs_tc_target* keep)
{
	GSTextureCache* const tc = static_cast<GSTextureCache*>(ctx);
	const GSVector2i sz(size[0], size[1]);
	Target* t = tc->LookupTarget(TEX0, sz, scale, type, true, 0, false, GSConfig.PreloadFrameWithGSData, true, true,
		GSVector4i::zero(), false, false, false, static_cast<const Target*>(keep));
	if (!t)
		t = tc->CreateTarget(TEX0, sz, sz, scale, type);
	return t;
}

void GSTextureCache::MoveInvalidate(void* ctx, u32 bp, u32 bw, u32 psm, const int r[4])
{
	static_cast<GSTextureCache*>(ctx)->InvalidateVideoMem(g_gs_renderer->m_mem.GetOffset(bp, bw, psm),
		GSVector4i(r[0], r[1], r[2], r[3]), false);
}

void GSTextureCache::MoveShuffleDraw(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg)
{
	Target* const tgt = static_cast<Target*>(t);
	(void)ctx;
	GSHWDrawConfig& config = GSRendererHW::GetInstance()->BeginHLEHardwareDraw(tgt->m_texture, nullptr, tgt->m_scale,
		tgt->m_texture, tgt->m_scale, GSVector4i(bbox[0], bbox[1], bbox[2], bbox[3]));
	config.colormask.wrgba = (write_rg ? (1 | 2) : (4 | 8));
	config.ps.process_ba = read_ba ? 1 : 0;
	config.ps.process_rg = !read_ba ? 1 : 0;
	config.ps.process_ba = !write_rg ? 2 : 0;
	config.ps.process_rg = write_rg ? 2 : 0;
	config.ps.shuffle_across = true;
	config.ps.write_rg = write_rg;
	config.ps.shuffle = true;
	GSRendererHW::GetInstance()->EndHLEHardwareDraw(false);
}

GSTextureCache::Target* GSTextureCache::GetExactTarget(u32 BP, u32 BW, int type, u32 end_bp)
{
	return static_cast<Target*>(gs_tc_get_exact_target(m_dst[type].C(), BP, BW, end_bp));
}

// The target that holds page BP as one of its own: BP is a page boundary
// inside it, and the format and width agree, so its rows are the target's
// rows and the page is at (x, y) of it. Games address part of a buffer
// through its own base pointer (Tomb Raider Legend runs its night vision
// over the display 128 pixels at a time, each strip by the pointer to its
// first page); a target of its own at BP is a leftover of drawing such a
// strip apart from its buffer, and goes once the buffer has been drawn
// over since.
GSTextureCache::Target* GSTextureCache::FindPageOwner(u32 BP, u32 BW, u32 PSM, int& x, int& y, int page_in_draw)
{
	u16 stale;
	Target* const owner = static_cast<Target*>(gs_tc_find_page_owner(m_dst[RenderTarget].C(), BP, BW, PSM, &x, &y, page_in_draw, &stale));
	if (owner && stale)
	{
		/* an older target of the same layout at the draw's base goes */
		Target* const t = static_cast<Target*>(*static_cast<gs_tc_target**>(gs_fast_list_data(m_dst[RenderTarget].C(), stale)));
		InvalidateSourcesFromTarget(t);
		gs_fast_list_erase(m_dst[RenderTarget].C(), stale);
		delete t;
	}
	return owner;
}

bool GSTextureCache::HasTargetAt(u32 BP, u32 BW) const
{
	gs_fast_list* lists[2];
	ListsC(lists);
	return gs_tc_has_target_at(lists, BP, BW);
}

GSTextureCache::Target* GSTextureCache::GetTargetWithSharedBits(u32 BP, u32 PSM) const
{
	gs_fast_list* lists[2];
	ListsC(lists);
	return static_cast<Target*>(gs_tc_target_with_shared_bits(lists, BP, PSM));
}

GSTextureCache::Target* GSTextureCache::FindDepthTarget(u32 BP) const
{
	gs_fast_list* lists[2];
	ListsC(lists);
	return static_cast<Target*>(gs_tc_find_depth_target(lists[1], BP));
}

GSTextureCache::Target* GSTextureCache::FindOverlappingTarget(GSTextureCache::Target* target) const
{
	gs_fast_list* lists[2];
	ListsC(lists);
	return static_cast<Target*>(gs_tc_find_overlapping(lists, target));
}

GSTextureCache::Target* GSTextureCache::FindOverlappingTarget(u32 BP, u32 end_bp) const
{
	gs_fast_list* lists[2];
	ListsC(lists);
	return static_cast<Target*>(gs_tc_find_overlapping_range(lists, BP, end_bp));
}

GSTextureCache::Target* GSTextureCache::FindOverlappingTarget(u32 BP, u32 BW, u32 PSM, GSVector4i rc) const
{
	return FindOverlappingTarget(BP, gs_psm_end_block_unwrapped(BP, BW, PSM, rc.z, rc.w));
}

// Hack: remove Target that are strictly included in current rt. Typically uses for FMV
// For example, game is rendered at 0x800->0x1000, fmv will be uploaded to 0x0->0x2800
// FIXME In theory, we ought to report the data from the sub rt to the main rt. But let's
// postpone it for later.
void GSTextureCache::InvalidateVideoMemSubTarget(GSTextureCache::Target* rt)
{
	if (!rt)
		return;

	auto& list = m_dst[RenderTarget];

	for (auto i = list.begin(); i != list.end();)
	{
		Target* t = *i;

		if ((t->m_TEX0.TBP0 > rt->m_TEX0.TBP0) && (t->m_end_block < rt->m_end_block) && (t->m_TEX0.TBW == rt->m_TEX0.TBW) && (t->m_TEX0.TBP0 < t->m_end_block))
		{
			// Need to also remove any sources which reference this target.
			InvalidateSourcesFromTarget(t);

			i = list.erase(i);
			delete t;
		}
		else
		{
			++i;
		}
	}
}

void GSTextureCache::InvalidateSourcesFromTarget(const Target* t)
{
	/* Same blind spot: this walks m_surfaces, and the temporary source is
	 * the one source that is not in it. A source made from a target it
	 * outlives is exactly what this function exists to prevent, and the
	 * call sites all delete the target immediately after. */
	if (m_temporary_source && m_temporary_source->m_from_target == t)
		InvalidateTemporarySource();

	/* (downwards: a source taken out has the last moved into its place) */
	for (u32 i = m_src.Count(); i-- > 0;)
	{
		Source* src = m_src.At(i);
		if (src->m_from_target == t)
			m_src.RemoveAt(src);
	}
}

void GSTextureCache::ReplaceSourceTexture(Source* s, GSTexture* new_texture, float new_scale,
	const GSVector2i& new_unscaled_size, HashCacheEntry* hc_entry, bool new_texture_is_shared)
{
	if (s->m_from_hash_cache)
	{
		gs_tc_hash_release(s->m_from_hash_cache);
	}
	else if (!s->m_shared_texture)
	{
		m_source_memory_usage -= s->m_texture->GetMemUsage();
		g_gs_device->Recycle(s->m_texture);
	}

	s->m_texture = new_texture;
	s->m_shared_texture = new_texture_is_shared;
	s->m_from_hash_cache = hc_entry;
	s->m_unscaled_size = new_unscaled_size;
	s->m_scale = new_scale;

	if (s->m_from_hash_cache)
		s->m_from_hash_cache->refcount++;
	else if (!s->m_shared_texture)
		m_source_memory_usage += s->m_texture->GetMemUsage();
}

void GSTextureCache::IncAge()
{
	m_src.Age(GSConfig.TexturePreloading);
	TrimSources();

	gs_tc_hash_age(&m_hash_cache);

	// As of 04/15/2024 this is set to 60 (just 1 second of targets), which should be fine now as it doesn't destroy targets which haven't been covered.
	// 
	// For reference, here are some games sensitive to killing old targets:
	// Original maxage was 4 here, Xenosaga 2 needs at least 240, else it flickers on scene transitions.
	// FFX (Final Fantasy X) intro scene changes leave the old image untouched for a couple of frames and only then start using it
	// Disgaea 2 FMV when booting the game through the BIOS
	static constexpr int max_rt_age = 60;

	// Toss and recompute sizes after 2 seconds of not being used. Should be sufficient for most loading screens.
	static constexpr int max_size_age = 120;

	gs_tc_age_targets(&m_park, &m_drop, max_rt_age, DropEnv());

	EnforceTargetBudget();

	gs_tc_target_heights_age(m_target_heights.C(), max_size_age);
}

//Fixme: Several issues in here. Not handling depth stencil, pitch conversion doesnt work.
/* The end of a read's rect, less a filter's one-texel reach past the
 * read's width: a rect that runs up to the last column and one texel over
 * reads that column's pages, not the first page of the next row. A rect
 * that starts past the width addresses those pages on purpose. */
/* The pages a read covers, in its own layout: the page rows and columns
 * of r, and the read's page index of each. Every one has to be a page of
 * the target, whole, and clean. */
GSTextureCache::Source* GSTextureCache::CreateSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, Target* dst, bool half_right, int x_offset, int y_offset, const GSVector2i* lod, const GSVector4i* src_range, GSTexture* gpu_clut, SourceRegion region, int page_gather)
{
	const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[TEX0.PSM];
	Source* src;

	/* A source from local memory reads what parked targets drew there. */
	if (!dst)
		FlushParked(TEX0.TBP0, GSLocalMemory::GetUnwrappedEndBlockAddress(TEX0.TBP0, TEX0.TBW, TEX0.PSM,
			GSVector4i(0, 0, 1 << TEX0.TW, 1 << TEX0.TH)));
	src = NewSource(TEX0, TEXA);
	if (!src)
		return nullptr;

	// For debugging, we have an option to force copies instead of sampling the target directly.
	static constexpr bool force_target_copy = false;

	// Normally we wouldn't use the region with targets, but for the case where we're drawing UVs and the
	// clamp rectangle exceeds the TW/TH (which is now unused), we do need to use it. Timesplitters 2 does
	// its frame blending effect using a smaller TW/TH, *and* triangles instead of sprites just to be extra
	// annoying.
	// Be careful with offset targets as we can end up sampling the wrong part/not enough, but TW/TH can be nonsense, so we take the biggest one if there is an RT(dst).
	// DBZ BT3 uses a region clamp offset when processing 2 player split screen and they set it 1 pixel too wide, meaning this code gets triggered.
	// TS2 has junk small TW and TH, but the region makes more sense for the draw.
	int tw = pcsx2_max_i(region.IsFixedTEX0W(1 << TEX0.TW) ? static_cast<int>(region.GetWidth()) : (1 << TEX0.TW), dst ? (1 << TEX0.TW) : 0);
	int th = pcsx2_max_i(region.IsFixedTEX0H(1 << TEX0.TH) ? static_cast<int>(region.GetHeight()) : (1 << TEX0.TH), dst ? (1 << TEX0.TH) : 0);

	int tlevels = 1;
	if (lod)
	{
		// lod won't contain the full range when using basic mipmapping, only that
		// which is hashed, so we just allocate the full thing.
		tlevels = (GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED) ?
		pcsx2_min_i(lod->y - lod->x + 1, GSDevice::GetMipmapLevelsForSize(tw, th)) : -1;
		src->m_lod = *lod;
	}

	bool hack = false;
	bool channel_shuffle = false;

	// An indexed read of a target is converted below, offset and all; only
	// a colour read (or a channel shuffle) can sample the target in place.
	const bool indexed_from_target = dst && (TEX0.PSM == PSMT8 || (TEX0.PSM == PSMT4 && g_gs_device->Features().indexed4_conversion)) &&
		!GSRendererHW::GetInstance()->TestChannelShuffle(dst);

	if (dst && page_gather)
	{
		/* The read's pages, each copied from its place in the target to
		 * its place in the read. The texture runs from texel 0 to the end
		 * of the pages read; what is not a page of the target stays clear. */
		const GSVector2i& pgs = psm.pgs;
		const float scale = dst->m_scale;
		const GSVector4i& rr = *src_range;
		const u32 bw = pcsx2_max_u(TEX0.TBW, 1u);
		const u32 tbw = pcsx2_max_u(dst->m_TEX0.TBW, 1u);
		const int px1 = (ReadEndX(bw, TEX0.PSM, rr) - 1) / pgs.x, py1 = (rr.w - 1) / pgs.y;
		const int w = pcsx2_min_i((px1 + 1) * pgs.x, tw), h = pcsx2_min_i((py1 + 1) * pgs.y, th);
		const int sw = static_cast<int>(ceilf(scale * w)), sh = static_cast<int>(ceilf(scale * h));
		GSTexture* dTex = g_gs_device->CreateRenderTarget(sw, sh, GSTexture::Format::Color, true);
		int px, py;
		if (!dTex)
		{
			gs_tc_source_delete(src, &m_source_memory_usage);
			return nullptr;
		}
		m_source_memory_usage += dTex->GetMemUsage();
		dst->Update();
		for (py = rr.y / pgs.y; py <= py1; py++)
		{
			for (px = rr.x / pgs.x; px <= px1; px++)
			{
				const u32 block = TEX0.TBP0 + static_cast<u32>(py * static_cast<int>(bw) + px) * GS_BLOCKS_PER_PAGE;
				u32 n;
				int sx, sy;
				if (block < dst->m_TEX0.TBP0 || block >= dst->UnwrappedEndBlock() || px * pgs.x >= w || py * pgs.y >= h)
					continue;
				n = (block - dst->m_TEX0.TBP0) >> 5;
				sx = static_cast<int>((n % tbw) * pgs.x);
				sy = static_cast<int>((n / tbw) * pgs.y);
				if (sx + pgs.x > dst->m_unscaled_size.x || sy + pgs.y > dst->m_unscaled_size.y)
					continue;
				if (dst->m_rt_alpha_scale)
				{
					const GSVector4 sRectF = GSVector4(sx, sy, sx + pgs.x, sy + pgs.y) * GSVector4(scale) / GSVector4(dst->m_texture->GetWidth(), dst->m_texture->GetHeight()).xyxy();
					const GSVector4 dRect = GSVector4(px * pgs.x, py * pgs.y, (px + 1) * pgs.x, (py + 1) * pgs.y) * GSVector4(scale);
					g_gs_device->StretchRect(dst->m_texture, sRectF, dTex, dRect, ShaderConvert::RTA_DECORRECTION, false);
				}
				else
					g_gs_device->CopyRect(dst->m_texture, dTex, GSVector4i(GSVector4(sx, sy, sx + pgs.x, sy + pgs.y) * GSVector4(scale)),
						static_cast<int>(px * pgs.x * scale), static_cast<int>(py * pgs.y * scale));
			}
		}

		src->m_texture = dTex;
		src->m_unscaled_size = GSVector2i(w, h);
		src->m_scale = scale;
		src->m_end_block = dst->m_end_block;
		src->m_target = true;
		src->m_from_target = dst;
		src->m_from_target_TEX0 = dst->m_TEX0;
		src->m_32_bits_fmt = dst->m_32_bits_fmt;
		src->m_valid_alpha_minmax = true;
		src->m_alpha_minmax.min = dst->m_alpha_min;
		src->m_alpha_minmax.max = dst->m_alpha_max;
		if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
		{
			src->m_alpha_minmax.min = TEXA.AEM ? 0 : TEXA.TA0;
			src->m_alpha_minmax.max = TEXA.TA0;
		}
		if (GSRendererHW::GetInstance()->IsTBPFrameOrZ(dst->m_TEX0.TBP0))
			m_temporary_source = src;
	}
	else if (dst && (x_offset != 0 || y_offset != 0) && !indexed_from_target)
	{
		const float scale = dst->m_scale;
		const int x = static_cast<int>(scale * x_offset);
		const int y = static_cast<int>(scale * y_offset);
		const int w = static_cast<int>(ceilf(scale * tw));
		const int h = static_cast<int>(ceilf(scale * th));

		dst->Update();

		// If we have a source larger than the target (from tex-in-rt), texelFetch() for target region will return black.
		if constexpr (force_target_copy)
		{
			// If we have a source larger than the target, we need to clear it, otherwise we'll read junk
			const bool outside_target = ((x + w) > dst->m_texture->GetWidth() || (y + h) > dst->m_texture->GetHeight());
			GSTexture* sTex = dst->m_texture;
			/* A target when the copy is a draw (the alpha rescaled), which a
			 * plain texture cannot take on D3D. */
			GSTexture* dTex = (outside_target || dst->m_rt_alpha_scale) ?
								  g_gs_device->CreateRenderTarget(w, h, GSTexture::Format::Color, true) :
								  g_gs_device->CreateTexture(w, h, tlevels, GSTexture::Format::Color, true);
			if (!dTex)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += dTex->GetMemUsage();

			// copy the rt in
			const GSVector4i area(GSVector4i(x, y, x + w, y + h).rintersect(GSVector4i(sTex->GetSize()).zwxy()));
			if (!area.rempty())
			{
				if (dst->m_rt_alpha_scale)
				{
					/* The copy below, with the alpha rescaled: the area at the
					 * source's size, to the texture's origin. */
					const GSVector4 sRectF = GSVector4(area) / GSVector4(sTex->GetWidth(), sTex->GetHeight()).xyxy();
					g_gs_device->StretchRect(
						sTex, sRectF, dTex, GSVector4(area) - GSVector4(area).xyxy(), ShaderConvert::RTA_DECORRECTION, false);
				}
				else
					g_gs_device->CopyRect(sTex, dTex, area, 0, 0);
			}

			src->m_texture = dTex;
			src->m_unscaled_size = GSVector2i(tw, th);
		}
		else
		{
			if (x_offset < 0 && region.HasX())
				src->m_region.SetX(x_offset, region.GetMaxX() + x_offset);
			else
				src->m_region.SetX(x_offset, x_offset + tw);
			if (y_offset < 0 && region.HasY())
				src->m_region.SetY(y_offset, region.GetMaxY() + y_offset);
			else
				src->m_region.SetY(y_offset, y_offset + th);

			src->m_target_direct = true;
			src->m_texture = dst->m_texture;
			src->m_unscaled_size = dst->m_unscaled_size;
			src->m_shared_texture = true;

			channel_shuffle = GSRendererHW::GetInstance()->TestChannelShuffle(dst);
		}

		// Invalidate immediately on recursive draws, because if we don't here, InvalidateVideoMem() will.
		if (GSRendererHW::GetInstance()->IsTBPFrameOrZ(dst->m_TEX0.TBP0))
			m_temporary_source = src;

		// Keep a trace of origin of the texture
		src->m_scale = scale;
		src->m_end_block = dst->m_end_block;
		src->m_target = true;
		src->m_from_target = dst;
		src->m_from_target_TEX0 = dst->m_TEX0;

		src->m_valid_alpha_minmax = true;
		if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
		{
			src->m_alpha_minmax.min = TEXA.AEM ? 0 : TEXA.TA0;
			src->m_alpha_minmax.max = TEXA.TA0;
		}
		else
		{
			src->m_alpha_minmax.min = dst->m_alpha_min;
			src->m_alpha_minmax.max = dst->m_alpha_max;

			if (!dst->m_32_bits_fmt)
			{
				const bool using_both = (src->m_alpha_minmax.min ^ src->m_alpha_minmax.max) & 128;
				const bool using_ta1 = (src->m_alpha_minmax.max & 128);

				src->m_alpha_minmax.min = TEXA.AEM ? 0 : (using_both ? pcsx2_min_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
				src->m_alpha_minmax.max = (using_both ? pcsx2_max_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
			}
		}
		src->m_32_bits_fmt = dst->m_32_bits_fmt;

		if (psm.pal > 0)
		{
			// Attach palette for GPU texture conversion
			AttachPaletteToSource(src, psm.pal, true, true);
		}
	}
	else if (dst)
	{
		// TODO: clean up this mess

		ShaderConvert shader = dst->m_type != RenderTarget ? ShaderConvert::FLOAT32_TO_RGBA8 : ShaderConvert::COPY;
		channel_shuffle = GSRendererHW::GetInstance()->TestChannelShuffle(dst);

		/* A 4-bit read of a target comes here only where the device converts
		 * it (indexed4_conversion), through the same pass as an 8-bit one. */
		const bool is_8bits = (TEX0.PSM == PSMT8 || (TEX0.PSM == PSMT4 && g_gs_device->Features().indexed4_conversion)) && !channel_shuffle;
		if (is_8bits)
			shader = ShaderConvert::RGBA_TO_8I;

		if (GSLocalMemory::m_psm[TEX0.PSM].bpp > 8)
		{
			src->m_32_bits_fmt = dst->m_32_bits_fmt;
		}

		// Keep a trace of origin of the texture
		src->m_target = true;
		src->m_unscaled_size = GSVector2i(pcsx2_min_i(dst->m_unscaled_size.x, tw), pcsx2_min_i(dst->m_unscaled_size.y, th));
		src->m_from_target = dst;
		src->m_from_target_TEX0 = dst->m_TEX0;
		src->m_valid_rect = dst->m_valid;
		src->m_end_block = dst->m_end_block;

		// Do this first as we could be adding in alpha from an upgraded 24bit target.
		dst->Update();

		src->m_valid_alpha_minmax = true;
		if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
		{
			src->m_alpha_minmax.min = TEXA.AEM ? 0 : TEXA.TA0;
			src->m_alpha_minmax.max = TEXA.TA0;
		}
		else
		{
			src->m_alpha_minmax.min = dst->m_alpha_min;
			src->m_alpha_minmax.max = dst->m_alpha_max;

			if (!dst->m_32_bits_fmt)
			{
				const bool using_both = (src->m_alpha_minmax.min ^ src->m_alpha_minmax.max) & 128;
				const bool using_ta1 = (src->m_alpha_minmax.max & 128);

				src->m_alpha_minmax.min = TEXA.AEM ? 0 : (using_both ? pcsx2_min_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
				src->m_alpha_minmax.max = (using_both ? pcsx2_max_i(TEXA.TA1, TEXA.TA0) : (using_ta1 ? TEXA.TA1 : TEXA.TA0));
			}
		}
		src->m_32_bits_fmt = dst->m_32_bits_fmt;

		// Rounding up should never exceed the texture size (since it itself should be rounded up), but just in case.
		GSVector2i new_size(
			pcsx2_min_i(static_cast<int>(ceilf(static_cast<float>(src->m_unscaled_size.x) * dst->m_scale)), dst->m_texture->GetWidth()),
			pcsx2_min_i(static_cast<int>(ceilf(static_cast<float>(src->m_unscaled_size.y) * dst->m_scale)), dst->m_texture->GetHeight()));

		// The indexed conversion can carry an integer scale through, since a
		// texel of the 8-bit view is a fixed part of one target pixel.
		const bool scaled_8bits = is_8bits && dst->m_scale > 1.0f && floorf(dst->m_scale) == dst->m_scale;
		if (is_8bits)
		{
			src->m_unscaled_size.x = tw;
			src->m_unscaled_size.y = th;
			new_size.x = scaled_8bits ? static_cast<int>(tw * dst->m_scale) : tw;
			new_size.y = scaled_8bits ? static_cast<int>(th * dst->m_scale) : th;
		}

		// pitch conversion

		// FIXME: timesplitters blurs the render target by blending itself over a couple of times
		if (dst->m_TEX0.TBW == TEX0.TBW && tw < 1024)
			hack = true;
		// width/height conversion

		const float scale = (is_8bits && !scaled_8bits) ? 1.0f : dst->m_scale;
		src->m_scale = scale;
		src->m_scaled_indexed = scaled_8bits;

		GSVector4i sRect = GSVector4i::loadh(new_size);
		int destX = 0;
		int destY = 0;

		// Create a cleared RT if we somehow end up with an empty source rect (because the RT isn't large enough).
		const bool source_rect_empty = sRect.rempty();
		const bool use_texture = (shader == ShaderConvert::COPY && !source_rect_empty);
		GSVector4i region_rect = GSVector4i(0, 0, tw, th);

		if (half_right)
		{
			// You typically hit this code in snow engine game. Dstsize is the size of of Dx/GL RT
			// which is set to some arbitrary number. h/w are based on the input texture
			// so the only reliable way to find the real size of the target is to use the TBW value.
			const int half_width = static_cast<int>(dst->m_TEX0.TBW * (64 / 2));
			if (half_width < dst->m_unscaled_size.x)
			{
				const int copy_width = pcsx2_min_i(half_width, dst->m_unscaled_size.x - half_width);
				region_rect = GSVector4i(half_width, 0, half_width + copy_width, th);

				sRect = sRect.blend32<5>(GSVector4i(GSVector4(region_rect.rintersect(dst->GetUnscaledRect())) * GSVector4(dst->m_scale)));
				new_size.x = sRect.width();
				src->m_unscaled_size.x = copy_width;
			}
		}

		// Assuming everything matches up, instead of copying the target, we can just sample it directly.
		// It's the same as doing the copy first, except we save GPU time.
		// TODO: We still need to copy if the TBW is mismatched. Except when TBW <= 1 (Jak 2).
		const GSVector2i dst_texture_size = dst->m_texture->GetSize();
		if ((!half_right || region_rect.z >= dst->m_unscaled_size.x) && // not a smaller subsample
			use_texture && // not reinterpreting the RT
			!force_target_copy)
		{
			// sample the target directly
			src->m_texture = dst->m_texture;
			src->m_target_direct = true;
			src->m_scale = dst->m_scale;
			src->m_unscaled_size = dst->m_unscaled_size;
			src->m_shared_texture = true;
			src->m_32_bits_fmt = dst->m_32_bits_fmt;

			// kill source immediately if it's the RT/DS, because that'll get invalidated immediately
			if (GSRendererHW::GetInstance()->IsTBPFrameOrZ(dst->m_TEX0.TBP0) || channel_shuffle)
			{
				m_temporary_source = src;
			}
			else if (new_size != dst_texture_size)
			{
				// if the size doesn't match, we need to engage shader sampling.
				if (new_size.x != dst_texture_size.x)
					src->m_region.SetX(region_rect.x, region_rect.z);
				if (new_size.y != dst_texture_size.y)
					src->m_region.SetY(region_rect.y, region_rect.w);
			}
		}
		else
		{
			// Don't be fooled by the name. 'dst' is the old target (hence the input)
			// 'src' is the new texture cache entry (hence the output)
			GSTexture* sTex = dst->m_texture;
			/* (a target, too, when the alpha is rescaled: that copy is a draw) */
			GSTexture* dTex = (use_texture && !dst->m_rt_alpha_scale) ?
								  g_gs_device->CreateTexture(new_size.x, new_size.y, 1, GSTexture::Format::Color) :
								  g_gs_device->CreateRenderTarget(new_size.x, new_size.y, GSTexture::Format::Color,
									  source_rect_empty || destX != 0 || destY != 0);
			if (!dTex)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += dTex->GetMemUsage();
			src->m_texture = dTex;

			if (use_texture)
			{
				if (dst->m_rt_alpha_scale)
				{
					/* The copy below, with the alpha rescaled: sRect to destX,destY. */
					const GSVector4 sRectF = GSVector4(sRect) / GSVector4(sTex->GetWidth(), sTex->GetHeight()).xyxy();
					g_gs_device->StretchRect(
						sTex, sRectF, dTex, GSVector4(destX, destY, destX + sRect.width(), destY + sRect.height()), ShaderConvert::RTA_DECORRECTION, false);
				}
				else
					g_gs_device->CopyRect(sTex, dTex, sRect, destX, destY);
			}
			else if (!source_rect_empty)
			{
				if (is_8bits)
				{
					if (dst->m_rt_alpha_scale)
					{
						dst->UnscaleRTAlpha();
						sTex = dst->m_texture;
					}

					g_gs_device->ConvertToIndexedTexture(sTex, dst->m_scale, x_offset, y_offset,
						pcsx2_max_u(dst->m_TEX0.TBW, 1u) * 64, dst->m_TEX0.PSM, dTex,
						pcsx2_max_u(TEX0.TBW, 1u) * 64, TEX0.PSM);
				}
				else
				{
					if (dst->m_rt_alpha_scale && shader == ShaderConvert::COPY)
						shader = ShaderConvert::RTA_DECORRECTION;

					const GSVector4 sRectF = GSVector4(sRect) / GSVector4(1, 1, sTex->GetWidth(), sTex->GetHeight());
					g_gs_device->StretchRect(
						sTex, sRectF, dTex, GSVector4(destX, destY, new_size.x, new_size.y), shader, false);
				}

			}
		}

		// GH: by default (m_paltex == 0) GS converts texture to the 32 bit format
		// However it is different here. We want to reuse a Render Target as a texture.
		// Because the texture is already on the GPU, CPU can't convert it.
		if (psm.pal > 0)
		{
			AttachPaletteToSource(src, psm.pal, true, true);
		}

		dst->m_half_pixel_shift = hack;
	}
	else
	{
		if (GSUtil::GetChannelMask(TEX0.PSM) == 0xf && TEX0.TBP0 != GSRendererHW::GetInstance()->GetCachedCtx()->FRAME.Block() && TEX0.TBP0 != GSRendererHW::GetInstance()->GetCachedCtx()->ZBUF.Block())
		{
			// Kill any possible targets we missed, they might be wrong now.
			g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, TEX0.TBP0, TEX0.PSM, GSRendererHW::GetInstance()->GetCachedCtx()->FRAME.FBMSK, true);
			g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, TEX0.TBP0, TEX0.PSM, GSRendererHW::GetInstance()->GetCachedCtx()->FRAME.FBMSK, true);
		}

		// the clut, for the hash of a texture that is not indexed
		bool paltex = (GSConfig.GPUPaletteConversion && psm.pal > 0) || gpu_clut;
		const u32* clut = (psm.pal > 0) ? static_cast<const u32*>(g_gs_renderer->m_mem.m_clut) : nullptr;

		// adjust texture size to fit
		tw = region.HasX() ? region.GetWidth() : tw;
		th = region.HasY() ? region.GetHeight() : th;
		src->m_region = region;
		src->m_unscaled_size = GSVector2i(tw, th);
		src->m_scale = 1.0f;

		// try the hash cache
		if ((src->m_from_hash_cache = LookupHashCache(TEX0, TEXA, paltex, clut, lod, region)) != nullptr)
		{
			src->m_texture = src->m_from_hash_cache->texture;
			src->m_alpha_minmax = src->m_from_hash_cache->alpha_minmax;
			src->m_valid_alpha_minmax = src->m_from_hash_cache->valid_alpha_minmax;

			if (gpu_clut)
				AttachPaletteToSource(src, gpu_clut);
			else if (psm.pal > 0)
				AttachPaletteToSource(src, psm.pal, paltex, false);
		}
		else if (paltex)
		{
			src->m_texture = g_gs_device->CreateTexture(tw, th, tlevels, GSTexture::Format::UNorm8);
			if (!src->m_texture)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += src->m_texture->GetMemUsage();
			if (gpu_clut)
				AttachPaletteToSource(src, gpu_clut);
			else
				AttachPaletteToSource(src, psm.pal, true, true);
		}
		else
		{
			src->m_texture = g_gs_device->CreateTexture(tw, th, tlevels, GSTexture::Format::Color);
			if (!src->m_texture)
			{
				gs_tc_source_delete(src, &m_source_memory_usage);
				return nullptr;
			}

			m_source_memory_usage += src->m_texture->GetMemUsage();
			if (gpu_clut)
				AttachPaletteToSource(src, gpu_clut);
			else if (psm.pal > 0)
				AttachPaletteToSource(src, psm.pal, false, true);
		}

		// kill source immediately after the draw if it's the RT, because that'll get invalidated immediately.
		// Only a source that was made is kept for that; one that failed is gone.
		if (GSRendererHW::GetInstance()->IsTBPFrameOrZ(TEX0.TBP0, true) && GSRendererHW::GetInstance()->ChannelsSharedTEX0FRAME())
			m_temporary_source = src;
	}

	if (src != m_temporary_source)
	{
		src->SetPages();
		m_src.Add(src, TEX0);
	}

	return src;
}

GSTextureCache::Source* GSTextureCache::CreateMergedSource(GIFRegTEX0 TEX0, GIFRegTEXA TEXA, SourceRegion region, float scale)
{
	// We *should* be able to use the TBW here as an indicator of size... except Destroy All Humans 2 sets
	// TBW to 10, and samples from 64 through 703... which means it'd be grabbing the next row at the end.
	const int tex_width = pcsx2_max_i(64 * TEX0.TBW, region.GetMaxX());
	const int tex_height = region.HasY() ? region.GetHeight() : (1 << TEX0.TH);
	const int scaled_width = static_cast<int>(static_cast<float>(tex_width) * scale);
	const int scaled_height = static_cast<int>(static_cast<float>(tex_height) * scale);

	// Compute new end block based on size.
	const u32 end_block = gs_swizzle_bn(&GSLocalMemory::m_psm[TEX0.PSM].info, tex_width - 1, tex_height - 1, TEX0.TBP0, TEX0.TBW);

	const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[TEX0.PSM];
	const int page_width = psm.pgs.x;
	const int page_height = psm.pgs.y;
	constexpr int page_blocks = 32;

	// Number of pages to increment by for each row. This may be smaller than tex_width.
	const int row_page_increment = TEX0.TBW;
	const int page_block_increment = row_page_increment * page_blocks;
	const int width_in_pages = (tex_width + (page_width - 1)) / page_width;
	const int height_in_pages = (tex_height + (page_height - 1)) / page_height;
	const int num_pages = width_in_pages * height_in_pages;
	const GSVector4i page_rect(GSVector4i(psm.pgs).zwxy());

	// Temporary texture for preloading local memory.
	const GSOffset lm_off(psm.info, TEX0.TBP0, TEX0.TBW, TEX0.PSM);
	GSTexture* lmtex = nullptr;
	GSTexture::GSMap lmtex_map;
	bool lmtex_mapped = false;

	u8* pages_done = static_cast<u8*>(gs_scratch_at(&s_scratch_merged_done, (num_pages + 7) / 8));

	// Queue of rectangles to copy, we try to batch as many at once as possible.
	// Multiply by 2 in case we need to preload.
	GSDevice::MultiStretchRect* copy_queue = static_cast<GSDevice::MultiStretchRect*>(
		gs_scratch_at(&s_scratch_merged_queue, sizeof(GSDevice::MultiStretchRect) * num_pages * 2));
	if (!pages_done || !copy_queue)
		return nullptr;
	memset(pages_done, 0, (num_pages + 7) / 8);
	u32 copy_count = 0;

	// Page counters.
	u32 start_TBP0 = TEX0.TBP0;
	u32 current_TBP0 = start_TBP0;
	int page_x = 0;
	int page_y = 0;

	// Helper to preload a page.
	auto preload_page = [&TEXA, scale, &psm, &lm_off, &lmtex, &lmtex_map, &lmtex_mapped,
							page_width, page_height, tex_width, tex_height, copy_queue, &copy_count](int dst_x, int dst_y) {
		if (!lmtex)
		{
			lmtex = g_gs_device->CreateTexture(tex_width, tex_height, 1, GSTexture::Format::Color, false);
			if (!lmtex)
				return;

			lmtex_mapped = lmtex->Map(lmtex_map);
		}

		const GSVector4i rect(
			dst_x, dst_y, pcsx2_min_i(dst_x + page_width, tex_width), pcsx2_min_i(dst_y + page_height, tex_height));

		if (lmtex_mapped)
		{
			psm.rtx(g_gs_renderer->m_mem, lm_off, rect, lmtex_map.bits + dst_y * lmtex_map.pitch + dst_x * sizeof(u32),
				lmtex_map.pitch, TEXA);
		}
		else
		{
			// Slow for DX11... page_width * 4 should still be 32 byte aligned for AVX.
			const int pitch = page_width * sizeof(u32);
			psm.rtx(g_gs_renderer->m_mem, lm_off, rect, s_unswizzle_buffer, pitch, TEXA);
			lmtex->Update(rect, s_unswizzle_buffer, pitch);
		}

		// Upload texture -> render target.
		const bool linear = (scale != 1.0f);
		copy_queue[copy_count++] = {GSVector4(rect) / GSVector4(lmtex->GetSize()).xyxy(),
			GSVector4(rect) * GSVector4(scale).xyxy(), lmtex, linear, 0xf};
	};

	// The idea: loop through pages that this texture covers, find targets which overlap, and copy them in.
	// For pages which don't have any targets covering, if preloading is enabled, load that page from local memory.
	// Try to batch as much as possible, ideally this shouldn't be more than a handful of draw calls.
	for (int page_num = 0; page_num < num_pages; page_num++)
	{
		const u32 this_start_block = current_TBP0;
		const u32 this_end_block = (current_TBP0 + page_blocks) - 1;
		bool found = false;

		if (pages_done[page_num / 8] & (1u << (page_num % 8)))
			goto next_page;

		for (auto i = m_dst[RenderTarget].begin(); i != m_dst[RenderTarget].end(); ++i)
		{
			Target* const t = *i;
			if (this_start_block >= t->m_TEX0.TBP0 && this_end_block <= t->m_end_block && GSUtil::HasCompatibleBits(t->m_TEX0.PSM, TEX0.PSM))
			{
				// Can't copy multiple pages when we're past the TBW.. only grab one page at a time then.
				GSVector4i src_rect(page_rect);
				bool copy_multiple_pages = (t->m_TEX0.TBW == TEX0.TBW && page_x < row_page_increment);
				int available_pages_x = 1;
				int available_pages_y = 1;
				if (copy_multiple_pages)
				{
					// TBW matches, we can copy multiple pages.
					available_pages_x = (row_page_increment - page_x);
					available_pages_y = (height_in_pages - page_y);
					src_rect.z = available_pages_x * page_width;
					src_rect.w = available_pages_y * page_height;
				}

				// Why do we do this? Things go really haywire when we try to get surface offsets when
				// the valid rect isn't starting at 0. In most cases, the target has been cleared anyway,
				// so we really should be setting this to 0, not the draw...
				//
				// Guitar Hero needs it, the player meshes don't necessarily touch the corner, and so
				// does Aqua Teen Hunger Force.
				//
				const GSVector4i t_rect(t->m_valid.insert64<0>(0));

				SurfaceOffset so;
				if (this_start_block > t->m_TEX0.TBP0)
				{
					so = SurfaceOffsetOf(this_start_block, TEX0.TBW, TEX0.PSM, src_rect,
						t->m_TEX0.TBP0, t->m_TEX0.TBW, t->m_TEX0.PSM, t_rect);
					if (!so.is_valid)
						goto next_page;
				}
				else
				{
					so.is_valid = true;
					so.b2a_offset = src_rect.rintersect(t_rect);
				}

				// Adjust to what the target actually has.
				if (copy_multiple_pages)
				{
					// Min here because we don't want to go off the end of the target.
					available_pages_x = pcsx2_min_i(available_pages_x, (so.b2a_offset.width() + (psm.pgs.x - 1)) / psm.pgs.x);
					available_pages_y = pcsx2_min_i(available_pages_y, (so.b2a_offset.height() + (psm.pgs.y - 1)) / psm.pgs.y);
				}

				// We might not even have a full page valid..
				const bool linear = (scale != t->m_scale);
				const int src_x_end = so.b2a_offset.z;
				const int src_y_end = so.b2a_offset.w;
				int src_y = so.b2a_offset.y;
				int dst_y = page_y * page_height;
				int current_copy_page = page_num;

				for (int copy_page_y = 0; copy_page_y < available_pages_y; copy_page_y++)
				{
					if (src_y >= src_y_end)
						break;

					const int wanted_height = pcsx2_min_i(tex_height - dst_y, page_height);
					const int copy_height = pcsx2_min_i(src_y_end - src_y, wanted_height);
					int src_x = so.b2a_offset.x;
					int dst_x = page_x * page_width;
					int row_page = current_copy_page;

					for (int copy_page_x = 0; copy_page_x < available_pages_x; copy_page_x++)
					{
						if (src_x >= src_x_end)
							break;

						if ((pages_done[row_page / 8] & (1u << (row_page % 8))) == 0)
						{
							pages_done[row_page / 8] |= (1u << (row_page % 8));

							// In case a whole page isn't valid.
							const int wanted_width = pcsx2_min_i(tex_width - dst_x, page_width);
							const int copy_width = pcsx2_min_i(src_x_end - src_x, wanted_width);

							// Preload any missing parts. This will  happen when the valid rect isn't page aligned.
							if (GSConfig.PreloadFrameWithGSData &&
								(copy_width < wanted_width || copy_height < wanted_height))
								preload_page(dst_x, dst_y);

							copy_queue[copy_count++] = {
								(GSVector4(src_x, src_y, src_x + copy_width, src_y + copy_height) *
									GSVector4(t->m_scale).xyxy()) /
									GSVector4(t->m_texture->GetSize()).xyxy(),
								GSVector4(dst_x, dst_y, dst_x + copy_width, dst_y + copy_height) *
									GSVector4(scale).xyxy(),
								t->m_texture, linear, 0xf};
						}

						row_page++;
						src_x += page_width;
						dst_x += page_width;
					}

					current_copy_page += width_in_pages;
					src_y += page_height;
					dst_y += page_height;
				}

				found = true;
				break;
			}
		}

		if (!found)
		{
			if (GSConfig.PreloadFrameWithGSData)
			{
				pages_done[page_num / 8] |= (1u << (page_num % 8));

				const int dst_x = page_x * page_width;
				const int dst_y = page_y * page_height;
				preload_page(dst_x, dst_y);
			}
		}

	next_page:
		current_TBP0 += page_blocks;
		page_x++;
		if (page_x == width_in_pages)
		{
			start_TBP0 += page_block_increment;
			current_TBP0 = start_TBP0;
			page_x = 0;
			page_y++;
		}
	}

	// If we didn't find anything, abort.
	if (copy_count == 0)
		return nullptr;

	// Actually do the drawing.
	if (lmtex_mapped)
		lmtex->Unmap();

	// Allocate our render target for drawing everything to.
	GSTexture* dtex = g_gs_device->CreateRenderTarget(scaled_width, scaled_height, GSTexture::Format::Color, true);
	if (!dtex)
		return nullptr;

	m_source_memory_usage += dtex->GetMemUsage();

	// Sort rect list by the texture, we want to batch as many as possible together.
	g_gs_device->SortMultiStretchRects(copy_queue, copy_count);
	g_gs_device->DrawMultiStretchRects(copy_queue, copy_count, dtex, ShaderConvert::COPY);

	if (lmtex)
		g_gs_device->Recycle(lmtex);

	Source* src = NewSource(TEX0, TEXA);
	if (!src)
	{
		g_gs_device->Recycle(dtex);
		return nullptr;
	}
	src->m_texture = dtex;
	src->m_scale = scale;
	src->m_unscaled_size = GSVector2i(tex_width, tex_height);
	src->m_end_block = end_block;
	src->m_target = true;

	// Can't use the normal SetPages() here, it'll try to use TW/TH, which might be bad.
	const GSOffset offset = g_gs_renderer->m_mem.GetOffset(TEX0.TBP0, TEX0.TBW, TEX0.PSM);
	src->m_pages = offset.pageLooperForRect(GSVector4i(0, 0, tex_width, tex_height));
	m_src.Add(src, TEX0);

	return src;
}

GSTextureCache::HashCacheEntry* GSTextureCache::LookupHashCache(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, bool& paltex, const u32* clut, const GSVector2i* lod, SourceRegion region)
{
	const gs_draw_query q = g_gs_renderer->DrawQuery();
	const gs_tc_hash_read rd = HashRead(&q);
	return gs_tc_hash_lookup(&m_hash_cache, &rd, &TEX0, &TEXA, &paltex, clut, lod ? &lod->x : nullptr, region);
}

gs_tc_hash_read GSTextureCache::HashRead(const gs_draw_query* q)
{
	gs_tc_hash_read rd;
	rd.mem = &g_gs_renderer->m_mem;
	rd.q = q;
	rd.scratch = s_unswizzle_buffer;
	rd.preloading = GSConfig.TexturePreloading;
	rd.mipmap_mode = GSConfig.HWMipmapMode;
	rd.partial = GS_TC_PARTIAL_TRANSFERS;
	return rd;
}

/* For the device's allocation failure message: who is holding the video
 * memory it could not get. Its own pool it knows; this is the rest. */
const char* GSTextureCacheMemoryUsage(void)
{
	static char buf[192];
	if (!g_texture_cache)
		return "no texture cache";
	snprintf(buf, sizeof(buf),
		"%llu MB targets (budget %llu), %llu MB sources, %llu MB hashed",
		(unsigned long long)(g_texture_cache->GetTargetMemoryUsage() >> 20),
		(unsigned long long)(g_texture_cache->TargetByteBudget() >> 20),
		(unsigned long long)(g_texture_cache->GetSourceMemoryUsage() >> 20),
		(unsigned long long)(g_texture_cache->GetHashCacheMemoryUsage() >> 20));
	return buf;
}

u64 GSTextureCache::TargetByteBudget() const
{
	const float scale = GSConfig.UpscaleMultiplier > 0.0f ? GSConfig.UpscaleMultiplier : 1.0f;
	return (u64)((float)VM_SIZE * scale * scale) * TARGET_LIVE_SETS;
}

void GSTextureCache::EnforceTargetBudget()
{
	gs_tc_enforce_budget(&m_park, &m_drop, TargetByteBudget(), &m_budget_warned_mb, DropEnv());
}

GSTextureCache::Target* GSTextureCache::Target::Clone() const
{
	return static_cast<GSTextureCache::Target*>(gs_tc_target_clone(g_texture_cache->LifeEnv(), this));
}

const gs_tc_life_env* GSTextureCache::LifeEnv()
{
	gs_tc_life_env* const e = &m_life_env;
	e->drop_env = DropEnv();
	e->drop = &m_drop;
	e->park = &m_park;
	e->snap = &m_snap;
	e->upscale = g_gs_renderer->GetUpscaleMultiplier();
	e->remove_all = LifeRemoveAll;
	return e;
}

void GSTextureCache::LifeRemoveAll(void* ctx)
{
	static_cast<GSTextureCache*>(ctx)->RemoveAll(true, true, false);
}

GSTextureCache::Target* GSTextureCache::Target::Create(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear)
{
	return static_cast<GSTextureCache::Target*>(gs_tc_target_create(g_texture_cache->LifeEnv(), TEX0, w, h, scale, type, clear));
}

/* Where a native pixel's sample sits among the fragments the target's
 * scale draws for it, from the pixel's first fragment: a draw that keeps
 * the native grid samples the pixel at its first fragment's centre; one
 * moved half a native pixel (the Normal and Native offsets, see SetupIA)
 * samples it at the middle, between two fragments at an even scale,
 * where a linear fetch has their mean. At native the one fragment. */
float GSTextureCache::NativeSample(const Target* t)
{
	return gs_tc_native_sample(t, GSConfig.UserHacks_HalfPixelOffset);
}

GSTexture* GSTextureCache::LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size)
{
	const int sz[2] = {size.x, size.y};
	int off[2];
	gs_tc_target* const t = gs_tc_lookup_palette_target(m_dst[RenderTarget].C(), CBP, CPSM, CBW, sz,
		GSConfig.UserHacks_HalfPixelOffset, off, scale, sample);
	if (!t)
		return nullptr;
	offset = GSVector2i(off[0], off[1]);
	return t->m_texture;
}

GSTexture* GSTextureCache::LookupPaletteObject(const u32* clut, u16 pal, bool need_gs_texture)
{
	/* The callers want the GS texture, or just to know one could be made.
	 * The reference is taken and given straight back: the palette stays
	 * in the map, which owns it, and none of them outlive the draw. */
	gs_tc_palette* const palette = gs_tc_palette_map_lookup(&m_palette_map, clut, pal, need_gs_texture);
	if (!palette)
		return nullptr;
	gs_tc_palette_release(palette);
	return static_cast<GSTexture*>(palette->m_tex_palette);
}

bool GSTextureCache::Read(Target* t, const GSVector4i& r)
{
	return gs_tc_read(RB(), t, r.v);
}

gs_tc_readback* GSTextureCache::RB()
{
	m_rb.mem = &g_gs_renderer->m_mem;
	m_rb.half_pixel_offset = GSConfig.UserHacks_HalfPixelOffset;
	m_rb.partial = GS_TC_PARTIAL_TRANSFERS != 0;
	return &m_rb;
}

/* What dropping takes from the cache (GSTCDrop.c) */
void GSTextureCache::DropReadInit(void* ctx, void* reads)
{
	(void)ctx;
	static_cast<GSTextureCache::ReadBatch*>(reads)->count = 0;
	static_cast<GSTextureCache::ReadBatch*>(reads)->shared_used = 0;
}

void GSTextureCache::DropReadQueue(void* ctx, void* reads, gs_tc_target* t, const int r[4], u32 channels)
{
	static_cast<GSTextureCache*>(ctx)->ReadBatchQueue(static_cast<GSTextureCache::ReadBatch*>(reads),
		static_cast<GSTextureCache::Target*>(t), GSVector4i(r[0], r[1], r[2], r[3]), channels);
}

void GSTextureCache::DropReadStore(void* ctx, void* reads)
{
	static_cast<GSTextureCache*>(ctx)->ReadBatchStore(static_cast<GSTextureCache::ReadBatch*>(reads));
}

void GSTextureCache::DropDestroy(void* ctx, gs_tc_target* t)
{
	(void)ctx;
	delete static_cast<GSTextureCache::Target*>(t);
}

const gs_tc_drop_env* GSTextureCache::DropEnv()
{
	gs_tc_drop_env* const e = &m_drop_env;
	e->ctx = this;
	e->lists[0] = m_dst[0].C();
	e->lists[1] = m_dst[1].C();
	e->page_read_draw = m_rb.page_read_draw;
	e->download = GSConfig.HWDownloadMode == GS_DOWNLOAD_ENABLED;
	e->reads = &m_drop_reads;
	e->read_init = DropReadInit;
	e->read_queue = DropReadQueue;
	e->read_store = DropReadStore;
	e->destroy = DropDestroy;
	e->memory = &m_target_memory_usage;
	return e;
}

void GSTextureCache::FlushParked(u32 bp, u32 end_bp)
{
	gs_tc_park_flush(&m_park, &m_drop, bp, end_bp, DropEnv());
}

void GSTextureCache::FlushParkedRect(const GSOffset& off, const GSVector4i& r)
{
	if (!m_park.count || r.rempty())
		return;
	FlushParked(GSLocalMemory::GetStartBlockAddress(off.bp(), off.bw(), off.psm(), r),
		GSLocalMemory::GetUnwrappedEndBlockAddress(off.bp(), off.bw(), off.psm(), r));
}

/* A savestate replaced the pages set in changed: with the cache emptied
 * for the load, every target over them starts from local memory. */
void GSTextureCache::MemRestored(const u32* changed)
{
	gs_tc_pages_restored(&m_rb, changed);
}

/* The targets go without a readback, local memory about to be replaced:
 * over their pages it is what a target starts from, the state's page or
 * the one it matched. */
void GSTextureCache::TargetsRestored()
{
	gs_fast_list* lists[2];
	ListsC(lists);
	gs_tc_pages_restored_targets(&m_rb, lists);
}

void GSTextureCache::Read(Source* t, const GSVector4i& r)
{
	gs_tc_read_source(RB(), t, r.v);
}

// GSTextureCache::Source

/* --- the pools: objects are made in their slots, and delete gives the
 * slot back (the pools themselves are made with the cache, above) ------ */

void GSTextureCache::Target::operator delete(void* p)
{
	gs_tc_target_pool_give(p);
}

GSTextureCache::Source* GSTextureCache::NewSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA)
{
	return static_cast<Source*>(gs_tc_source_new(&TEX0, &TEXA));
}

void GSTextureCache::TrimSources()
{
	m_src.Trim(SOURCE_KEEP);
}


void GSTextureCache::Source::SetPages()
{
	gs_tc_source_set_pages(this, &g_gs_renderer->m_mem, GSConfig.TexturePreloading);
}

void GSTextureCache::Source::Update(const GSVector4i& rect, int level)
{
	const gs_tc_hash_read rd = GSTextureCache::HashRead(nullptr);
	gs_tc_source_update(this, rect.v, level, &rd);
}

void GSTextureCache::Source::UpdateLayer(const GIFRegTEX0& TEX0, const GSVector4i& rect, int layer)
{
	const gs_tc_hash_read rd = GSTextureCache::HashRead(nullptr);
	gs_tc_source_update_layer(this, &TEX0, rect.v, layer, &rd);
}

// GSTextureCache::Target

GSTextureCache::Target::GSTCTarget(GIFRegTEX0 TEX0, int type, const GSVector2i& unscaled_size, float scale, GSTexture* texture)
	: gs_tc_target()
{
	gs_tc_target_construct(this, TEX0, type, unscaled_size.x, unscaled_size.y, scale, texture,
		g_gs_renderer->GetUpscaleMultiplier() > 1.0f);
}

GSTextureCache::Target::~GSTCTarget()
{
	gs_tc_target_release(this, &g_texture_cache->m_target_memory_usage);
}

/* What the target update (GSTCTargetUpdate.c) takes from the core */
static gs_tc_update_env TargetUpdateEnv()
{
	gs_tc_update_env e;
	e.mem = &g_gs_renderer->m_mem;
	e.scratch = s_unswizzle_buffer;
	e.no_depth = GSConfig.UserHacks_DisableDepthSupport;
	e.partial = GS_TC_PARTIAL_TRANSFERS != 0;
	return e;
}

void GSTextureCache::Target::Update(bool cannot_scale)
{
	const gs_tc_update_env e = TargetUpdateEnv();
	gs_tc_target_update_dirty(this, cannot_scale, &e);
}

void GSTextureCache::Target::UpdateIfDirtyIntersects(const GSVector4i& rc)
{
	const gs_tc_update_env e = TargetUpdateEnv();
	gs_tc_target_update_if_dirty_intersects(this, rc.v, &e);
}


// GSTextureCache::SourceMap

/* The page lists' arrays, made now: the arrays come back to the heap as
 * lists empty, for the next to grow into. */
void GSTextureCache::SourceMap::Destroy(gs_tc_source* s)
{
	gs_tc_source_delete(s, &g_texture_cache->m_source_memory_usage);
}

void GSTextureCache::AttachPaletteToSource(Source* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax)
{
	gs_tc_source_attach_palette(s, &m_palette_map, static_cast<const u32*>(g_gs_renderer->m_mem.m_clut), pal,
		need_gs_texture, update_alpha_minmax);
}

void GSTextureCache::AttachPaletteToSource(Source* s, GSTexture* gpu_clut)
{
	gs_tc_source_attach_gpu_clut(s, gpu_clut);
}

void GSTextureCache::InvalidateTemporarySource()
{
	if (!m_temporary_source)
		return;

	/* A temporary source holds its hash cache entry as one in m_src does,
	 * and lets it go the same way, so the entry can age out. */
	if (m_temporary_source->m_from_hash_cache)
	{
		gs_tc_hash_release(m_temporary_source->m_from_hash_cache);
	}

	gs_tc_source_delete(m_temporary_source, &m_source_memory_usage);
	m_temporary_source = nullptr;
}

/* --- the C API (GSRendererHWState.h) --- */

static GSTCTarget* TargetOfC(gs_tc_target* t) { return static_cast<GSTCTarget*>(t); }

gs_tc_target* gs_tc_lookup_target(const GIFRegTEX0* TEX0, gs_point size, float scale, int type)
{
	return g_texture_cache->LookupTarget(*TEX0, GSVector2i(size.x, size.y), scale, type);
}

gs_tc_target* gs_tc_lookup_target_ex(const GIFRegTEX0* TEX0, gs_point size, float scale, int type, bool used,
	u32 fbmask, bool is_frame, bool preload, bool preserve_rgb, bool preserve_alpha, const int draw_rc[4])
{
	return g_texture_cache->LookupTarget(*TEX0, GSVector2i(size.x, size.y), scale, type, used, fbmask, is_frame,
		preload, preserve_rgb, preserve_alpha, GSVector4i(draw_rc[0], draw_rc[1], draw_rc[2], draw_rc[3]));
}

gs_tc_target* gs_tc_create_target(const GIFRegTEX0* TEX0, gs_point size, gs_point valid_size, float scale, int type,
	bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rc[4])
{
	return g_texture_cache->CreateTarget(*TEX0, GSVector2i(size.x, size.y), GSVector2i(valid_size.x, valid_size.y),
		scale, type, used, fbmask, is_frame, preload, preserve_target,
		GSVector4i(draw_rc[0], draw_rc[1], draw_rc[2], draw_rc[3]));
}

GSTexture* gs_tc_lookup_palette_object(const u32* clut, u16 pal, bool need_gs_texture)
{
	return g_texture_cache->LookupPaletteObject(clut, pal, need_gs_texture);
}

void gs_tc_invalidate_video_mem_type(int type, u32 bp)
{
	g_texture_cache->InvalidateVideoMemType(type, bp);
}

void gs_tc_invalidate_temporary_source(void)
{
	g_texture_cache->InvalidateTemporarySource();
}

void gs_tc_target_scale_rt_alpha(gs_tc_target* t)
{
	TargetOfC(t)->ScaleRTAlpha();
}

void gs_tc_invalidate_sources_from_target(const gs_tc_target* t)
{
	g_texture_cache->InvalidateSourcesFromTarget(static_cast<const GSTextureCache::Target*>(t));
}

void gs_tc_target_update(gs_tc_target* t, bool cannot_scale)
{
	TargetOfC(t)->Update(cannot_scale);
}

void gs_tc_target_apply_dirty(gs_tc_target* t)
{
	TargetOfC(t)->Update();
}

void gs_tc_flush_parked(u32 bp, u32 end_bp)
{
	g_texture_cache->FlushParked(bp, end_bp);
}

void gs_tc_invalidate_video_mem(const gs_offset* off, const int r[4])
{
	g_texture_cache->InvalidateVideoMem(*static_cast<const GSOffset*>(off), GSVector4i(r[0], r[1], r[2], r[3]));
}

void gs_tc_invalidate_local_mem(const gs_offset* off, const int r[4])
{
	g_texture_cache->InvalidateLocalMem(*static_cast<const GSOffset*>(off), GSVector4i(r[0], r[1], r[2], r[3]));
}
