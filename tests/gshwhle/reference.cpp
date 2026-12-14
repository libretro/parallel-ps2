/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWHle.c and GSRendererHWLife.c replace
 * (GSRendererHW's BeginHLEHardwareDraw, EndHLEHardwareDraw, SetTCOffset,
 * Destroy, PurgeTextureCache, ReadbackTextureCache, LookupPaletteSource,
 * Reset and UpdateSettings, with the GSTextureCache wrappers and its
 * LookupPaletteSource they call), cut as they were at 4408ff61e and kept
 * as they were: the methods made free functions of the C state, the
 * state's own reached through GSState, the renderer's through the C view,
 * the wrappers over the C functions (driver.c's stand-ins). Generated;
 * not edited. */
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCPaletteSource.h"
#include "GS/Renderers/HW/GSTCReadback.h"
#include "GS/Renderers/HW/GSTCTargetLife.h"
#include "GS/Renderers/Common/GSDevice.h"

/* the texture cache's wrappers, as GSTextureCache.h and .cpp had them */
struct RefTC : gs_tc
{
	typedef gs_tc_target Target;
	enum { RenderTarget = GS_TC_RENDER_TARGET };
	gs_fast_list** dst_lists() const { return const_cast<gs_fast_list**>(lists); }
	void RemoveAll(bool sources, bool targets, bool hash_cache) { gs_tc_remove_all(this, sources, targets, hash_cache); }
	void ReadbackAll() { gs_tc_readback_all(this); }
	void TargetsRestored() { gs_tc_pages_restored_targets(&rb, dst_lists()); }
	bool RestoreTargets(u64 key) { return gs_tc_snapshot_restore(gs_tc_life_env_of(this), key); }
	GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size);
};
GSTexture* RefTC::LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size)
{
	const int sz[2] = {size.x, size.y};
	int off[2];
	gs_tc_target* const t = gs_tc_lookup_palette_target(&dst[RenderTarget], CBP, CPSM, CBW, sz,
		GSConfig.UserHacks_HalfPixelOffset, off, scale, sample);
	if (!t)
		return nullptr;
	offset = GSVector2i(off[0], off[1]);
	return t->m_texture;
}

#define g_texture_cache (static_cast<RefTC*>(g_tc))

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); (void)S;
#define ResetBase(h) S.ResetBase(h)
#define UpdateSettingsBase(o) S.UpdateSettingsBase(o)
#define ResetStates() gs_hw_reset_states(r_)
#define m_state_loading S.m_state_loading
#define m_mipmap S.m_mipmap
#define m_pixel_feedback_ok S.m_pixel_feedback_ok
#define m_conf (*reinterpret_cast<GSHWDrawConfig*>(&r_->hw.m_conf))
#define m_rr5_native_depth_draw (r_->hw.m_rr5_native_depth_draw)
#define m_display_after_load (r_->hw.m_display_after_load)
#define m_userhacks_tcoffset_x (r_->hw.m_userhacks_tcoffset_x)
#define m_userhacks_tcoffset_y (r_->hw.m_userhacks_tcoffset_y)
#define m_userhacks_tcoffset (r_->hw.m_userhacks_tcoffset)

static void ref_SetTCOffset(gs_renderer_hw* r_)
{
	REF_SELF
	m_userhacks_tcoffset_x = pcsx2_max_i(GSConfig.UserHacks_TCOffsetX, 0) / -1000.0f;
	m_userhacks_tcoffset_y = pcsx2_max_i(GSConfig.UserHacks_TCOffsetY, 0) / -1000.0f;
	m_userhacks_tcoffset = m_userhacks_tcoffset_x < 0.0f || m_userhacks_tcoffset_y < 0.0f;
}

#define SetTCOffset() ref_SetTCOffset(r_)

extern "C" void ref_destroy(gs_renderer_hw* r_)
{
	REF_SELF
	g_texture_cache->RemoveAll(true, true, true);
}

extern "C" void ref_purge_texture_cache(gs_renderer_hw* r_, bool sources, bool targets, bool hash_cache)
{
	REF_SELF
	g_texture_cache->RemoveAll(sources, targets, hash_cache);
}

extern "C" void ref_readback_texture_cache(gs_renderer_hw* r_)
{
	REF_SELF
	g_texture_cache->ReadbackAll();
}

static GSTexture* ref_LookupPaletteSource(gs_renderer_hw* r_, u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size)
{
	REF_SELF
	return g_texture_cache->LookupPaletteSource(CBP, CPSM, CBW, offset, scale, sample, size);
}

