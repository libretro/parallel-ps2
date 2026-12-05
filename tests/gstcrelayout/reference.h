/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the target reshaping (reference.cpp) uses: targets as the cache's
 * C part lays them out seen from C++, the cache's own few parts, and the
 * device, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/GSUtil.h"

extern GSDevice* g_ref_device;

struct RefLM
{
	struct psm_t
	{
		GSVector2i pgs;
		u32 bpp;
	};
	static psm_t m_psm[64];
};

struct RefTarget : gs_tc_target
{
	int id;
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	void UpdateDrawn(const GSVector4i& rect, bool can_resize = true) { gs_tc_target_update_drawn(this, rect.v, can_resize); }
	void UpdateValidity(const GSVector4i& rect, bool can_resize = true) { gs_tc_target_update_validity(this, rect.v, can_resize); }
	void UnscaleRTAlpha();
	void Update();
	bool ResizeTexture(int new_unscaled_width, int new_unscaled_height, bool recycle_old = true);
};

struct RefTC
{
	u64 m_target_memory_usage = 0;
	FastList<gs_tc_target_height> m_target_heights;
	GSVector2i GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand = true)
	{
		int r[2];
		gs_tc_target_size(m_target_heights.C(), bp, fbw, psm, min_width, min_height, can_expand, r);
		return GSVector2i(r[0], r[1]);
	}
	static GSVector2i ScaleRenderTargetSize(const GSVector2i& sz, float scale)
	{
		int r[2];
		gs_tc_scale_size(r, sz.x, sz.y, scale);
		return GSVector2i(r[0], r[1]);
	}
	static GSVector4i RelayoutRect(const GSVector4i& r, const GSVector2i& pgs, int old_tbw, int tbw)
	{
		int o[4];
		gs_int2 p;
		p.x = pgs.x;
		p.y = pgs.y;
		gs_tc_relayout_rect(o, r.v, p, old_tbw, tbw);
		return GSVector4i(o[0], o[1], o[2], o[3]);
	}
	static void AddDirtyRectTarget(RefTarget* target, GSVector4i rect, u32 psm, u32 bw, RGBAMask rgba)
	{
		gs_tc_target_add_dirty(target, rect.v, psm, bw, rgba);
	}
	void InvalidateSourcesFromTarget(const RefTarget* t);
	void ResizeTarget(RefTarget* t, GSVector4i rect, u32 tbp, u32 psm, u32 tbw);
	bool WidenTarget(RefTarget* t, int new_width);
	bool RelayoutTargetWidth(RefTarget* t, u32 new_tbw, int max_height, GSTexture* from = nullptr, ShaderConvert shader = ShaderConvert::COPY);
	bool CopyTargetPagesInto(RefTarget* t, RefTarget* dst, const GSVector4i& draw_rect, bool keep_under_draw);
	bool RelayoutTarget(RefTarget* t, u32 tbw, bool keep_none = false, const GSVector4i& draw_rect = GSVector4i::zero());
};
extern RefTC* g_ref_tc;
