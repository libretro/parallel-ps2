/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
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

#pragma once

#include <new>
#include <stddef.h>

#include "../Common/GSRenderer.h"
#include "GS/GSAlphaRange.h"
#include "GSObjectPool.h"
#include "../Common/GSFastList.h"
#include "../Common/GSDirtyRect.h"
#include "GSTCSurface.h"
#include "GSTCHashCache.h"
#include "GSTCPaletteMap.h"
#include "GSTCTranslate.h"
#include "GSTCMoveRemap.h"
#include "GSTCTargets.h"
#include "GSTCTargetOps.h"
#include "GSTCRelayout.h"
#include "GSTCTargetUpdate.h"
#include "GSTCSourceUpdate.h"
#include "GSTCPaletteSource.h"
#include "GSTCSourceMap.h"
#include "GSTCTargetFind.h"
#include "GSTCDrop.h"
#include "GSTCReadback.h"
#include "GSTCTargetLife.h"
#include "GSTCMove.h"
#include "GSTCDisplay.h"
#include "GSTCCreate.h"
#include "GSTCLookup.h"
#include "GSTCInvalidate.h"
#include "GSTCSources.h"
#include "../Common/GSArray.h"
#include "../Common/GSFlatMap.h"
#include "../Common/GSStableMap.h"


// Only for debugging. Reads back every target to local memory after drawing, effectively
// disabling caching between draws.
//#define DISABLE_HW_TEXTURE_CACHE

/* The texture cache's surfaces, at the top level so that their C data
 * (GSTCSurface.h) can name them */
/* What every surface has (GSTCSurface.h), and asks of it */
#define GS_TC_SURFACE_METHODS \
	__fi GSTexture* GetTexture() const { return m_texture; } \
	__fi int GetUnscaledWidth() const { return m_unscaled_size.x; } \
	__fi int GetUnscaledHeight() const { return m_unscaled_size.y; } \
	__fi const GSVector2i& GetUnscaledSize() const { return m_unscaled_size; } \
	__fi GSVector4i GetUnscaledRect() const { return GSVector4i::loadh(m_unscaled_size); } \
	__fi float GetScale() const { return m_scale; } \
	/* whether it wraps around the end of GS memory */ \
	bool Wraps() const { return gs_tc_surface_wraps(AsSurface()); } \
	/* the end block not wrapped at 0x3fff, for overlap tests */ \
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(AsSurface()); } \
	bool Inside(u32 bp, u32 bw, u32 psm, const GSVector4i& rect) \
	{ \
		return gs_tc_surface_inside(AsSurface(), bp, bw, psm, rect.v); \
	} \
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& rect) \
	{ \
		return gs_tc_surface_overlaps(AsSurface(), bp, bw, psm, rect.v); \
	}

/* Its data is C's (gs_tc_target, GSTCSurface.h). */
class GSTCTarget : public gs_tc_target, public GSAlignedClass<32>
{
	__fi const gs_tc_surface* AsSurface() const { return reinterpret_cast<const gs_tc_surface*>(static_cast<const gs_tc_target*>(this)); }

public:
	/* Made in a pool slot, as Source is. */
	static void* operator new(size_t size) = delete;
	static void operator delete(void* p);

	GS_TC_SURFACE_METHODS

public:
	GSTCTarget(GIFRegTEX0 TEX0, int type, const GSVector2i& unscaled_size, float scale, GSTexture* texture);
	~GSTCTarget();

	static GSTCTarget* Create(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear);

	__fi bool HasValidAlpha() const { return (m_valid_alpha_low | m_valid_alpha_high); }
	bool HasValidBitsForFormat(u32 psm, bool req_color, bool req_alpha)
	{
		return gs_tc_target_has_valid_bits(this, psm, req_color, req_alpha);
	}

	void ResizeDrawn(const GSVector4i& rect) { gs_tc_target_resize_drawn(this, rect.v); }
	void UpdateDrawn(const GSVector4i& rect, bool can_resize = true) { gs_tc_target_update_drawn(this, rect.v, can_resize); }
	void ResizeValidity(const GSVector4i& rect) { gs_tc_target_resize_validity(this, rect.v); }
	void UpdateValidity(const GSVector4i& rect, bool can_resize = true) { gs_tc_target_update_validity(this, rect.v, can_resize); }

	void ScaleRTAlpha() { gs_tc_target_rt_alpha(this, true); }
	void UnscaleRTAlpha() { gs_tc_target_rt_alpha(this, false); }

	void Update(bool cannot_scale = false);

	/// Updates the target, if the dirty area intersects with the specified rectangle.
	void UpdateIfDirtyIntersects(const GSVector4i& rc);