extern "C" void ref_reset(gs_renderer_hw* r_, bool hardware_reset)
{
	REF_SELF
	m_rr5_native_depth_draw = ~u64(0);
	// Read back on CSR Reset, conditional downloading on render swap etc handled elsewhere.
	if (!hardware_reset)
		g_texture_cache->ReadbackAll();

	/* The hash cache stays: its entries are found by the bytes and
	 * registers that made them, so a reset or a state load cannot make
	 * one wrong. The sources dropped here give their references back.
	 * A load of a state this instance took gets the targets back as they
	 * were when it was taken; any other reset or load starts without. */
	m_display_after_load = false;
	if (!(m_state_loading && GSSnapshotLoad && g_texture_cache->RestoreTargets(GSSnapshotKey)))
	{
		if (m_state_loading)
			g_texture_cache->TargetsRestored();
		g_texture_cache->RemoveAll(true, true, false);
		m_display_after_load = m_state_loading;
	}

	ResetBase(hardware_reset);
}

static void ref_update_settings_(gs_renderer_hw* r_, const EmuGSOptions& old_config)
{
	REF_SELF
	UpdateSettingsBase(old_config);
	m_mipmap = (GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED);
	SetTCOffset();
	m_pixel_feedback_ok = g_gs_device && g_gs_device->Features().texture_barrier &&
		GSConfig.AccurateBlendingUnit != GS_BLEND_MINIMUM;
}

static GSHWDrawConfig& ref_BeginHLEHardwareDraw(gs_renderer_hw* r_,
	GSTexture* rt, GSTexture* ds, float rt_scale, GSTexture* tex, float tex_scale, const GSVector4i& unscaled_rect)
{
	REF_SELF
	ResetStates();

	// Bit gross, but really no other way to ensure there's nothing of the last draw left over.
	GSHWDrawConfig& config = m_conf;
	memset(&config.cb_vs, 0, sizeof(config.cb_vs));
	memset(&config.cb_ps, 0, sizeof(config.cb_ps));
	config.cb_ps.TA_MaxDepth_Af.z = 1.0f; /* no clamp (EmulateZbuffer) */

	// Reused between draws, since the draw config is shared, you can't have multiple draws in flight anyway.
	static GSVertex vertices[4];
	static constexpr u16 indices[6] = {0, 1, 2, 2, 1, 3};

#define V(i, x, y, u, v) \
	do \
	{ \
		vertices[i].XYZ.X = x; \
		vertices[i].XYZ.Y = y; \
		vertices[i].U = u; \
		vertices[i].V = v; \
	} while (0)

	const GSVector4i fp_rect = unscaled_rect.sll32<4>();
	V(0, fp_rect.x, fp_rect.y, fp_rect.x, fp_rect.y); // top-left
	V(1, fp_rect.z, fp_rect.y, fp_rect.z, fp_rect.y); // top-right
	V(2, fp_rect.x, fp_rect.w, fp_rect.x, fp_rect.w); // bottom-left
	V(3, fp_rect.z, fp_rect.w, fp_rect.z, fp_rect.w); // bottom-right

#undef V

	GSTexture* rt_or_ds = rt ? rt : ds;
	config.rt = rt;
	config.ds = ds;
	config.tex = tex;
	config.pal = nullptr;
	config.indices = indices;
	config.verts = vertices;
	config.nverts = static_cast<u32>(C89_ARRAY_SIZE(vertices));
	config.nindices = static_cast<u32>(C89_ARRAY_SIZE(indices));
	config.indices_per_prim = 3;
	config.drawlist       = nullptr;
	config.drawlist_count = 0;
	config.scissor = rt_or_ds->GetRect();
	config.drawarea = config.scissor;
	config.topology = GSHWDrawConfig::Topology::Triangle;
	config.blend = GSHWDrawConfig::BlendState();
	config.depth = GSHWDrawConfig::DepthStencilSelector::NoDepth();
	config.colormask = GSHWDrawConfig::ColorMaskSelector();
	config.colormask.wrgba = 0xf;
	config.require_one_barrier = false;
	config.require_full_barrier = false;
	config.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Off;
	config.datm = SetDATM::DATM0;
	config.line_expand = false;
	config.alpha_second_pass.enable = false;
	config.vs.key = 0;
	config.vs.tme = tex != nullptr;
	config.vs.iip = true;
	config.vs.fst = true;
	config.ps.key_lo = 0;
	config.ps.key_hi = 0;
	config.ps.tfx = tex ? TFX_DECAL : TFX_NONE;
	config.ps.iip = true;
	config.ps.fst = true;

	if (tex)
	{
		const GSVector2i texsize = tex->GetSize();
		config.cb_ps.WH = GSVector4(static_cast<float>(texsize.x) / tex_scale,
			static_cast<float>(texsize.y) / tex_scale, static_cast<float>(texsize.x), static_cast<float>(texsize.y));
		config.cb_ps.STScale = GSVector2(1.0f);
		config.cb_vs.texture_scale = GSVector2((1.0f / 16.0f) / config.cb_ps.WH.x, (1.0f / 16.0f) / config.cb_ps.WH.y);
	}

	const GSVector2i rtsize = rt_or_ds->GetSize();
	config.cb_vs.vertex_scale = GSVector2(2.0f * rt_scale / (rtsize.x << 4), 2.0f * rt_scale / (rtsize.y << 4));
	config.cb_vs.vertex_offset = GSVector2(-1.0f / rtsize.x + 1.0f, -1.0f / rtsize.y + 1.0f);

	return config;
}

