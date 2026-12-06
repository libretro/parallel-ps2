/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the writes and reads (reference.cpp) reach: targets and sources as
 * the cache's C part lays them out seen from C++, the cache's lists,
 * source map, park and offsets, the read batches (the test's), and the C
 * they call, held to its own C++ elsewhere. */
#pragma once

#include <cstring>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSLocalMemoryMaps.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCSourceMap.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/HW/GSTCDrop.h"
#include "GS/Renderers/HW/GSTCReadback.h"

extern bool g_ref_partial_off;
extern bool g_ref_downloads;
extern bool g_ref_no_depth;
extern int g_ref_preloading;

struct RefTarget : gs_tc_target
{
	int id;
	void Update();
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& r) const
	{
		return gs_tc_surface_overlaps(reinterpret_cast<const gs_tc_surface*>(this), bp, bw, psm, r.v);
	}
};
struct RefSource : gs_tc_source
{
	int id;
	bool CanPreload() const { return gs_tc_can_preload_size(m_TEX0.TW, m_TEX0.TH, g_ref_preloading); }
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& r) const
	{
		return gs_tc_surface_overlaps(reinterpret_cast<const gs_tc_surface*>(this), bp, bw, psm, r.v);
	}
};
void RefInvalidateSources(const RefTarget* t);
void RefDestroy(RefTarget* t);

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	typedef gs_tc_read_batch ReadBatch;
	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;
	};
	/* the source map, the C's, with the cache's names */
	struct SourceMap
	{
		gs_tc_source_map* m;
		gs_tc_source_destroy_fn destroy;
		FastList<RefSource*>& Map(u32 page) { return FastList<RefSource*>::Of(&m->map[page]); }
		void RemoveAt(RefSource* s) { gs_tc_source_map_remove_at(m, s, destroy); }
	};
	FastList<RefTarget*> m_dst[2];
	SourceMap m_src;
	gs_tc_park m_park;
	gs_tc_drop_env m_env;
	gs_tc_readback* m_rb;
	gs_flat_map_t m_surface_offset_cache;

	static bool CanTranslate(u32 bp, u32 bw, u32 spsm, const GSVector4i& r, u32 dbp, u32 dpsm, u32 dbw)
	{
		return gs_tc_can_translate(bp, bw, spsm, r.v, dbp, dpsm, dbw);
	}
	static GSVector4i TranslateAlignedRectByPage(RefTarget* t, u32 sbp, u32 spsm, u32 sbw, const GSVector4i& src_r, bool is_invalidation = false)
	{
		GSVector4i r;
		gs_tc_translate_rect_by_page(r.v, t->m_TEX0.TBP0, t->m_end_block, t->m_TEX0.TBW, t->m_TEX0.PSM, sbp, spsm, sbw, src_r.v, is_invalidation);
		return r;
	}
	SurfaceOffset SurfaceOffsetOf(u32 a_bp, u32 a_bw, u32 a_psm, const GSVector4i& a_r, u32 b_bp, u32 b_bw, u32 b_psm, const GSVector4i& b_r)
	{
		const gs_tc_area a = {a_psm, a_bp, a_bw, {a_r.x, a_r.y, a_r.z, a_r.w}};
		const gs_tc_area b = {b_psm, b_bp, b_bw, {b_r.x, b_r.y, b_r.z, b_r.w}};
		const gs_tc_surface_offset so = gs_tc_surface_offset_find(&m_surface_offset_cache, &a, &b);
		SurfaceOffset r;
		r.is_valid = so.is_valid;
		r.b2a_offset = GSVector4i(so.b2a[0], so.b2a[1], so.b2a[2], so.b2a[3]);
		return r;
	}
	static void DirtyRectByPage(u32 sbp, u32 spsm, u32 sbw, RefTarget* t, const GSVector4i& src_r) { gs_tc_dirty_rect_by_page(sbp, spsm, sbw, t, src_r.v); }
	static void AddDirtyRectTarget(RefTarget* t, GSVector4i r, u32 psm, u32 bw, RGBAMask rgba) { gs_tc_target_add_dirty(t, r.v, psm, bw, rgba); }
	static bool FullRectDirty(RefTarget* target, u32 rgba_mask) { return gs_tc_full_rect_dirty_mask(target, rgba_mask); }
	static bool FullRectDirty(RefTarget* target) { return gs_tc_full_rect_dirty(target); }
	void RetireParked(const GSOffset& off, const GSVector4i& r) { gs_tc_park_retire(&m_park, off.bp(), off.bw(), off.psm(), r.v, &m_env); }
	bool ReadBatchQueue(ReadBatch* b, RefTarget* t, const GSVector4i& r, u32 channels = 0xf) { return gs_tc_read_batch_queue(m_rb, b, t, r.v, channels); }
	void ReadBatchStore(ReadBatch* b) { gs_tc_read_batch_store(m_rb, b); }

	void InvalidateVideoMem(const GSOffset& off, const GSVector4i& rect, bool target, const RefTarget* keep, u32 fbmsk);
	void InvalidateLocalMemReads(const GSOffset& off, const GSVector4i& r, bool full_flush, ReadBatch* b);
};