	/// Updates the valid alpha flag, based on PSM and fbmsk.
	void UpdateValidChannels(u32 psm, u32 fbmsk) { gs_tc_target_update_valid_channels(this, psm, fbmsk); }

	/// Resizes target texture, DOES NOT RESCALE.
	bool ResizeTexture(int new_unscaled_width, int new_unscaled_height, bool recycle_old = true)
	{
		return gs_tc_target_resize_texture_ex(this, new_unscaled_width, new_unscaled_height, recycle_old);
	}

	/* A target as this one is, on a texture of its own with a GPU copy
	 * of this one's; nullptr when no texture can be had. Not in any
	 * list, and not counted in the cache's target memory. */
	GSTCTarget* Clone() const;
};

/* Its data is C's (gs_tc_source, GSTCSurface.h). */
class GSTCSource : public gs_tc_source, public GSAlignedClass<32>
{
	__fi const gs_tc_surface* AsSurface() const { return reinterpret_cast<const gs_tc_surface*>(static_cast<const gs_tc_source*>(this)); }

public:
	static constexpr u32 ALIVE = GS_TC_SOURCE_ALIVE;

	GS_TC_SURFACE_METHODS

	/* Its C struct, made in a slot of a pool fixed at startup and given
	 * back by gs_tc_source_new/gs_tc_source_delete (GSTCSources.h): a
	 * source is made and destroyed inside a draw. */
	GSTCSource() = delete;
	~GSTCSource() = delete;

	__fi bool CanPreload() const { return CanPreloadTextureSize(m_TEX0.TW, m_TEX0.TH); }
	__fi bool IsFromTarget() const { return m_target; }
	bool IsPaletteFormat() const { return gs_tc_source_is_palette_format(this); }

	__fi const GSTCSourceRegion& GetRegion() const { return m_region; }
	__fi GSVector2i GetRegionSize() const { return m_region.GetSize(m_unscaled_size.x, m_unscaled_size.y); }
	__fi GSVector4i GetRegionRect() const { return m_region.GetRect(m_unscaled_size.x, m_unscaled_size.y); }
	__fi GSAlphaMinMax GetAlphaMinMax() const { return m_alpha_minmax; }

	void SetPages();

	void Update(const GSVector4i& rect, int layer = 0);
	void UpdateLayer(const GIFRegTEX0& TEX0, const GSVector4i& rect, int layer = 0);

	bool ClutMatch(const u32* clut, u16 pal) { return gs_tc_source_clut_match(this, clut, pal); }
};

class GSTextureCache
{
public:
	friend class GSTCTarget;
	friend class GSTCSource;

	enum
	{
		RenderTarget,
		DepthStencil
	};

	constexpr static u32 MAX_BP = 0x3fff;

	constexpr static bool CheckOverlap(const u32 a_bp, const u32 a_bp_end, const u32 b_bp, const u32 b_bp_end) noexcept
	{
		const bool valid = a_bp <= a_bp_end && b_bp <= b_bp_end;
		const bool overlap = a_bp <= b_bp_end && a_bp_end >= b_bp;
		return valid && overlap;
	}

	using SourceRegion = GSTCSourceRegion;

	using HashType = u64;

	/* What the hash cache reads textures with, for the draw q (NULL:
	 * one level only) */
	static gs_tc_hash_read HashRead(const gs_draw_query* q);

	using Target = GSTCTarget;
	using Source = GSTCSource;
	using HashCacheEntry = gs_tc_hash_entry;

	/* Targets live longer than sources and there are far fewer of them -
	 * a render target and a depth buffer per buffer in flight, plus what
	 * the game switches between - but they are still made and destroyed
	 * while a game runs. A live set of up to 128, and a copy of it in
	 * each of the two snapshots a savestate keeps. */
	static constexpr u32 TARGET_POOL_SIZE = 128 * 3;


	/* How many sources exist at once, and so how many the pool holds.
	 * A frame uses a few dozen; each frame ends with no more than
	 * SOURCE_KEEP, the rest the next frame's to make. A draw whose
	 * source finds none left goes without. */
	static constexpr u32 SOURCE_POOL_SIZE = 384;
	static constexpr u32 SOURCE_KEEP = SOURCE_POOL_SIZE / 2;


	/* The sources, C's (GSTCSourceMap.c), with the C++ cache's names */
	class SourceMap
	{
	public:
		gs_tc_source_map m;

		SourceMap() { gs_tc_source_map_init(&m); }
		~SourceMap() { gs_tc_source_map_free(&m); }
		SourceMap(const SourceMap&) = delete;
		SourceMap& operator=(const SourceMap&) = delete;

