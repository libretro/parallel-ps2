/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the source creation (reference.cpp) reaches: targets and sources
 * as the cache's C part lays them out seen from C++, the cache's source
 * map, and the device, renderer and rest of the cache as the test's own:
 * each call into them logged as the C's stubs log theirs. */
#pragma once

#include <cstring>
#include <cmath>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSOptionEnums.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/Common/GSTexture.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCSourceMap.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/HW/GSTCSources.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/HW/GSTCPaletteSource.h"
#include "GS/Renderers/HW/GSTCDisplay.h"

/* The shaders the creation uses, by the device's numbers */
enum class ShaderConvert : int
{
	COPY = GS_SHADER_CONVERT_COPY,
	RTA_DECORRECTION = GS_SHADER_CONVERT_RTA_DECORRECTION,
	FLOAT32_TO_RGBA8 = GS_SHADER_CONVERT_FLOAT32_TO_RGBA8,
	RGBA_TO_8I = GS_SHADER_CONVERT_RGBA_TO_8I
};

extern int g_ref_mipmap_mode;
extern bool g_ref_gpu_palette;
extern const u32* g_ref_clut;
void RefLog(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0);
long long RefTargetId(const gs_tc_target* t);
long long RefTexId(const void* t);
long long RefF4(const float* f);
long long RefRect(const int* r);

static inline u32 RefUnwrappedEnd(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_end_block_unwrapped(bp, bw, psm, r.z, r.w); }

struct RefTarget : gs_tc_target
{
	const gs_tc_surface* S() const { return reinterpret_cast<const gs_tc_surface*>(static_cast<const gs_tc_target*>(this)); }
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(S()); }
	GSVector4i GetUnscaledRect() const { return GSVector4i::loadh(m_unscaled_size); }
	void Update() { RefLog(20, RefTargetId(this)); }
	void UnscaleRTAlpha() { gs_tc_target_rt_alpha(this, false); }
};

struct RefSource : gs_tc_source
{
	void SetPages() { gs_tc_source_set_pages(this, nullptr, 0); }
};

/* The device: its calls go where the C's do */
struct RefDevice
{
	struct F
	{
		bool indexed4_conversion;
	} features;
	const F& Features() const { return features; }
	GSTexture* CreateRenderTarget(int w, int h, GSTexture::Format format, bool clear = true)
	{
		return static_cast<GSTexture*>(gs_device_create_render_target(nullptr, w, h, static_cast<unsigned>(format), clear));
	}
	GSTexture* CreateTexture(int w, int h, int levels, GSTexture::Format format, bool prefer_reuse = false)
	{
		return static_cast<GSTexture*>(gs_device_create_texture(nullptr, w, h, levels, static_cast<unsigned>(format), prefer_reuse));
	}
	void StretchRect(GSTexture* sTex, const GSVector4& sRect, GSTexture* dTex, const GSVector4& dRect, ShaderConvert shader, bool linear)
	{
		RefLog(50, RefTexId(sTex) * 100 + RefTexId(dTex), RefF4(sRect.v), RefF4(dRect.v), static_cast<int>(shader) * 2 + linear);
	}
	void CopyRect(GSTexture* sTex, GSTexture* dTex, const GSVector4i& r, u32 x, u32 y)
	{
		RefLog(51, RefTexId(sTex) * 100 + RefTexId(dTex), RefRect(r.v), x, y);
	}
	void ConvertToIndexedTexture(GSTexture* sTex, float sScale, u32 offsetX, u32 offsetY, u32 SBW, u32 SPSM, GSTexture* dTex, u32 DBW, u32 DPSM)
	{
		float f[4] = {sScale, 0, 0, 0};
		RefLog(52, RefTexId(sTex) * 100 + RefTexId(dTex), RefF4(f), offsetX * 100000ll + offsetY, (SBW * 64ll + SPSM) * 100000 + DBW * 64 + DPSM);
	}
};
extern RefDevice g_ref_device;

struct RefCachedCtx
{
	struct
	{
		u32 block;
		u32 FBMSK;
		u32 Block() const { return block; }
	} FRAME;
	struct
	{
		u32 block;
		u32 Block() const { return block; }
	} ZBUF;
};
struct RefRenderer
{
	RefCachedCtx ctx;
	RefCachedCtx* GetCachedCtx() { return &ctx; }
	bool TestChannelShuffle(RefTarget* t);
	bool IsTBPFrameOrZ(u32 tbp, bool frame_only = false);
	bool ChannelsSharedTEX0FRAME();
};
extern RefRenderer g_ref_renderer;

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	struct SourceMap
	{
		gs_tc_source_map& m;
		void Add(RefSource* s, const GIFRegTEX0& TEX0) { (void)TEX0; gs_tc_source_map_add(&m, s); }
	};
	SourceMap m_src;
	u64 m_source_memory_usage;
	RefSource* m_temporary_source;

	static int ReadEndX(u32 bw, u32 psm, const GSVector4i& r) { return gs_tc_read_end_x(bw, psm, r.v); }
	void FlushParked(u32 bp, u32 end_bp) { RefLog(53, bp, end_bp); }
	RefSource* NewSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA) { return static_cast<RefSource*>(gs_tc_source_new(&TEX0, &TEXA)); }
	void InvalidateVideoMemType(int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only)
	{
		RefLog(54, type, bp * 100 + write_psm, write_fbmsk, dirty_only);
	}
	gs_tc_hash_entry* LookupHashCache(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, bool& paltex, const u32* clut, const GSVector2i* lod, GSTCSourceRegion region);
	void AttachPaletteToSource(RefSource* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax)
	{
		gs_tc_source_attach_palette(s, nullptr, g_ref_clut, pal, need_gs_texture, update_alpha_minmax);
	}
	void AttachPaletteToSource(RefSource* s, GSTexture* gpu_clut) { gs_tc_source_attach_gpu_clut(s, gpu_clut); }

	RefSource* CreateSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, RefTarget* dst, bool half_right, int x_offset,
		int y_offset, const GSVector2i* lod, const GSVector4i* src_range, GSTexture* gpu_clut, GSTCSourceRegion region, int page_gather);
};