extern "C" void ref_end_hle_draw(gs_renderer_hw* r_, bool force_copy_on_hazard)
{
	REF_SELF
	GSHWDrawConfig& config = m_conf;

	GSTexture* copy = nullptr;
	if (config.tex && (config.tex == config.rt || config.tex == config.ds))
	{
		const GSDevice::FeatureSupport features = g_gs_device->Features();

		if (!force_copy_on_hazard && config.tex == config.rt && features.texture_barrier)
		{
			// Sample RT 1:1.
			config.require_one_barrier = !features.framebuffer_fetch;
			config.ps.tex_is_fb = true;
		}
		else if (!force_copy_on_hazard && config.tex == config.ds && !config.depth.zwe &&
				 features.test_and_sample_depth)
		{
			// Safe to read depth buffer.
		}
		else
		{
			// Have to copy texture. Assume the whole thing is read, in all the cases this is used, it is.
			GSTexture* src = (config.tex == config.rt) ? config.rt : config.ds;
			copy = g_gs_device->CreateTexture(src->GetWidth(), src->GetHeight(), 1, src->GetFormat(), true);
			if (!copy)
				return;

			const GSVector4i copy_rect =  config.drawarea.rintersect(src->GetRect());
			g_gs_device->CopyRect(src, copy, copy_rect - copy_rect.xyxy(), copy_rect.x, copy_rect.y);
			config.tex = copy;
		}
	}

	// Drop color1 if dual-source is not being used.
	config.ps.no_color = !config.rt;
	config.ps.no_color1 = !config.rt || !config.blend.enable ||
						  (!GSDevice::IsDualSourceBlendFactor(config.blend.src_factor) &&
							  !GSDevice::IsDualSourceBlendFactor(config.blend.dst_factor));

	g_gs_device->RenderHW(m_conf);

	if (copy)
		g_gs_device->Recycle(copy);
}

extern "C" void ref_update_settings(gs_renderer_hw* r, const EmuGSOptions* old_config) { ref_update_settings_(r, *old_config); }
extern "C" GS_TC_TEX* ref_lookup_palette_source(gs_renderer_hw* r, u32 CBP, u32 CPSM, u32 CBW, gs_point* offset, float* scale,
	float* sample, const gs_point* size)
{
	GSVector2i off(offset->x, offset->y);
	GSTexture* const t = ref_LookupPaletteSource(r, CBP, CPSM, CBW, off, scale, sample, GSVector2i(size->x, size->y));
	offset->x = off.x;
	offset->y = off.y;
	return reinterpret_cast<GS_TC_TEX*>(t);
}
extern "C" gs_hw_draw_config* ref_begin_hle_draw(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, float rt_scale, GS_TC_TEX* tex,
	float tex_scale, const int unscaled_rect[4])
{
	GSHWDrawConfig& c = ref_BeginHLEHardwareDraw(r, reinterpret_cast<GSTexture*>(rt), reinterpret_cast<GSTexture*>(ds), rt_scale,
		reinterpret_cast<GSTexture*>(tex), tex_scale, GSVector4i(unscaled_rect[0], unscaled_rect[1], unscaled_rect[2], unscaled_rect[3]));
	return reinterpret_cast<gs_hw_draw_config*>(&c);
}
