/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the moves (reference.cpp) reach: targets as the cache's C part
 * lays them out seen from C++, the cache's lists, heights, offsets and
 * remaps, the C they call (held to its own C++ elsewhere), and the
 * device, the test's. */
#pragma once

#include <cstdlib>
#include <cstring>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/HW/GSTCRelayout.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCMoveRemap.h"
#include "GS/GSLocalMemory.h"

extern GSDevice* g_ref_device;
extern bool g_ref_directx;
#define REF_MAX_FRAMEBUFFER_HEIGHT 1280

/* The C the reference's world calls, run against its device and its
 * memory and heights */
struct RefWorldScope
{
	gs_device* save;
	RefWorldScope();
	~RefWorldScope();
};

static inline gs_tc_move_remap* RefRemapBuild(gs_tc_move_remaps* m, const u32 move[12], const gs_tc_target* src, const gs_tc_target* dst)
{
	RefWorldScope s;
	return gs_tc_move_remap_build(m, move, src, dst);
}

struct RefTarget : gs_tc_target
{
	int id;
	void Update();
	void UpdateIfDirtyIntersects(const GSVector4i& rc);
	void UnscaleRTAlpha()
	{
		RefWorldScope s;
		gs_tc_target_rt_alpha(this, false);
	}
	bool ResizeTexture(int w, int h, bool recycle_old)
	{
		RefWorldScope s;
		return gs_tc_target_resize_texture_ex(this, w, h, recycle_old);
	}
	void UpdateValidity(const GSVector4i& r, bool can_resize = true) { gs_tc_target_update_validity(this, r.v, can_resize); }
	void UpdateDrawn(const GSVector4i& r, bool can_resize = true) { gs_tc_target_update_drawn(this, r.v, can_resize); }
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& r) const
	{
		return gs_tc_surface_overlaps(reinterpret_cast<const gs_tc_surface*>(this), bp, bw, psm, r.v);
	}
};

struct RefLM
{
	static bool IsPageAligned(u32 psm, const GSVector4i& rc)
	{
		const int r[4] = {rc.x, rc.y, rc.z, rc.w};
		return gs_lm_page_aligned_mask(psm, r) == 0xffff;
	}
	static u32 GetStartBlockAddress(u32 bp, u32 bw, u32 psm, GSVector4i rect) { return gs_psm_start_block(bp, bw, psm, rect.x, rect.y); }
};

void RefShuffleDraw(RefTarget* t, const GSVector4i& bbox, bool read_ba, bool write_rg);
void RefInvalidate(u32 bp, u32 bw, u32 psm, const GSVector4i& r);

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;
	};
	FastList<RefTarget*> m_dst[2];
	FastList<gs_tc_target_height> m_target_heights;
	gs_flat_map_t m_surface_offset_cache;
	gs_tc_move_remaps m_move_remaps;
	int m_expected_src_bp = -1;
	int m_remembered_src_bp = -1;
	int m_expected_dst_bp = -1;
	int m_remembered_dst_bp = -1;

	RefTarget* GetExactTarget(u32 BP, u32 BW, int type, u32 end_bp)
	{
		return static_cast<RefTarget*>(gs_tc_get_exact_target(m_dst[type].C(), BP, BW, end_bp));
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
	SurfaceOffset ComputeSurfaceOffset(u32 bp, u32 bw, u32 psm, const GSVector4i& r, const RefTarget* t)
	{
		const gs_tc_surface_offset so = gs_tc_surface_offset_in_target(&m_surface_offset_cache, bp, bw, psm, r.v, t);
		SurfaceOffset o;
		o.is_valid = so.is_valid;
		o.b2a_offset = GSVector4i(so.b2a[0], so.b2a[1], so.b2a[2], so.b2a[3]);
		return o;
	}
	static void CopyPages(RefTarget* src, u32 sbw, u32 src_offset, RefTarget* dst, u32 dbw, u32 dst_offset, u32 num_pages)
	{
		RefWorldScope s;
		gs_tc_copy_pages(src, sbw, src_offset, dst, dbw, dst_offset, num_pages, GS_SHADER_CONVERT_COPY);
	}
	/* (the test's: the cache's lookup past keep) */
	RefTarget* LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, const RefTarget* keep = nullptr);
	RefTarget* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid, float scale, int type);

	bool Move(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h);
	bool MoveInTargets(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h);
	bool ShuffleMove(u32 BP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h);
	bool PageMove(u32 SBP, u32 DBP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h);
};
