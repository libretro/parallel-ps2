/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the target operations (reference.cpp) use: targets as the cache's
 * C part lays them out seen from C++, and the device, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/Common/GSFastList.h"

extern GSDevice* g_ref_device;
extern int g_ref_updates; /* targets brought up to date, in order: an id each */

struct RefLM
{
	struct psm_t
	{
		GSVector2i pgs;
	};
	static psm_t m_psm[64];
};

struct RefTarget : gs_tc_target
{
	int id;
	GSVector2i GetUnscaledSize() const { return GSVector2i(m_unscaled_size.x, m_unscaled_size.y); }
	GSVector4i GetUnscaledRect() const { return GSVector4i::loadh(GetUnscaledSize()); }
	float GetScale() const { return m_scale; }
	void Update();
	void ScaleRTAlpha();
	void UnscaleRTAlpha();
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
	static u32 ConvertDepthToColor(float d, ShaderConvert convert)
	{
		return gs_tc_depth_to_colour(d, convert == ShaderConvert::FLOAT16_TO_RGB5A1, g_ref_device->Features().clip_control);
	}
	static GSVector2i ScaleRenderTargetSize(const GSVector2i& sz, float scale);
	static float ConvertColorToDepth(u32 c, ShaderConvert convert);
	bool CopyRGBFromDepthToColor(RefTarget* dst, RefTarget* depth_src);
	void CopyPages(RefTarget* src, u32 sbw, u32 src_offset, RefTarget* dst, u32 dbw, u32 dst_offset, u32 num_pages,
		ShaderConvert shader = ShaderConvert::COPY);
};