		__fi u32 Count() const { return m.count; }
		__fi Source* At(u32 i) const { return static_cast<Source*>(m.surfaces[i]); }
		__fi FastList<Source*>& Map(u32 page) { return FastList<Source*>::Of(&m.map[page]); }
		__fi gs_fast_list_heap* Heap() { return &m.heap; }

		void Add(Source* s, const GIFRegTEX0& TEX0) { (void)TEX0; gs_tc_source_map_add(&m, s); }
		void SwapTexture(GSTexture* old_tex, GSTexture* new_tex) { gs_tc_source_map_swap_texture(&m, old_tex, new_tex); }
		void RemoveAll() { gs_tc_source_map_remove_all(&m, Destroy); }
		void RemoveAt(Source* s) { gs_tc_source_map_remove_at(&m, s, Destroy); }
		void Unlist(Source* s) { gs_tc_source_map_unlist(&m, s); }
		void Age(int preloading) { gs_tc_source_map_age(&m, preloading, Destroy); }
		void Trim(u32 keep) { gs_tc_source_map_trim(&m, keep, Destroy); }
		static gs_tc_source_destroy_fn DestroyFn() { return Destroy; }

	private:
		static void Destroy(gs_tc_source* s);
	};
	static_assert(SOURCE_POOL_SIZE == GS_TC_SOURCE_MAP_MAX, "the source map holds every source the pool does");

	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;  // B to A offset in B coords.
	};

protected:
	gs_tc_palette_map m_palette_map;
	SourceMap m_src;
	u64 m_source_memory_usage = 0;
	/* Sources point at its entries, which stay put (GSTCHashCache.h) */
	gs_tc_hash_cache m_hash_cache;

	FastList<Target*> m_dst[2];
	FastList<gs_tc_target_height> m_target_heights;

	/* Targets as savestates taken in this instance left them, by the
	 * state's key (SnapshotTargets), each slot replaced oldest first. */
	enum { TARGET_SNAPSHOTS = 2 };
	gs_tc_snapshots m_snap;
	gs_tc_life_env m_life_env;
	const gs_tc_life_env* LifeEnv();
	static void LifeRemoveAll(void* ctx);
	void DiscardSnapshot(u32 slot) { gs_tc_snapshot_discard(LifeEnv(), slot); }
	u64 m_target_memory_usage = 0;
	/* The usage, in MB, the over-budget warning last named. */
	u64 m_budget_warned_mb = 0;

	/* What the live targets may hold, from the console: every render
	 * target and depth buffer a game has at once lives in the PS2's four
	 * megabytes of GS memory, so the host copy of all of them is that
	 * times the upscale squared. Twice that, because a game double
	 * buffers and because GSdx extends target heights past what the
	 * game asked for.
	 *
	 * Ageing alone does not bound this: a target is kept for sixty
	 * frames, and a game that makes large ones quickly - Tomb Raider
	 * Legend's RAD camera at 4x asks for 4096x3584, 58 MB each - has
	 * gigabytes of them live before the first one is a second old. Over
	 * the budget, the targets that go are those GSTargetBudget.c picks:
	 * never the ones in use, which hold what the game reads next. */
	static constexpr u32 TARGET_LIVE_SETS = 2;
	void EnforceTargetBudget();

public:
	u64 TargetByteBudget() const;

