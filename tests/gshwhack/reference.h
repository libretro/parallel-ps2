/* SPDX-License-Identifier: LGPL-3.0+ */
/* The games' fixes as they were before GSHwHack.c (reference.cpp, the
 * old Renderers/HW/GSHwHack.cpp kept as it was) and the old C++ they
 * called, standing in here: GSRendererHW, the texture cache and the
 * device, each reaching what the test records (driver.cpp) through the
 * same C entry points GSHwHack.c calls, so the two can be compared call
 * for call. GSRendererHW here is gs_renderer_hw's layout, as the real
 * one is (its own data is gs_hw_state). */
#pragma once

#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/GSUtil.h"
#include "GS/GSPsm.h"

class GSTCTarget : public gs_tc_target
{
public:
	__fi GSTexture* GetTexture() const { return m_texture; }
	__fi const GSVector2i& GetUnscaledSize() const { return m_unscaled_size; }
	__fi GSVector4i GetUnscaledRect() const { return GSVector4i::loadh(m_unscaled_size); }
	__fi float GetScale() const { return m_scale; }
	void ScaleRTAlpha() { gs_tc_target_scale_rt_alpha(this); }
	void Update(bool cannot_scale = false) { gs_tc_target_update(this, cannot_scale); }
	bool ResizeTexture(int new_unscaled_width, int new_unscaled_height, bool recycle_old = true)
	{
		(void)recycle_old;
		return gs_tc_target_resize_texture(this, new_unscaled_width, new_unscaled_height);
	}
	void UpdateDrawn(const GSVector4i& rect, bool can_resize = true) { gs_tc_target_update_drawn(this, rect.v, can_resize); }
	void UpdateValidity(const GSVector4i& rect, bool can_resize = true) { gs_tc_target_update_validity(this, rect.v, can_resize); }
};

class GSTCSource : public gs_tc_source
{
};

/* The texture cache: its lookups as the test records them */
class GSTextureCache
{
public:
	using Target = GSTCTarget;
	using Source = GSTCSource;
	enum
	{
		RenderTarget = GS_TC_RENDER_TARGET,
		DepthStencil = GS_TC_DEPTH_STENCIL
	};

	Target* LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_rgb = true, bool preserve_alpha = true,
		const GSVector4i draw_rc = GSVector4i::zero(), bool is_shuffle = false, bool possible_clear = false, bool preserve_scale = false,
		const Target* keep = nullptr, const Target* in_use = nullptr);
	Target* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, float scale, int type, bool used = true, u32 fbmask = 0,
		bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_target = true,
		const GSVector4i draw_rc = GSVector4i::zero(), GSTCSource* src = nullptr);
	GSTexture* LookupPaletteObject(const u32* clut, u16 pal, bool need_gs_texture);
	void InvalidateVideoMemType(int type, u32 bp, u32 write_psm = PSMCT32, u32 write_fbmsk = 0, bool dirty_only = false,
		const Target* keep = nullptr);
	void InvalidateTemporarySource();
};

/* The device: what the fixes drew with, on the C device's operations */
class RefDevice
{
public:
	void ClearRenderTarget(GSTexture* t, u32 c) { t->SetClearColor(c); }
	void ClearDepth(GSTexture* t, float d) { t->SetClearDepth(d); }
	void CopyRect(GSTexture* sTex, GSTexture* dTex, const GSVector4i& r, u32 destX, u32 destY)
	{
		g_gs_device_c->m_ops->copy_rect(g_gs_device_c, sTex, dTex, reinterpret_cast<const gs_recti*>(&r), destX, destY);
	}
	void StretchRect(GSTexture* sTex, const GSVector4& sRect, GSTexture* dTex, const GSVector4& dRect,
		ShaderConvert shader = ShaderConvert::COPY, bool linear = true)
	{
		g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, sTex, reinterpret_cast<const gs_rectf*>(&sRect), dTex,
			reinterpret_cast<const gs_rectf*>(&dRect), static_cast<int>(shader), linear);
	}
	void StretchRect(GSTexture* sTex, const GSVector4& sRect, GSTexture* dTex, const GSVector4& dRect, bool red,
		bool green, bool blue, bool alpha, ShaderConvert shader = ShaderConvert::COPY)
	{
		g_gs_device_c->m_ops->stretch_rect_mask(g_gs_device_c, sTex, reinterpret_cast<const gs_rectf*>(&sRect), dTex,
			reinterpret_cast<const gs_rectf*>(&dRect), red, green, blue, alpha, static_cast<int>(shader));
	}
};

/* The renderer: gs_renderer_hw's layout, with what the fixes called */
class GSRendererHW : public gs_state, public gs_hw_state
{
public:
	using GSC_Ptr = bool (*)(GSRendererHW& r, int& skip);
	using OI_Ptr = bool (*)(GSRendererHW& r, GSTexture* rt, GSTexture* ds, GSTextureCache::Source* t);
	using MV_Ptr = bool (*)(GSRendererHW& r);

	enum ShuffleProcessing
	{
		SHUFFLE_READ = 1,
		SHUFFLE_WRITE,
		SHUFFLE_READWRITE,
	};

	static inline int& s_n = gs_state_n;

	gs_renderer_hw* AsC() { return reinterpret_cast<gs_renderer_hw*>(static_cast<gs_state*>(this)); }

