/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the merged source (reference.cpp) reaches: render targets as the
 * cache's C part lays them out seen from C++, the cache's lists, source
 * map and offsets, local memory's reads and the device as the test's
 * own: each call into them logged as the C's stubs log theirs. */
#pragma once

#include <cstring>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/Common/GSTexture.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSHWDrawConfig.h"
#include "GS/Renderers/Common/GSScratch.h"
#include "GS/Renderers/Common/GSStableGroup.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCSourceMap.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/HW/GSTCSources.h"

enum class ShaderConvert : int
{
	COPY = GS_SHADER_CONVERT_COPY
};

extern bool g_ref_preload;
extern u8* g_ref_scratch;
void RefLog(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0);
void RefRtx(const GSOffset& off, const GSVector4i& r, u8* dst, int pitch, const GIFRegTEXA& TEXA);
void RefMergedInit();
void RefMergedFree();

struct RefTarget : gs_tc_target
{
};
struct RefSource : gs_tc_source
{
};

/* The device as GSDevice was: the batch through the device's call when it
 * has one, else a stretch a rect */
struct RefDevice
{
	GSTexture* CreateRenderTarget(int w, int h, GSTexture::Format format, bool clear = true)
	{
		return static_cast<GSTexture*>(gs_device_create_render_target(g_gs_device_c, w, h, static_cast<unsigned>(format), clear));
	}
	GSTexture* CreateTexture(int w, int h, int levels, GSTexture::Format format, bool prefer_reuse = false)
	{
		return static_cast<GSTexture*>(gs_device_create_texture(g_gs_device_c, w, h, levels, static_cast<unsigned>(format), prefer_reuse));
	}
	void Recycle(GSTexture* t) { gs_device_recycle(g_gs_device_c, t); }
	static int Same(const void* a, const void* b)
	{
		const gs_multi_stretch_rect* l = static_cast<const gs_multi_stretch_rect*>(a);
		const gs_multi_stretch_rect* r = static_cast<const gs_multi_stretch_rect*>(b);
		return l->src == r->src && l->linear == r->linear;
	}
	static void SortMultiStretchRects(gs_multi_stretch_rect* rects, u32 n) { gs_stable_group(rects, n, sizeof(*rects), Same); }
	void DrawMultiStretchRects(const gs_multi_stretch_rect* rects, u32 n, GSTexture* dTex, ShaderConvert shader)
	{
		gs_device* const d = g_gs_device_c;
		if (d->m_ops->draw_multi_stretch_rects)
		{
			d->m_ops->draw_multi_stretch_rects(d, rects, n, dTex, static_cast<int>(shader));
			return;
		}
		for (u32 i = 0; i < n; i++)
		{
			const gs_multi_stretch_rect& sr = rects[i];
			if (rects[0].wmask.wrgba != 0xf)
				d->m_ops->stretch_rect_mask(d, sr.src, reinterpret_cast<const gs_rectf*>(&sr.src_rect), dTex,
					reinterpret_cast<const gs_rectf*>(&sr.dst_rect), rects[0].wmask.wr, rects[0].wmask.wg, rects[0].wmask.wb,
					rects[0].wmask.wa, GS_SHADER_CONVERT_COPY);
			else
				d->m_ops->stretch_rect(d, sr.src, reinterpret_cast<const gs_rectf*>(&sr.src_rect), dTex,
					reinterpret_cast<const gs_rectf*>(&sr.dst_rect), static_cast<int>(shader), sr.linear);
		}
	}
};
extern RefDevice g_ref_device;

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
		void Add(RefSource* s, const GIFRegTEX0& TEX0) { (void)TEX0; gs_tc_source_map_add(&m, s); }
	};
	FastList<RefTarget*> m_dst[2];
	SourceMap m_src;
	gs_flat_map_t m_surface_offset_cache;
	u64 m_source_memory_usage;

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
	RefSource* NewSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA) { return static_cast<RefSource*>(gs_tc_source_new(&TEX0, &TEXA)); }

	RefSource* CreateMergedSource(GIFRegTEX0 TEX0, GIFRegTEXA TEXA, GSTCSourceRegion region, float scale);
};
