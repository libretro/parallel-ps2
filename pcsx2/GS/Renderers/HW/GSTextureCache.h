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
#include "../../../../patch_manager/ridge_racer_v/render.h"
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
#include "GSTCCache.h"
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

	GS_TC_SURFACE_METHODS

public:
	/* Its C struct, made in a pool slot and given back by the C
	 * (GSTCTargetLife.h, gs_tc_target_destroy) */
	GSTCTarget() = delete;
	~GSTCTarget() = delete;

	static GSTCTarget* Create(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear)
	{
		return static_cast<GSTCTarget*>(gs_tc_target_create(gs_tc_life_env_of(g_tc), TEX0, w, h, scale, type, clear));
	}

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

	void Update(bool cannot_scale = false) { gs_tc_target_update(this, cannot_scale); }

	/// Updates the target, if the dirty area intersects with the specified rectangle.
	void UpdateIfDirtyIntersects(const GSVector4i& rc)
	{
		const gs_tc_update_env e = gs_tc_update_env_of(g_tc);
		gs_tc_target_update_if_dirty_intersects(this, rc.v, &e);
	}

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
	GSTCTarget* Clone() const { return static_cast<GSTCTarget*>(gs_tc_target_clone(gs_tc_life_env_of(g_tc), this)); }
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

	void SetPages() { gs_tc_source_set_pages(this, g_tc->host.mem, GSConfig.TexturePreloading); }

	void Update(const GSVector4i& rect, int layer = 0)
	{
		const gs_tc_hash_read rd = gs_tc_hash_read_of(g_tc, nullptr);
		gs_tc_source_update(this, rect.v, layer, &rd);
	}
	void UpdateLayer(const GIFRegTEX0& TEX0, const GSVector4i& rect, int layer = 0)
	{
		const gs_tc_hash_read rd = gs_tc_hash_read_of(g_tc, nullptr);
		gs_tc_source_update_layer(this, &TEX0, rect.v, layer, &rd);
	}

	bool ClutMatch(const u32* clut, u16 pal) { return gs_tc_source_clut_match(this, clut, pal); }
};

/* The cache: its state is C's (gs_tc, GSTCCache.h), this the renderer's
 * way in */
class GSRendererHW;

class GSTextureCache : public gs_tc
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

	using Target = GSTCTarget;
	using Source = GSTCSource;
	using HashCacheEntry = gs_tc_hash_entry;

	/* (the pools' and the map's sizes, GSTCCache.h) */
	static constexpr u32 TARGET_POOL_SIZE = GS_TC_TARGET_POOL_SIZE;
	static constexpr u32 SOURCE_POOL_SIZE = GS_TC_SOURCE_POOL_SIZE;
	static constexpr u32 SOURCE_KEEP = GS_TC_SOURCE_KEEP;
	static_assert(SOURCE_POOL_SIZE == GS_TC_SOURCE_MAP_MAX, "the source map holds every source the pool does");
	static_assert(TARGET_POOL_SIZE == GS_TC_PARK_MAX, "the parked list and the budget hold every target the pool does");

	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;  // B to A offset in B coords.
	};

private:
	FastList<Target*>& Dst(int type) { return FastList<Target*>::Of(&dst[type]); }
	gs_tc_readback* RB() { return gs_tc_rb_of(this); }
	typedef gs_tc_read_batch ReadBatch;
	/* the renderer, for the C */
	static void* HostGpuClut(void* ctx);
	static float HostUpscale(void* ctx);
	static bool HostFrameOrZ(void* ctx, u32 tbp);
	static u32 HostFrameBlock(void* ctx);
	static u32 HostZbufBlock(void* ctx);
	static u32 HostFrameMask(void* ctx);
	static bool HostFrameShares(void* ctx, u32 tbp);
	static bool HostChannelShuffle(void* ctx, gs_tc_target* t);
	static void HostDrawQuery(void* ctx, gs_draw_query* q);
	static void HostOffsetDraw(void* ctx, s32 fbp_offset, s32 zbp_offset, s32 x, s32 y);
	static void HostShuffleDraw(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg);

