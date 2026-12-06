/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the target lookup (reference.cpp) reaches: targets as the cache's
 * C part lays them out seen from C++, the cache's lists, park, pool,
 * heights and uploads, the C it calls (held to its own C++ elsewhere),
 * and the device, the test's. */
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
#include "GS/Renderers/HW/GSTCTargetLife.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCCreate.h"
#include "GS/Renderers/HW/GSTCDrop.h"

extern GSDevice* g_ref_device;
extern bool g_ref_no_depth;
extern bool g_ref_preload;
extern bool g_ref_native_palette;
extern int g_ref_hpo;
extern float g_ref_upscale;
extern bool g_ref_clip;

struct RefTarget : gs_tc_target
{
	int id;
	void Update();
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	bool Inside(u32 bp, u32 bw, u32 psm, const GSVector4i& r) const
	{
		return gs_tc_surface_inside(reinterpret_cast<const gs_tc_surface*>(this), bp, bw, psm, r.v);
	}
	void UpdateValidity(const GSVector4i& r, bool can_resize = true) { gs_tc_target_update_validity(this, r.v, can_resize); }
	void UnscaleRTAlpha() { gs_tc_target_rt_alpha(this, false); }
	bool HasValidAlpha() const { return (m_valid_alpha_low | m_valid_alpha_high); }
	GSVector4i GetUnscaledRect() const { return GSVector4i(0, 0, m_unscaled_size.x, m_unscaled_size.y); }
	float GetScale() const { return m_scale; }
};
void RefInvalidateSources(const RefTarget* t);
void RefDestroy(RefTarget* t);

struct RefLM
{
	static u32 GetUnwrappedEndBlockAddress(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_end_block_unwrapped(bp, bw, psm, r.z, r.w); }
};

struct RefTC;
extern RefTC* g_ref_tc;
RefTarget* RefCreate(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear);

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	FastList<RefTarget*> m_dst[2];
	FastList<gs_tc_target_height>* heights;
	u64* memory;
	gs_tc_create_env m_create;
	u64& Mem() { return *memory; }
#define m_target_memory_usage Mem()
#define m_target_heights (*heights)

	static GSVector2i ScaleRenderTargetSize(const GSVector2i& sz, float scale)
	{
		int r[2];
		gs_tc_scale_size(r, sz.x, sz.y, scale);
		return GSVector2i(r[0], r[1]);
	}
	static bool RelayoutTarget(RefTarget* t, u32 tbw, bool keep_none = false, const GSVector4i& draw_rect = GSVector4i::zero())
	{
		return gs_tc_relayout_target(t, tbw, keep_none, draw_rect.v);
	}
	static bool RelayoutTargetWidth(RefTarget* t, u32 new_tbw, int max_height, GSTexture* from = nullptr, ShaderConvert shader = ShaderConvert::COPY)
	{
		return gs_tc_relayout_target_width(t, new_tbw, max_height, from, static_cast<int>(shader));
	}
	void ScaleTargetForDisplay(RefTarget* t, const GIFRegTEX0& dispfb, int real_w, int real_h)
	{
		gs_tc_scale_target_for_display(t, dispfb.TBP0, dispfb.TBW, real_w, real_h, &m_target_memory_usage, m_target_heights.C());
	}
	static bool FullRectDirty(RefTarget* target, u32 rgba_mask) { return gs_tc_full_rect_dirty_mask(target, rgba_mask); }
	static void UpdateTarget(gs_tc_target* t);
	bool CopyRGBFromDepthToColor(RefTarget* dst, RefTarget* depth_src)
	{
		return gs_tc_copy_rgb_from_depth(dst, depth_src, UpdateTarget, &m_target_memory_usage, m_target_heights.C());
	}
	static float ConvertColorToDepth(u32 c, ShaderConvert convert) { return gs_tc_colour_to_depth(c, static_cast<int>(convert), g_ref_clip); }
	static u32 ConvertDepthToColor(float d, ShaderConvert convert) { return gs_tc_depth_to_colour(d, convert == ShaderConvert::FLOAT16_TO_RGB5A1, g_ref_clip); }
	bool PreloadTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, bool is_frame, bool preload,
		bool preserve_target, const GSVector4i draw_rect, RefTarget* dst)
	{
		const int sz[2] = {size.x, size.y}, vs[2] = {valid_size.x, valid_size.y};
		return gs_tc_preload_target(&m_create, TEX0, sz, vs, is_frame, preload, preserve_target, draw_rect.v, dst, nullptr);
	}

	RefTarget* LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = g_ref_preload, bool preserve_rgb = true, bool preserve_alpha = true,
		const GSVector4i draw_rc = GSVector4i::zero(), bool is_shuffle = false, bool possible_clear = false, bool preserve_scale = false,
		const RefTarget* keep = nullptr, const RefTarget* in_use = nullptr);
};

inline RefTarget* RefCreate(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear)
{
	return static_cast<RefTarget*>(gs_tc_target_create(g_ref_tc->m_create.life, TEX0, w, h, scale, type, clear));
}
