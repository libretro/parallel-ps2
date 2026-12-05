/* SPDX-License-Identifier: LGPL-3.0+ */
/* What making targets (reference.cpp) reaches: targets and sources as the
 * cache's C part lays them out seen from C++, the cache's lists, park,
 * pool and offsets, the renderer's transfers, the C it calls (held to its
 * own C++ elsewhere), and the device, the test's. */
#pragma once

#include <cmath>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSState.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/Common/GSArray.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/HW/GSTCRelayout.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/HW/GSTCTargetLife.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCReadback.h"

extern GSDevice* g_ref_device;
extern bool g_ref_no_depth;
extern bool g_ref_preload;

struct RefTarget : gs_tc_target
{
	int id;
	void Update();
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& r) const
	{
		return gs_tc_surface_overlaps(reinterpret_cast<const gs_tc_surface*>(this), bp, bw, psm, r.v);
	}
	void UpdateValidity(const GSVector4i& r, bool can_resize = true) { gs_tc_target_update_validity(this, r.v, can_resize); }
	void ResizeValidity(const GSVector4i& r) { gs_tc_target_resize_validity(this, r.v); }
	bool ResizeTexture(int w, int h, bool recycle_old) { return gs_tc_target_resize_texture_ex(this, w, h, recycle_old); }
	void ScaleRTAlpha() { gs_tc_target_rt_alpha(this, true); }
	float GetScale() const { return m_scale; }
};
struct RefSource : gs_tc_source
{
};

struct RefLM
{
	static u32 GetUnwrappedEndBlockAddress(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_end_block_unwrapped(bp, bw, psm, r.z, r.w); }
	static u32 GetStartBlockAddress(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_start_block(bp, bw, psm, r.x, r.y); }
};

struct RefHW
{
	gs_array_t* q;
	u32 DrawTransferCount() const { return static_cast<u32>(q->count); }
	gs_upload_queue* DrawTransfers() { return GS_ARRAY_ITEMS(q, gs_upload_queue); }
	gs_upload_queue& LastDrawTransfer() { return DrawTransfers()[q->count - 1]; }
	void EraseDrawTransfer(u32 i) { gs_array_erase(q, i); }
	void PopDrawTransfer() { q->count--; }
};
extern RefHW* g_ref_hw;

struct RefTC;
extern RefTC* g_ref_tc;
RefTarget* RefCreate(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear);

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;
	};
	FastList<RefTarget*> m_dst[2];
	gs_flat_map_t m_surface_offset_cache;
	gs_tc_readback m_rb;
	gs_tc_park m_park;
	gs_tc_drop m_drop;
	gs_tc_drop_env m_env;
	gs_tc_life_env m_life;

	bool TakeRestoredPages(u32 bp, u32 bw, u32 psm, const GSVector4i& r) { return gs_tc_take_restored_pages(&m_rb, bp, bw, psm, r.v); }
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
	static void AddDirtyRectTarget(RefTarget* t, GSVector4i r, u32 psm, u32 bw, RGBAMask rgba) { gs_tc_target_add_dirty(t, r.v, psm, bw, rgba); }
	void ParkTarget(RefTarget* t) { gs_tc_park_target(&m_park, &m_drop, t, &m_env); }
	bool CopyTargetPagesInto(RefTarget* t, RefTarget* dst, const GSVector4i& draw_rect, bool keep_under_draw)
	{
		return gs_tc_copy_target_pages_into(t, dst, draw_rect.v, keep_under_draw);
	}
	/* (the test's: the display's target there, or none) */
	RefTarget* LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used, u32 fbmask, bool is_frame);

	RefTarget* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, float scale, int type, bool used = true,
		u32 fbmask = 0, bool is_frame = false, bool preload = g_ref_preload, bool preserve_target = true,
		const GSVector4i draw_rc = GSVector4i::zero(), RefSource* src = nullptr);
	bool PreloadTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, bool is_frame, bool preload,
		bool preserve_target, const GSVector4i draw_rect, RefTarget* dst, RefSource* src = nullptr);
	RefTarget* LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback);
};

inline RefTarget* RefCreate(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear)
{
	return static_cast<RefTarget*>(gs_tc_target_create(&g_ref_tc->m_life, TEX0, w, h, scale, type, clear));
}