private:

	/* A run of strips moved one after another (GSTCMove.h) */
	gs_tc_move_state m_move_state = {-1, -1, -1, -1};
	gs_tc_move_env m_move_env;
	const gs_tc_move_env* MoveEnv();
	static void MoveUpdate(void* ctx, gs_tc_target* t);
	static void MoveUpdateIfDirty(void* ctx, gs_tc_target* t, const int rc[4]);
	static gs_tc_target* MoveTargetFor(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale, int type, const gs_tc_target* keep);
	static void MoveInvalidate(void* ctx, u32 bp, u32 bw, u32 psm, const int r[4]);
	static void MoveShuffleDraw(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg);

	/* The remaps MoveInTargets has built (GSTCMoveRemap.h) */
	gs_tc_move_remaps m_move_remaps = {};

	/* Surface offsets found, by their two areas (GSTCTranslate.h) */
	gs_flat_map_t m_surface_offset_cache;

	Source* m_temporary_source = nullptr; // invalidated after the draw

	/* Readbacks: the download textures, the pages' read stamps and the
	 * pages a savestate restored (GSTCReadback.c) */
	gs_tc_readback m_rb;
	gs_tc_readback* RB();

	/* A source in a pool slot, or nullptr with none left. */
	Source* NewSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA);
	/* A target's pool slot, or nullptr with none left: what snapshots and
	 * parked targets hold goes first, unless it is a snapshot's. */
	void* TargetSlot(bool for_snapshot) { return gs_tc_target_slot(LifeEnv(), for_snapshot); }
	/* The oldest sources go, down to SOURCE_KEEP. */
	void TrimSources();
	Source* CreateSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, Target* t, bool half_right, int x_offset, int y_offset, const GSVector2i* lod, const GSVector4i* src_range, GSTexture* gpu_clut, SourceRegion region, int page_gather);
	static int ReadEndX(u32 bw, u32 psm, const GSVector4i& r) { return gs_tc_read_end_x(bw, psm, r.v); }
	static int PagesInTarget(const Target* t, u32 bp, u32 bw, u32 psm, const GSVector4i& r)
	{
		return gs_tc_pages_in_target(t, bp, bw, psm, r.v) ? 1 : 0;
	}
	static GSVector4i RelayoutRect(const GSVector4i& r, const GSVector2i& pgs, int old_tbw, int tbw)
	{
		GSVector4i o;
		const gs_int2 p = {pgs.x, pgs.y};
		gs_tc_relayout_rect(o.v, r.v, p, old_tbw, tbw);
		return o;
	}

	bool PreloadTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, bool is_frame,
		bool preload, bool preserve_target, const GSVector4i draw_rect, Target* dst, GSTextureCache::Source* src = nullptr)
	{
		const int sz[2] = {size.x, size.y}, vs[2] = {valid_size.x, valid_size.y};
		return gs_tc_preload_target(CreateEnv(), TEX0, sz, vs, is_frame, preload, preserve_target, draw_rect.v, dst, src);
	}
	gs_tc_create_env m_create_env;
	const gs_tc_create_env* CreateEnv();
	static gs_tc_target* CreateLookupDisplay(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale);

	// Returns scaled texture size.
	static GSVector2i ScaleRenderTargetSize(const GSVector2i& sz, float scale)
	{
		int r[2];
		gs_tc_scale_size(r, sz.x, sz.y, scale);
		return GSVector2i(r[0], r[1]);
	}

	/// Expands a target when the block pointer for a display framebuffer is within another target, but the read offset
	/// plus the height is larger than the current size of the target.
	void ScaleTargetForDisplay(Target* t, const GIFRegTEX0& dispfb, int real_w, int real_h)
	{
		gs_tc_scale_target_for_display(t, dispfb.TBP0, dispfb.TBW, real_w, real_h, &m_target_memory_usage, m_target_heights.C());
	}

	/// Resizes the download texture if needed.
	static bool PrepareDownloadTexture(u32 width, u32 height, GSTexture::Format format, GSDownloadTexture** tex, u32 extent_w = 0, u32 extent_h = 0)
	{
		return gs_tc_prepare_download(reinterpret_cast<gs_download_texture**>(tex), width, height, static_cast<unsigned>(format),
			extent_w, extent_h);
	}

	typedef gs_tc_pending_read PendingRead;
	typedef gs_tc_read_batch ReadBatch;
	bool ReadQueue(Target* t, const GSVector4i& r, GSDownloadTexture** own, u32* shared_used, PendingRead* out, u32 channels = 0xf)
	{
		return gs_tc_read_queue(RB(), t, r.v, reinterpret_cast<gs_download_texture**>(own), shared_used, out, channels);
	}
	bool ReadStore(const PendingRead& p) { return gs_tc_read_store(RB(), &p); }
	bool ReadBatchQueue(ReadBatch* b, Target* t, const GSVector4i& r, u32 channels = 0xf)
	{
		return gs_tc_read_batch_queue(RB(), b, t, r.v, channels);
	}
	void ReadBatchStore(ReadBatch* b) { gs_tc_read_batch_store(RB(), b); }

	/* Targets taken out of the lists, deleted once the pages of what they
	 * drew that local memory lacks have been written there (GSTCDrop.c).
	 * One batch, kept here: no drop starts another. */
	typedef gs_tc_drop DropBatch;
	DropBatch m_drop = {};
	ReadBatch m_drop_reads;
	gs_tc_drop_env m_drop_env;
	const gs_tc_drop_env* DropEnv();
	static void DropReadInit(void* ctx, void* reads);
	static void DropReadQueue(void* ctx, void* reads, gs_tc_target* t, const int r[4], u32 channels);
	static void DropReadStore(void* ctx, void* reads);
	static void DropDestroy(void* ctx, gs_tc_target* t);
	DropBatch* DropBegin() { return gs_tc_drop_begin(&m_drop, DropEnv()); }
	void DropEnd(DropBatch* d) { gs_tc_drop_end(d); }
	void DropQueue(DropBatch* d, Target* t) { gs_tc_drop_queue(d, t, DropEnv()); }
	void DropTarget(DropBatch* d, Target* t) { gs_tc_drop_target(d, t, DropEnv()); }
	void DropFlush(DropBatch* d) { gs_tc_drop_flush(d, DropEnv()); }
	void ClearPageReadDraws() { gs_tc_page_reads_clear(&m_rb); }
	void StampPageReadDraws(const GIFRegTEX0& TEX0, const GSVector4i& r, int draw, u32 channels)
	{
		gs_tc_page_reads_stamp(&m_rb, &TEX0, r.v, draw, channels);
	}
	bool TakeRestoredPages(u32 bp, u32 bw, u32 psm, const GSVector4i& r) { return gs_tc_take_restored_pages(&m_rb, bp, bw, psm, r.v); }

	/* Targets dropped by age, out of the lists but keeping their textures:
	 * what they drew goes to local memory only when something reads that
	 * memory, the budget wants the room, or the cache is read back whole.
	 * A write over their pages retires those pages instead. */
	gs_tc_park m_park = {};
	static_assert(TARGET_POOL_SIZE == GS_TC_PARK_MAX, "the parked list and the budget hold every target the pool does");
	void ParkTarget(Target* t) { gs_tc_park_target(&m_park, &m_drop, t, DropEnv()); }
	void RetireParked(const GSOffset& off, const GSVector4i& r)
	{
		gs_tc_park_retire(&m_park, off.bp(), off.bw(), off.psm(), r.v, DropEnv());
	}
	void DeleteParked() { gs_tc_park_delete(&m_park, DropEnv()); }
	void InvalidateLocalMemReads(const GSOffset& off, const GSVector4i& r, bool full_flush, ReadBatch* b)
	{
		gs_tc_invalidate_reads(InvalidateEnv(), off.bp(), off.bw(), off.psm(), r.v, full_flush, b);
	}

	HashCacheEntry* LookupHashCache(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, bool& paltex, const u32* clut, const GSVector2i* lod, SourceRegion region);


	// TODO: virtual void Write(Source* s, const GSVector4i& r) = 0;
	// TODO: virtual void Write(Target* t, const GSVector4i& r) = 0;

	Source* CreateMergedSource(GIFRegTEX0 TEX0, GIFRegTEXA TEXA, SourceRegion region, float scale);