	float GetTextureScaleFactor() { return gs_renderer_hw_texture_scale_factor(AsC()); }
	GSVector2i GetTargetSize()
	{
		const gs_point p = gs_renderer_hw_target_size(AsC());
		return GSVector2i(p.x, p.y);
	}
	GSHWDrawConfig& BeginHLEHardwareDraw(
		GSTexture* rt, GSTexture* ds, float rt_scale, GSTexture* tex, float tex_scale, const GSVector4i& unscaled_rect)
	{
		return *static_cast<GSHWDrawConfig*>(
			gs_renderer_hw_begin_hle_draw(AsC(), rt, ds, rt_scale, tex, tex_scale, unscaled_rect.v));
	}
	void EndHLEHardwareDraw(bool force_copy_on_hazard = false) { gs_renderer_hw_end_hle_draw(AsC(), force_copy_on_hazard); }
	void SwSpriteRender() { gs_renderer_hw_sw_sprite_render(AsC()); }
	bool CanUseSwSpriteRender() { return gs_renderer_hw_can_use_sw_sprite_render(AsC()); }
	bool TryAlphaTest(u32& fm, u32& zm)
	{
		const gs_draw_query q = gs_state_draw_query(this);
		return gs_draw_try_alpha_test(&q, &fm, &zm);
	}

	/* (the old member's call: the renderer's software primitive renderer) */
	bool SwPrimRender(GSRendererHW& r, bool invalidate_tc, bool add_ee_transfer);

	void UpdateRenderFixes();
	bool IsBadFrame();
};

/* The renderer's software primitive renderer, as the reference calls it
 * through SwPrimRender */
bool ref_sw_prim_render(GSRendererHW& r, bool invalidate_tc, bool add_ee_transfer);
inline bool GSRendererHW::SwPrimRender(GSRendererHW& r, bool invalidate_tc, bool add_ee_transfer)
{
	return ref_sw_prim_render(r, invalidate_tc, add_ee_transfer);
}

/* The old GSHwHack.h */
class GSHwHack
{
public:
	static bool GSC_GiTS(GSRendererHW& r, int& skip);
	static bool GSC_Manhunt2(GSRendererHW& r, int& skip);
	static bool GSC_SacredBlaze(GSRendererHW& r, int& skip);
	static bool GSC_SandGrainGames(GSRendererHW& r, int& skip);
	static bool GSC_DTGames(GSRendererHW& r, int& skip);
	static bool GSC_MidnightClub3(GSRendererHW& r, int& skip);
	static bool GSC_TalesOfLegendia(GSRendererHW& r, int& skip);
	static bool GSC_UltramanFightingEvolution(GSRendererHW& r, int& skip);
	static bool GSC_TalesofSymphonia(GSRendererHW& r, int& skip);
	static bool GSC_Simple2000Vol114(GSRendererHW& r, int& skip);
	static bool GSC_UrbanReign(GSRendererHW& r, int& skip);
	static bool GSC_BlueTongueGames(GSRendererHW& r, int& skip);
	static bool GSC_Battlefield2(GSRendererHW& r, int& skip);
	static bool GSC_NFSUndercover(GSRendererHW& r, int& skip);
	static bool GSC_MetalGearSolid3(GSRendererHW& r, int& skip);
	static bool GSC_BigMuthaTruckers(GSRendererHW& r, int& skip);

	static bool OI_DBZBTGames(GSRendererHW& r, GSTexture* rt, GSTexture* ds, GSTextureCache::Source* t);
	static bool OI_RozenMaidenGebetGarden(GSRendererHW& r, GSTexture* rt, GSTexture* ds, GSTextureCache::Source* t);
	static bool OI_SonicUnleashed(GSRendererHW& r, GSTexture* rt, GSTexture* ds, GSTextureCache::Source* t);
	static bool OI_ArTonelico2(GSRendererHW& r, GSTexture* rt, GSTexture* ds, GSTextureCache::Source* t);
	static bool OI_Battlefield2(GSRendererHW& r, GSTexture* rt, GSTexture* ds, GSTextureCache::Source* t);

	static bool MV_Growlanser(GSRendererHW& r);

	template <typename F>
	struct Entry
	{
		const char* name;
		F ptr;
	};

	static const Entry<GSRendererHW::GSC_Ptr> s_get_skip_count_functions[16];
	static const Entry<GSRendererHW::OI_Ptr> s_before_draw_functions[5];
	static const Entry<GSRendererHW::MV_Ptr> s_move_handler_functions[1];
};

/* What the reference's UpdateRenderFixes picked (the old members) */
extern GSRendererHW::GSC_Ptr ref_gsc;
extern GSRendererHW::OI_Ptr ref_oi;
extern GSRendererHW::MV_Ptr ref_mv;

s16 ref_GSLookupGetSkipCountFunctionId(const char* name, size_t length);
s16 ref_GSLookupBeforeDrawFunctionId(const char* name, size_t length);
s16 ref_GSLookupMoveHandlerFunctionId(const char* name, size_t length);

#ifdef REFERENCE_BODY
/* What the old code's names were, for its text as it was */
struct RefLocalMemory
{
	static constexpr const gs_psm_attr* m_psm = gs_psm;
	enum
	{
		PSM_FMT_32 = GS_PSM_FMT_32
	};
	static u32 GetEndBlockAddress(u32 bp, u32 bw, u32 psm, GSVector4i rect)
	{
		return gs_psm_end_block(bp, bw, psm, rect.z, rect.w);
	}
};
extern GSTextureCache g_ref_texture_cache;
extern RefDevice g_ref_device;
#define GSLocalMemory RefLocalMemory
#define g_texture_cache (&g_ref_texture_cache)
#define g_gs_device (&g_ref_device)
#define m_gsc ref_gsc
#define m_oi ref_oi
#define m_mv ref_mv
#define GSLookupGetSkipCountFunctionId ref_GSLookupGetSkipCountFunctionId
#define GSLookupBeforeDrawFunctionId ref_GSLookupBeforeDrawFunctionId
#define GSLookupMoveHandlerFunctionId ref_GSLookupMoveHandlerFunctionId
#endif
