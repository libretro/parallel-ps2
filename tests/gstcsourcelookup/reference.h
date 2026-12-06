/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the source lookup (reference.cpp) reaches: targets and sources as
 * the cache's C part lays them out seen from C++, the cache's lists,
 * source map and offsets, the renderer's transfers and frame, and the
 * rest of the cache as the test's own: each call into it logged as the
 * C's stubs log theirs. */
#pragma once

#include <cstring>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/GSOptionEnums.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCSourceMap.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/HW/GSTCSources.h"

extern bool g_ref_no_depth;
extern bool g_ref_cpu_fb;
extern int g_ref_tex_in_rt;
extern bool g_ref_indexed4;
extern const u32* g_ref_clut;
extern const void* g_ref_gpu_clut;
void RefLog(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0);
long long RefTargetId(const gs_tc_target* t);
long long RefSourceId(const gs_tc_source* s);
long long RefRect(const int* r);
static inline long long RefRect(const GSVector4i& r) { return RefRect(r.v); }

static inline u32 RefStartBlock(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_start_block(bp, bw, psm, r.x, r.y); }
static inline u32 RefEndBlock(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_end_block(bp, bw, psm, r.z, r.w); }
static inline u32 RefUnwrappedEnd(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_end_block_unwrapped(bp, bw, psm, r.z, r.w); }

struct RefTarget : gs_tc_target
{
	const gs_tc_surface* S() const { return reinterpret_cast<const gs_tc_surface*>(static_cast<const gs_tc_target*>(this)); }
	bool Wraps() const { return gs_tc_surface_wraps(S()); }
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(S()); }
	bool Inside(u32 bp, u32 bw, u32 psm, const GSVector4i& r) { return gs_tc_surface_inside(S(), bp, bw, psm, r.v); }
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& r) { return gs_tc_surface_overlaps(S(), bp, bw, psm, r.v); }
	bool HasValidAlpha() const { return (m_valid_alpha_low | m_valid_alpha_high); }
	bool HasValidBitsForFormat(u32 psm, bool req_color, bool req_alpha) { return gs_tc_target_has_valid_bits(this, psm, req_color, req_alpha); }
	float GetScale() const { return m_scale; }
	void Update() { RefLog(20, RefTargetId(this)); }
	void UnscaleRTAlpha() { RefLog(22, RefTargetId(this)); }
};

struct RefSource : gs_tc_source
{
	void Update(const GSVector4i& r, int layer = 0) { RefLog(23, RefSourceId(this), RefRect(r), layer); }
	bool ClutMatch(const u32* clut, u16 pal) { return gs_tc_source_clut_match(this, clut, pal); }
};
static inline RefTarget* RefFT(gs_tc_source* s) { return reinterpret_cast<RefTarget*>(s->m_from_target); }

void RefDelete(RefTarget* t);

struct RefCachedCtx
{
	struct
	{
		u32 block;
		u32 Block() const { return block; }
	} FRAME;
};
struct RefRenderer
{
	gs_array_t* transfers;
	RefCachedCtx ctx;
	u32 DrawTransferCount() const { return (u32)transfers->count; }
	gs_upload_queue* DrawTransfers() { return GS_ARRAY_ITEMS(transfers, gs_upload_queue); }
	gs_upload_queue& LastDrawTransfer() { return DrawTransfers()[transfers->count - 1]; }
	RefCachedCtx* GetCachedCtx() { return &ctx; }
	void OffsetDraw(s32 fbp, s32 zbp, s32 x, s32 y) { RefLog(33, fbp, zbp, x, y); }
};
extern RefRenderer g_ref_renderer;

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;
	};
	struct SourceMap
	{
		gs_tc_source_map& m;
		gs_tc_source_destroy_fn destroy;
		void RemoveAt(RefSource* s) { gs_tc_source_map_remove_at(&m, s, destroy); }
	};
	FastList<RefTarget*> m_dst[2];
	SourceMap m_src;
	gs_flat_map_t m_surface_offset_cache;
	RefSource* m_created;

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
	static int ReadEndX(u32 bw, u32 psm, const GSVector4i& r) { return gs_tc_read_end_x(bw, psm, r.v); }
	static int PagesInTarget(const RefTarget* t, u32 bp, u32 bw, u32 psm, const GSVector4i& r)
	{
		return gs_tc_pages_in_target(t, bp, bw, psm, r.v) ? 1 : 0;
	}
	static SurfaceOffset From(const gs_tc_surface_offset& so)
	{
		SurfaceOffset r;
		r.is_valid = so.is_valid;
		r.b2a_offset = GSVector4i(so.b2a[0], so.b2a[1], so.b2a[2], so.b2a[3]);
		return r;
	}
	SurfaceOffset ComputeSurfaceOffset(u32 bp, u32 bw, u32 psm, const GSVector4i& r, const RefTarget* t)
	{
		if (!t)
			return {false, GSVector4i::zero()};
		return From(gs_tc_surface_offset_in_target(&m_surface_offset_cache, bp, bw, psm, r.v, t));
	}
	SurfaceOffset SurfaceOffsetOf(u32 a_bp, u32 a_bw, u32 a_psm, const GSVector4i& a_r, u32 b_bp, u32 b_bw, u32 b_psm, const GSVector4i& b_r)
	{
		const gs_tc_area a = {a_psm, a_bp, a_bw, {a_r.x, a_r.y, a_r.z, a_r.w}};
		const gs_tc_area b = {b_psm, b_bp, b_bw, {b_r.x, b_r.y, b_r.z, b_r.w}};
		return From(gs_tc_surface_offset_find(&m_surface_offset_cache, &a, &b));
	}

	void InvalidateSourcesFromTarget(const RefTarget* t) { RefLog(34, RefTargetId(t)); }
	void ResizeTarget(RefTarget* t, GSVector4i rect, u32 tbp, u32 psm, u32 tbw) { RefLog(35, RefTargetId(t), RefRect(rect), tbp * 100 + psm, tbw); }
	bool Read(RefTarget* t, const GSVector4i& r);
	bool CopyRGBFromDepthToColor(RefTarget* dst, RefTarget* depth_src)
	{
		RefLog(26, RefTargetId(dst), RefTargetId(depth_src));
		return true;
	}
	void AttachPaletteToSource(RefSource* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax)
	{
		RefLog(27, RefSourceId(s), pal, need_gs_texture, update_alpha_minmax);
	}
	void AttachPaletteToSource(RefSource* s, const void* gpu_clut) { RefLog(36, RefSourceId(s), gpu_clut != nullptr); }
	RefSource* LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
		const GSVector4i& r, const bool possible_shuffle, const bool linear, const u32 frame_fbp = 0xFFFFFFFF,
		bool req_color = true, bool req_alpha = true, bool palette = false);
	RefSource* CreateMergedSource(GIFRegTEX0 TEX0, GIFRegTEXA TEXA, GSTCSourceRegion region, float scale);
	RefSource* CreateSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, RefTarget* t, bool half_right, int x_offset,
		int y_offset, const GSVector2i* lod, const GSVector4i* src_range, const void* gpu_clut, GSTCSourceRegion region,
		int page_gather);

	RefSource* LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP,
		const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const u32 frame_fbp = 0xFFFFFFFF,
		bool req_color = true, bool req_alpha = true);
};