public:
	/* (the renderer making it, which the cache asks its draw's state) */
	explicit GSTextureCache(GSRendererHW* renderer);
	~GSTextureCache();

	__fi u64 GetHashCacheMemoryUsage() const { return hash.memory_usage; }
	__fi u64 GetSourceMemoryUsage() const { return source_memory; }
	__fi u64 GetTargetMemoryUsage() const { return target_memory; }

	/// Writes the target back to local memory. Returns false when nothing was
	/// written, so callers do not retire a region that still needs reading.
	bool Read(Target* t, const GSVector4i& r) { return gs_tc_read(RB(), t, r.v); }
	void Read(Source* t, const GSVector4i& r) { gs_tc_read_source(RB(), t, r.v); }
	void RemoveAll(bool sources, bool targets, bool hash_cache) { gs_tc_remove_all(this, sources, targets, hash_cache); }
	/* Everything held on the device, the snapshots and the download
	 * textures too: before the device is replaced under the cache */
	void ReleaseDevice() { gs_tc_release_device(this); }
	void ReadbackAll() { gs_tc_readback_all(this); }
	void MemRestored(const u32* changed) { gs_tc_pages_restored(&rb, changed); }
	void TargetsRestored() { gs_tc_pages_restored_targets(&rb, dst_lists()); }

	/* Copies every target, on the GPU, under `key`. */
	void SnapshotTargets(u64 key) { gs_tc_snapshot_take(gs_tc_life_env_of(this), key); }
	/* The targets as SnapshotTargets(key) kept them, in place of all the
	 * cache holds (sources and targets, as RemoveAll); false, and nothing
	 * changed, when there is no such snapshot. */
	bool RestoreTargets(u64 key) { return gs_tc_snapshot_restore(gs_tc_life_env_of(this), key); }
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
		gs_tc_translate_rect_by_page(r.v, t->m_base_block, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, sbp, spsm, sbw, src_r.v, is_invalidation);
		return r;
	}
	static void DirtyRectByPage(u32 sbp, u32 spsm, u32 sbw, Target* t, const GSVector4i& src_r)
	{
		gs_tc_dirty_rect_by_page(sbp, spsm, sbw, t, src_r.v);
	}
	GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size);
	static float NativeSample(const Target* t) { return gs_tc_native_sample(t, GSConfig.UserHacks_HalfPixelOffset); }
	/* Makes sure a palette for this CLUT exists, with its GS texture if
	 * asked for, and hands back the GS texture or NULL. The palette itself
	 * stays with the map; the callers only ever wanted the texture. */
	GSTexture* LookupPaletteObject(const u32* clut, u16 pal, bool need_gs_texture)
	{
		return static_cast<GSTexture*>(gs_tc_lookup_palette_object(clut, pal, need_gs_texture));
	}

	Source* LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp = 0xFFFFFFFF, bool req_color = true, bool req_alpha = true);
	Source* LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp = 0xFFFFFFFF, bool req_color = true, bool req_alpha = true, bool palette = false);


	Target* FindTargetOverlap(Target* target, int type, int psm)
	{
		return static_cast<Target*>(gs_tc_find_target_overlap(&dst[type], target, static_cast<u32>(psm)));
	}
	Target* LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_rgb = true, bool preserve_alpha = true,
		const GSVector4i draw_rc = GSVector4i::zero(), bool is_shuffle = false, bool possible_clear = false, bool preserve_scale = false,
		const Target* keep = nullptr, const Target* in_use = nullptr, u32 physical_bp = 0xffffffffu)
	{
		gs_tc_lookup_args a;
		a.TEX0 = TEX0;
		a.base_block = physical_bp == 0xffffffffu ? (u32)TEX0.TBP0 : physical_bp;
		a.vm_bytes = host.mem->m_vm_bytes;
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
		return static_cast<Target*>(gs_tc_find_target(gs_tc_lookup_env_of(this), &a));
	}
	Target* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size,float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_target = true,
		const GSVector4i draw_rc = GSVector4i::zero(), GSTextureCache::Source* src = nullptr, u32 physical_bp = 0xffffffffu)
	{
		const int sz[2] = {size.x, size.y}, vs[2] = {valid_size.x, valid_size.y};
		if (host.mem->m_vm_bytes == 2u * VM_SIZE)
			return static_cast<Target*>(gs_tc_new_target_at(gs_tc_create_env_of(this), TEX0, sz, vs, scale, type, used, fbmask, is_frame, preload,
				preserve_target, draw_rc.v, src, physical_bp == 0xffffffffu ? (u32)TEX0.TBP0 : physical_bp, host.mem->m_vm_bytes));
		return static_cast<Target*>(gs_tc_new_target(gs_tc_create_env_of(this), TEX0, sz, vs, scale, type, used, fbmask, is_frame, preload,
			preserve_target, draw_rc.v, src));
	}
	Target* LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback)
	{
		const int sz[2] = {size.x, size.y};
		if (GSConfig.RR5DisplayWidth)
		{
			u32 bp = rr5_render_texture_base(TEX0.U64, GSConfig.RR5DisplayWidth);
			Target* rt;
			TEX0.TBP0 = bp & 0x3fffu;
			rt = LookupTarget(TEX0, size, scale, RenderTarget, true, 0, true, true, true, true,
				GSVector4i::zero(), false, false, false, nullptr, nullptr, bp);
			if (!rt && is_feedback)
				rt = CreateTarget(TEX0, size, size, scale, RenderTarget, true, 0, true, true, true, GSVector4i::zero(), nullptr, bp);
			return rt;
		}
		return static_cast<Target*>(gs_tc_lookup_display_target(gs_tc_create_env_of(this), TEX0, sz, scale, is_feedback, GSConfig.PreloadFrameWithGSData));
	}
	void SeedSubTargetFromEnclosing(Target* rt) { gs_tc_seed_sub_target(&dst[RenderTarget], rt, UpdateTargetCtx, this); }
	void SyncSubTargetsForDisplay(Target* rt) { gs_tc_sync_sub_targets(&dst[RenderTarget], rt, UpdateTargetCtx, this); }
	static void UpdateTargetCtx(void* ctx, gs_tc_target* t)
	{
		(void)ctx;
		static_cast<Target*>(t)->Update();
	}

	/// Looks up a target in the cache, and only returns it if the BP/BW match exactly.
	Target* GetExactTarget(u32 BP, u32 BW, int type, u32 end_bp)
	{
		return static_cast<Target*>(gs_tc_get_exact_target(&dst[type], BP, BW, end_bp));
	}
	/* The target that holds page BP as one of its own, at x, y in it
	 * (GSTCTargets.h); an older one at BP of the same layout goes */
	Target* FindPageOwner(u32 BP, u32 BW, u32 PSM, int& x, int& y, int page_in_draw)
	{
		return static_cast<Target*>(gs_tc_page_owner(this, BP, BW, PSM, &x, &y, page_in_draw));
	}
	bool HasTargetAt(u32 BP, u32 BW) const { return gs_tc_has_target_at(dst_lists(), BP, BW); }
	Target* GetTargetWithSharedBits(u32 BP, u32 PSM) const
	{
		return static_cast<Target*>(gs_tc_target_with_shared_bits(dst_lists(), BP, PSM));
	}
	/* The depth buffer at BP, as it was drawn: the one the VR eyes see. */
	Target* FindDepthTarget(u32 BP) const { return static_cast<Target*>(gs_tc_find_depth_target(dst_lists()[1], BP)); }
	Target* FindOverlappingTarget(GSTextureCache::Target* target) const
	{
		return static_cast<Target*>(gs_tc_find_overlapping(dst_lists(), target));
	}
	Target* FindOverlappingTarget(u32 BP, u32 end_bp) const
	{
		return static_cast<Target*>(gs_tc_find_overlapping_range(dst_lists(), BP, end_bp));
	}
	Target* FindOverlappingTarget(u32 BP, u32 BW, u32 PSM, GSVector4i rc) const
	{
		return FindOverlappingTarget(BP, gs_psm_end_block_unwrapped(BP, BW, PSM, rc.z, rc.w));
	}
	/* The colour target holding memory a depth write lands in, when one does
	 * and it was drawn after every depth buffer over that memory. */
	Target* FindColourUnderDepthWrite(u32 zbp, u32 bw, u32 zpsm, const GSVector4i& r)
	{
		gs_fast_list* const lists[2] = {&dst[0], &dst[1]};
		return static_cast<Target*>(gs_tc_find_colour_under_depth_write(lists, zbp, bw, zpsm, r.v));
	}

	GSVector2i GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand = true)
	{
		int size[2];
		if (host.mem->m_vm_bytes == 2u * VM_SIZE)
			gs_tc_target_size_at(&heights, bp, fbw, psm, min_width, min_height, can_expand, size);
		else
			gs_tc_target_size(&heights, bp, fbw, psm, min_width, min_height, can_expand, size);
		return GSVector2i(size[0], size[1]);
	}
	bool HasTargetInHeightCache(u32 bp, u32 fbw, u32 psm, u32 max_age = 0xFFFFFFFFu, bool move_front = true)
	{
		if (host.mem->m_vm_bytes == 2u * VM_SIZE)
			return gs_tc_target_height_known_at(&heights, bp, fbw, psm, max_age, move_front);
		return gs_tc_target_height_known(&heights, bp, fbw, psm, max_age, move_front);
	}
	/* The target lists as C walks them (which leaves them as they are) */
	gs_fast_list** dst_lists() const { return const_cast<gs_fast_list**>(lists); }
	bool Has32BitTarget(u32 bp)
	{
		gs_fast_list* const lists[2] = {&dst[0], &dst[1]};
		return gs_tc_has_32bit_target(lists, bp);
	}

	void InvalidateContainedTargets(u32 start_bp, u32 end_bp, u32 write_psm = PSMCT32)
	{
		gs_tc_invalidate_contained_targets(gs_tc_drop_env_of(this), start_bp, end_bp, write_psm);
	}
	void InvalidateVideoMemType(int type, u32 bp, u32 write_psm = PSMCT32, u32 write_fbmsk = 0, bool dirty_only = false,
		const Target* keep = nullptr)
	{
		gs_tc_invalidate_type(gs_tc_drop_env_of(this), type, bp, write_psm, write_fbmsk, dirty_only, keep);
	}
	/* The render targets strictly inside rt (an FMV over the game's
	 * buffers) go, with their sources */
	void InvalidateVideoMemSubTarget(GSTextureCache::Target* rt) { gs_tc_drop_sub_targets(this, rt); }
	/* fbmsk: the frame mask of the draw doing the write, 0 for a write of
	 * every bit; the sources it leaves untouched stay. */
	void InvalidateVideoMem(const GSOffset& off, const GSVector4i& r, bool target = true, const Target* keep = nullptr, u32 fbmsk = 0)
	{
		gs_tc_invalidate_write(gs_tc_invalidate_env_of(this), off.bp(), off.bw(), off.psm(), r.v, target, keep, fbmsk);
	}
	/* Local memory under the rect brought up to date from the targets
	 * over it, before it is read (full_flush: a local to local transfer
	 * onto itself) */
	void InvalidateLocalMem(const GSOffset& off, const GSVector4i& r, bool full_flush = false)
	{
		gs_tc_sync_local_mem(this, off.bp(), off.bw(), off.psm(), r.v, full_flush);
	}
	/* Before local memory in [bp, end_bp] is read: what parked targets drew
	 * there, written to it. */
	void FlushParked(u32 bp, u32 end_bp) { gs_tc_park_flush(&park, &drop, bp, end_bp, gs_tc_drop_env_of(this)); }
	void FlushParkedRect(const GSOffset& off, const GSVector4i& r) { gs_tc_flush_parked_rect(this, off.bp(), off.bw(), off.psm(), r.v); }

	/// Removes any sources which point to the specified target.
	void InvalidateSourcesFromTarget(const Target* t) { gs_tc_drop_sources_of(this, t); }

	/// Replaces a source's texture externally. Required for some CRC hacks.
	void ReplaceSourceTexture(Source* s, GSTexture* new_texture, float new_scale, const GSVector2i& new_unscaled_size,
		HashCacheEntry* hc_entry, bool new_texture_is_shared)
	{
		gs_tc_replace_source_texture(this, s, new_texture, new_scale, new_unscaled_size.x, new_unscaled_size.y, hc_entry,
			new_texture_is_shared);
	}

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
		return gs_tc_copy_rgb_from_depth(dst, depth_src, UpdateTarget, &target_memory, &heights);
	}
	/* (for the C: a target brought up to date) */
	static void UpdateTarget(gs_tc_target* t) { static_cast<Target*>(t)->Update(); }

	bool Move(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
	{
		return gs_tc_move(gs_tc_move_env_of(this), SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	}
	/// A local-memory move worked out on the targets holding its source and
	/// destination, element by element and one sample at a time, as each
	/// sample's own memory would see it (see MoveTexelsConstants).
	bool MoveInTargets(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
	{
		return gs_tc_move_in_targets(gs_tc_move_env_of(this), SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	}
	bool ShuffleMove(u32 BP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h)
	{
		return gs_tc_shuffle_move(gs_tc_move_env_of(this), BP, BW, PSM, sx, sy, dx, dy, w, h);
	}
	bool PageMove(u32 SBP, u32 DBP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h)
	{
		return gs_tc_page_move(gs_tc_move_env_of(this), SBP, DBP, BW, PSM, sx, sy, dx, dy, w, h);
	}
	static void CopyPages(Target* src, u32 sbw, u32 src_offset, Target* dst, u32 dbw, u32 dst_offset, u32 num_pages,
		ShaderConvert shader = ShaderConvert::COPY)
	{
		gs_tc_copy_pages(src, sbw, src_offset, dst, dbw, dst_offset, num_pages, static_cast<int>(shader));
	}

	void IncAge() { gs_tc_inc_age(this); }

	void AttachPaletteToSource(Source* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax)
	{
		gs_tc_source_attach_palette(s, &palette_map, host.clut, pal, need_gs_texture, update_alpha_minmax);
	}
	void AttachPaletteToSource(Source* s, GSTexture* gpu_clut) { gs_tc_source_attach_gpu_clut(s, gpu_clut); }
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
		return SurfaceOffsetFrom(gs_tc_surface_offset_in_target(&offsets, bp, bw, psm, r.v, t));
	}
	/* Where area A is in area B */
	SurfaceOffset SurfaceOffsetOf(u32 a_bp, u32 a_bw, u32 a_psm, const GSVector4i& a_r, u32 b_bp, u32 b_bw, u32 b_psm, const GSVector4i& b_r)
	{
		const gs_tc_area a = {a_psm, a_bp, a_bw, {a_r.x, a_r.y, a_r.z, a_r.w}};
		const gs_tc_area b = {b_psm, b_bp, b_bw, {b_r.x, b_r.y, b_r.z, b_r.w}};
		return SurfaceOffsetFrom(gs_tc_surface_offset_find(&offsets, &a, &b));
	}

	/// Invalidates a temporary source, a partial copy only created from the current RT/DS for the current draw.
	void InvalidateTemporarySource() { gs_tc_drop_temporary(this); }

	/// Injects a texture into the hash cache, by using GSTexture::Swap(), transitively applying to all sources. Ownership of tex is transferred.
};

extern GSTextureCache* g_texture_cache;