public:
	GSTextureCache();
	~GSTextureCache();

	__fi u64 GetHashCacheMemoryUsage() const { return m_hash_cache.memory_usage; }
	__fi u64 GetSourceMemoryUsage() const { return m_source_memory_usage; }
	__fi u64 GetTargetMemoryUsage() const { return m_target_memory_usage; }

	/// Writes the target back to local memory. Returns false when nothing was
	/// written, so callers do not retire a region that still needs reading.
	bool Read(Target* t, const GSVector4i& r);
	void Read(Source* t, const GSVector4i& r);
	void RemoveAll(bool sources, bool targets, bool hash_cache);
	/* Everything held on the device, the snapshots and the download
	 * textures too: before the device is replaced under the cache */
	void ReleaseDevice();
	void ReadbackAll();
	void MemRestored(const u32* changed);
	void TargetsRestored();

	/* Copies every target, on the GPU, under `key`. */
	void SnapshotTargets(u64 key) { gs_tc_snapshot_take(LifeEnv(), key); }
	/* The targets as SnapshotTargets(key) kept them, in place of all the
	 * cache holds (sources and targets, as RemoveAll); false, and nothing
	 * changed, when there is no such snapshot. */
	bool RestoreTargets(u64 key) { return gs_tc_snapshot_restore(LifeEnv(), key); }
	static void AddDirtyRectTarget(Target* target, GSVector4i rect, u32 psm, u32 bw, RGBAMask rgba)
	{
		gs_tc_target_add_dirty(target, rect.v, psm, bw, rgba);
	}
	void ResizeTarget(Target* t, GSVector4i rect, u32 tbp, u32 psm, u32 tbw) { gs_tc_resize_target(t, rect.v, tbp, psm, tbw); }
	/* Widens t to new_width within its buffer width, once: the width is
	 * kept for the next target made there. The area gained loads from
	 * local memory. */
	bool WidenTarget(Target* t, int new_width) { return gs_tc_widen_target(t, new_width); }
	/* from: a texture in the target's old layout the pages come from,
	 * converted by shader; the target's own, copied, when NULL. */
	bool RelayoutTargetWidth(Target* t, u32 new_tbw, int max_height, GSTexture* from = nullptr, ShaderConvert shader = ShaderConvert::COPY)
	{
		return gs_tc_relayout_target_width(t, new_tbw, max_height, from, static_cast<int>(shader));
	}
	bool CopyTargetPagesInto(Target* t, Target* dst, const GSVector4i& draw_rect, bool keep_under_draw)
	{
		return gs_tc_copy_target_pages_into(t, dst, draw_rect.v, keep_under_draw);
	}
	/* keep_none: the draw at the width keeps nothing of the target; with
	 * draw_rect, the pages it covers at that width have nothing to move. */
	bool RelayoutTarget(Target* t, u32 tbw, bool keep_none = false, const GSVector4i& draw_rect = GSVector4i::zero())
	{
		return gs_tc_relayout_target(t, tbw, keep_none, draw_rect.v);
	}
	static bool FullRectDirty(Target* target, u32 rgba_mask) { return gs_tc_full_rect_dirty_mask(target, rgba_mask); }
	static bool FullRectDirty(Target* target) { return gs_tc_full_rect_dirty(target); }
	static bool CanTranslate(u32 bp, u32 bw, u32 spsm, const GSVector4i& r, u32 dbp, u32 dpsm, u32 dbw)
	{
		return gs_tc_can_translate(bp, bw, spsm, r.v, dbp, dpsm, dbw);
	}
	static GSVector4i TranslateAlignedRectByPage(Target* t, u32 sbp, u32 spsm, u32 sbw, const GSVector4i& src_r, bool is_invalidation = false)
	{
		GSVector4i r;
		gs_tc_translate_rect_by_page(r.v, t->m_TEX0.TBP0, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, sbp, spsm, sbw, src_r.v, is_invalidation);
		return r;
	}
	static void DirtyRectByPage(u32 sbp, u32 spsm, u32 sbw, Target* t, const GSVector4i& src_r)
	{
		gs_tc_dirty_rect_by_page(sbp, spsm, sbw, t, src_r.v);
	}
	GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size);
	static float NativeSample(const Target* t);
	/* Makes sure a palette for this CLUT exists, with its GS texture if
	 * asked for, and hands back the GS texture or NULL. The palette itself
	 * stays with the map; the callers only ever wanted the texture. */
	GSTexture* LookupPaletteObject(const u32* clut, u16 pal, bool need_gs_texture);

	Source* LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp = 0xFFFFFFFF, bool req_color = true, bool req_alpha = true);
	Source* LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp = 0xFFFFFFFF, bool req_color = true, bool req_alpha = true, bool palette = false);


	Target* FindTargetOverlap(Target* target, int type, int psm);
	Target* LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_rgb = true, bool preserve_alpha = true,
		const GSVector4i draw_rc = GSVector4i::zero(), bool is_shuffle = false, bool possible_clear = false, bool preserve_scale = false,
		const Target* keep = nullptr, const Target* in_use = nullptr)
	{
		gs_tc_lookup_args a;
		a.TEX0 = TEX0;
		a.size[0] = size.x;
		a.size[1] = size.y;
		a.scale = scale;
		a.type = type;
		a.used = used;
		a.fbmask = fbmask;
		a.is_frame = is_frame;
		a.preload = preload;
		a.preserve_rgb = preserve_rgb;
		a.preserve_alpha = preserve_alpha;
		a.draw_rect[0] = draw_rc.x;
		a.draw_rect[1] = draw_rc.y;
		a.draw_rect[2] = draw_rc.z;
		a.draw_rect[3] = draw_rc.w;
		a.is_shuffle = is_shuffle;
		a.possible_clear = possible_clear;
		a.preserve_scale = preserve_scale;
		a.keep = keep;
		a.in_use = in_use;
		return static_cast<Target*>(gs_tc_find_target(LookupEnv(), &a));
	}
	gs_tc_lookup_env m_lookup_env;
	const gs_tc_lookup_env* LookupEnv();
	Target* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size,float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_target = true,
		const GSVector4i draw_rc = GSVector4i::zero(), GSTextureCache::Source* src = nullptr)
	{
		const int sz[2] = {size.x, size.y}, vs[2] = {valid_size.x, valid_size.y};
		return static_cast<Target*>(gs_tc_new_target(CreateEnv(), TEX0, sz, vs, scale, type, used, fbmask, is_frame, preload,
			preserve_target, draw_rc.v, src));
	}
	Target* LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback)
	{
		const int sz[2] = {size.x, size.y};
		return static_cast<Target*>(gs_tc_lookup_display_target(CreateEnv(), TEX0, sz, scale, is_feedback, GSConfig.PreloadFrameWithGSData));
	}
	void SeedSubTargetFromEnclosing(Target* rt) { gs_tc_seed_sub_target(m_dst[RenderTarget].C(), rt, UpdateTargetCtx, this); }
	void SyncSubTargetsForDisplay(Target* rt) { gs_tc_sync_sub_targets(m_dst[RenderTarget].C(), rt, UpdateTargetCtx, this); }
	static void UpdateTargetCtx(void* ctx, gs_tc_target* t)
	{
		(void)ctx;
		static_cast<Target*>(t)->Update();
	}

	/// Looks up a target in the cache, and only returns it if the BP/BW match exactly.
	Target* GetExactTarget(u32 BP, u32 BW, int type, u32 end_bp);
	Target* FindPageOwner(u32 BP, u32 BW, u32 PSM, int& x, int& y, int page_in_draw);
	bool HasTargetAt(u32 BP, u32 BW) const;
	Target* GetTargetWithSharedBits(u32 BP, u32 PSM) const;
	/* The depth buffer at BP, as it was drawn: the one the VR eyes see. */
	Target* FindDepthTarget(u32 BP) const;
	Target* FindOverlappingTarget(GSTextureCache::Target* target) const;
	Target* FindOverlappingTarget(u32 BP, u32 end_bp) const;
	Target* FindOverlappingTarget(u32 BP, u32 BW, u32 PSM, GSVector4i rc) const;
	/* The colour target holding memory a depth write lands in, when one does
	 * and it was drawn after every depth buffer over that memory. */
	Target* FindColourUnderDepthWrite(u32 zbp, u32 bw, u32 zpsm, const GSVector4i& r)
	{
		gs_fast_list* const lists[2] = {m_dst[0].C(), m_dst[1].C()};
		return static_cast<Target*>(gs_tc_find_colour_under_depth_write(lists, zbp, bw, zpsm, r.v));
	}

	GSVector2i GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand = true)
	{
		int size[2];
		gs_tc_target_size(m_target_heights.C(), bp, fbw, psm, min_width, min_height, can_expand, size);
		return GSVector2i(size[0], size[1]);
	}
	bool HasTargetInHeightCache(u32 bp, u32 fbw, u32 psm, u32 max_age = 0xFFFFFFFFu, bool move_front = true)
	{
		return gs_tc_target_height_known(m_target_heights.C(), bp, fbw, psm, max_age, move_front);
	}
	/* The target lists as C walks them (which leaves them as they are) */
	void ListsC(gs_fast_list* out[2]) const
	{
		out[0] = const_cast<FastList<Target*>&>(m_dst[0]).C();
		out[1] = const_cast<FastList<Target*>&>(m_dst[1]).C();
	}
	bool Has32BitTarget(u32 bp)
	{
		gs_fast_list* const lists[2] = {m_dst[0].C(), m_dst[1].C()};
		return gs_tc_has_32bit_target(lists, bp);
	}

	void InvalidateContainedTargets(u32 start_bp, u32 end_bp, u32 write_psm = PSMCT32)
	{
		gs_tc_invalidate_contained_targets(DropEnv(), start_bp, end_bp, write_psm);
	}
	void InvalidateVideoMemType(int type, u32 bp, u32 write_psm = PSMCT32, u32 write_fbmsk = 0, bool dirty_only = false,
		const Target* keep = nullptr)
	{
		gs_tc_invalidate_type(DropEnv(), type, bp, write_psm, write_fbmsk, dirty_only, keep);
	}
	void InvalidateVideoMemSubTarget(GSTextureCache::Target* rt);
	/* fbmsk: the frame mask of the draw doing the write, 0 for a write of
	 * every bit; the sources it leaves untouched stay. */
	void InvalidateVideoMem(const GSOffset& off, const GSVector4i& r, bool target = true, const Target* keep = nullptr, u32 fbmsk = 0)
	{
		gs_tc_invalidate_write(InvalidateEnv(), off.bp(), off.bw(), off.psm(), r.v, target, keep, fbmsk);
	}
	gs_tc_invalidate_env m_invalidate_env;
	const gs_tc_invalidate_env* InvalidateEnv();
	gs_tc_sources_env m_sources_env;
	gs_tc_hash_read m_sources_rd;
	const gs_tc_sources_env* SourcesEnv();
	static bool FrameOrZ(void* ctx, u32 tbp);
	static void SourceArgs(gs_tc_source_args* a, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
		const GSVector4i& r, const GSVector2i* lod, bool possible_shuffle, bool linear, u32 frame_fbp, bool req_color, bool req_alpha);
	static gs_tc_source* SourceCreate(void* ctx, const gs_tc_source_args* a, gs_tc_target* dst, bool half_right, int x_offset,
		int y_offset, int page_gather, gs_tc_region region, void* gpu_clut);
	static gs_tc_source* SourceCreateMerged(void* ctx, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, gs_tc_region region, float scale);
	static u32 SourceFrameBlock(void* ctx);
	static void SourceOffsetDraw(void* ctx, s32 fbp_offset, s32 zbp_offset, s32 x, s32 y);
	void InvalidateLocalMem(const GSOffset& off, const GSVector4i& r, bool full_flush = false);
	/* Before local memory in [bp, end_bp] is read: what parked targets drew
	 * there, written to it. */
	void FlushParked(u32 bp, u32 end_bp);
	void FlushParkedRect(const GSOffset& off, const GSVector4i& r);

	/// Removes any sources which point to the specified target.
	void InvalidateSourcesFromTarget(const Target* t);

	/// Replaces a source's texture externally. Required for some CRC hacks.
	void ReplaceSourceTexture(Source* s, GSTexture* new_texture, float new_scale, const GSVector2i& new_unscaled_size,
		HashCacheEntry* hc_entry, bool new_texture_is_shared);

	/// Converts single color value to depth using the specified shader expression.
	static float ConvertColorToDepth(u32 c, ShaderConvert convert)
	{
		return gs_tc_colour_to_depth(c, static_cast<int>(convert), g_gs_device->Features().clip_control);
	}

	/// Converts single depth value to colour using the specified shader expression.
	static u32 ConvertDepthToColor(float d, ShaderConvert convert)
	{
		return gs_tc_depth_to_colour(d, convert == ShaderConvert::FLOAT16_TO_RGB5A1, g_gs_device->Features().clip_control);
	}

	/// Copies RGB channels from depth target to a color target.
	bool CopyRGBFromDepthToColor(Target* dst, Target* depth_src)
	{
		return gs_tc_copy_rgb_from_depth(dst, depth_src, UpdateTarget, &m_target_memory_usage, m_target_heights.C());
	}
	/* (for the C: a target brought up to date) */
	static void UpdateTarget(gs_tc_target* t) { static_cast<Target*>(t)->Update(); }

	bool Move(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
	{
		return gs_tc_move(MoveEnv(), SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	}
	/// A local-memory move worked out on the targets holding its source and
	/// destination, element by element and one sample at a time, as each
	/// sample's own memory would see it (see MoveTexelsConstants).
	bool MoveInTargets(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
	{
		return gs_tc_move_in_targets(MoveEnv(), SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	}
	bool ShuffleMove(u32 BP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h)
	{
		return gs_tc_shuffle_move(MoveEnv(), BP, BW, PSM, sx, sy, dx, dy, w, h);
	}
	bool PageMove(u32 SBP, u32 DBP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h)
	{
		return gs_tc_page_move(MoveEnv(), SBP, DBP, BW, PSM, sx, sy, dx, dy, w, h);
	}
	static void CopyPages(Target* src, u32 sbw, u32 src_offset, Target* dst, u32 dbw, u32 dst_offset, u32 num_pages,
		ShaderConvert shader = ShaderConvert::COPY)
	{
		gs_tc_copy_pages(src, sbw, src_offset, dst, dbw, dst_offset, num_pages, static_cast<int>(shader));
	}

	void IncAge();

	void AttachPaletteToSource(Source* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax);
	void AttachPaletteToSource(Source* s, GSTexture* gpu_clut);
	static SurfaceOffset SurfaceOffsetFrom(const gs_tc_surface_offset& so)
	{
		SurfaceOffset r;
		r.is_valid = so.is_valid;
		r.b2a_offset = GSVector4i(so.b2a[0], so.b2a[1], so.b2a[2], so.b2a[3]);
		return r;
	}
	/* Where bp, bw, psm, r is in the target, unless it has dirty rects there */
	SurfaceOffset ComputeSurfaceOffset(u32 bp, u32 bw, u32 psm, const GSVector4i& r, const Target* t)
	{
		if (!t)
			return {false, GSVector4i::zero()};
		return SurfaceOffsetFrom(gs_tc_surface_offset_in_target(&m_surface_offset_cache, bp, bw, psm, r.v, t));
	}
	/* Where area A is in area B */
	SurfaceOffset SurfaceOffsetOf(u32 a_bp, u32 a_bw, u32 a_psm, const GSVector4i& a_r, u32 b_bp, u32 b_bw, u32 b_psm, const GSVector4i& b_r)
	{
		const gs_tc_area a = {a_psm, a_bp, a_bw, {a_r.x, a_r.y, a_r.z, a_r.w}};
		const gs_tc_area b = {b_psm, b_bp, b_bw, {b_r.x, b_r.y, b_r.z, b_r.w}};
		return SurfaceOffsetFrom(gs_tc_surface_offset_find(&m_surface_offset_cache, &a, &b));
	}

	/// Invalidates a temporary source, a partial copy only created from the current RT/DS for the current draw.
	void InvalidateTemporarySource();

	/// Injects a texture into the hash cache, by using GSTexture::Swap(), transitively applying to all sources. Ownership of tex is transferred.
};

extern GSTextureCache* g_texture_cache;
