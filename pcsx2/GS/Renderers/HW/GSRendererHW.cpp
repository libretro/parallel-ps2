/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <assert.h>
#include <string.h> /* memset/memcpy */
#include <math.h>
#include <memalign.h>

#include "common/Align.h"
#include "common/MathUtils.h"

#include "GSRendererHW.h"
#include "../../../../patch_manager/ridge_racer_v/gsdx_view.h"
#include "GSSpriteSnap.h"
#include "GSSampleMap.h"
#include "../../../../libretro/patch_manager.h"
#include "../../GSUtil.h"
#include "../../GSVR.h"

/* --- the table GSState calls this renderer through (gs_state_ops) -------
 * Every one of these was a virtual function. The renderer is the first
 * argument, and each entry is this class's own function of that name. */
#define HW(gs) (static_cast<GSRendererHW*>(gs))
static void       hw_free(GSState* gs)                     { delete HW(gs); }
static void       hw_destroy(GSState* gs)                  { HW(gs)->Destroy(); }
static void       hw_reset(GSState* gs, bool hard)         { HW(gs)->Reset(hard); }
static void       hw_update_settings(GSState* gs, const EmuGSOptions* old_config) { HW(gs)->UpdateSettings(*old_config); }
static void       hw_update_render_fixes(GSState* gs)      { HW(gs)->UpdateRenderFixes(); }
static void       hw_vsync(GSState* gs, u32 field, bool registers_written, bool idle_frame) { gs_hw_vsync(HW(gs)->AsC(), field, registers_written, idle_frame); }
static void       hw_draw(GSState* gs)                     { gs_hw_draw(HW(gs)->AsC()); }
static void       hw_move(GSState* gs)                     { gs_hw_move(HW(gs)->AsC()); }
static void       hw_purge_texture_cache(GSState* gs, bool sources, bool targets, bool hash_cache) { HW(gs)->PurgeTextureCache(sources, targets, hash_cache); }
static void       hw_readback_texture_cache(GSState* gs)   { HW(gs)->ReadbackTextureCache(); }
static void       hw_mem_restored(GSState* gs, const u32* changed) { g_texture_cache->MemRestored(changed); }
static void       hw_snapshot_targets(GSState* gs, u64 key) { (void)gs; g_texture_cache->SnapshotTargets(key); }
static bool       hw_can_draw_runs(GSState* gs)            { return HW(gs)->CanDrawRuns(); }
static void       hw_invalidate_video_mem(GSState* gs, const GIFRegBITBLTBUF* b, const GSVector4i* r) { gs_hw_invalidate_video_mem(HW(gs)->AsC(), b, r->v); }
static void       hw_invalidate_local_mem(GSState* gs, const GIFRegBITBLTBUF* b, const GSVector4i* r, bool clut) { gs_hw_invalidate_local_mem(HW(gs)->AsC(), b, r->v, clut); }
static bool       hw_can_upscale(GSState* gs)              { return HW(gs)->CanUpscale(); }
static float      hw_get_upscale_multiplier(GSState* gs)   { return HW(gs)->GetUpscaleMultiplier(); }
static float      hw_get_texture_scale_factor(GSState* gs) { return HW(gs)->GetTextureScaleFactor(); }
static GSTexture* hw_lookup_palette_source(GSState* gs, u32 CBP, u32 CPSM, u32 CBW, GSVector2i* offset, float* scale, float* sample, const GSVector2i* size) { return HW(gs)->LookupPaletteSource(CBP, CPSM, CBW, *offset, scale, sample, *size); }
static GSTexture* hw_get_output(GSState* gs, int i, float* scale, int* y_offset) { return reinterpret_cast<GSTexture*>(gs_hw_get_output(HW(gs)->AsC(), i, scale, y_offset)); }
static GSTexture* hw_get_feedback_output(GSState* gs, float* scale) { return reinterpret_cast<GSTexture*>(gs_hw_get_feedback_output(HW(gs)->AsC(), scale)); }
static bool       hw_get_vr_depth(GSState* gs, GSTexture* color, GSTexture** depth, bool* encoded, float* z_scale) { return HW(gs)->GetVRDepth(color, depth, encoded, z_scale); }
#undef HW

static const struct gs_state_ops s_hw_ops = {
	hw_free,
	hw_destroy,
	hw_reset,
	hw_update_settings,
	hw_update_render_fixes,
	hw_vsync,
	hw_draw,
	hw_move,
	hw_purge_texture_cache,
	hw_readback_texture_cache,
	hw_invalidate_video_mem,
	hw_invalidate_local_mem,
	hw_can_upscale,
	hw_get_upscale_multiplier,
	hw_get_texture_scale_factor,
	hw_lookup_palette_source,
	hw_get_output,
	hw_get_feedback_output,
	hw_get_vr_depth,
	hw_mem_restored,
	hw_snapshot_targets,
	hw_can_draw_runs
};

extern "C" struct gs_state* gs_renderer_hw_create(void)
{
	return new GSRendererHW();
}

extern "C" void gs_renderer_hw_release_device(void)
{
	g_texture_cache->ReleaseDevice();
}

/* C reaches GSRendererHW as gs_renderer_hw: the state, then its own */
static_assert(sizeof(GSState) == sizeof(gs_state), "GSState adds no members");
static_assert(sizeof(GSRendererHW) == sizeof(gs_renderer_hw), "GSRendererHW adds no members");

GSRendererHW::GSRendererHW()
	: GSRenderer()
	, gs_hw_state()
{
	assert(static_cast<gs_hw_state*>(this) == &AsC()->hw);
	m_ops = &s_hw_ops;
	m_last_channel_shuffle_pgs = GSVector2i(64, 32);
	m_runs_n_gs = 3;
	m_runs_rt_scale = 1.0f;
	m_rr5_native_depth_draw = ~u64(0);
	gs_renderer_hw_cpu_init(AsC());
	/* A batch's runs: room for the most indices and primitives a draw has
	 * (the state's index buffer), made now rather than during play; a
	 * batch goes without what could not be made. */
	m_runs_index = static_cast<u16*>(malloc(sizeof(u16) * RUNS_MAX_INDICES));
	m_runs_index_cap = m_runs_index ? RUNS_MAX_INDICES : 0;
	m_runs_groups = static_cast<u32*>(malloc(sizeof(u32) * RUNS_MAX_INDICES));
	m_runs_groups_cap = m_runs_groups ? RUNS_MAX_INDICES : 0;

	memset(m_vr_pairs, 0, sizeof(m_vr_pairs));
	memset(&m_vr_snapshot, 0, sizeof(m_vr_snapshot));
	memset(m_vr_frame_buffers, 0, sizeof(m_vr_frame_buffers));
	m_vr_output_tex[0]   = NULL;
	m_vr_output_tex[1]   = NULL;
	m_vr_output_scale[0] = 0.0f;
	m_vr_output_scale[1] = 0.0f;
	m_vr_output_bp[0]    = 0;
	m_vr_output_bp[1]    = 0;
	m_vr_snapshot_scale  = 0.0f;
	m_vr_age             = 0;
	m_vr_frame           = 0;
	m_mipmap = (GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED);
	SetTCOffset();
	/* The same test CanUseTexIsFB starts with. */
	m_pixel_feedback_ok = g_gs_device && g_gs_device->Features().texture_barrier &&
		GSConfig.AccurateBlendingUnit != GS_BLEND_MINIMUM;

	g_texture_cache = new GSTextureCache(this);

	// Hope nothing requires too many draw calls.

	memset(&m_conf, 0, sizeof(m_conf));

	ResetStates();
}

GSRendererHW::~GSRendererHW()
{
	free(m_runs_index);
	m_runs_index = nullptr;
	free(m_runs_groups);
	m_runs_groups = nullptr;
	m_runs_index_cap = 0;
	m_runs_groups_cap = 0;
	gs_renderer_hw_sw_release(AsC());
	delete g_texture_cache;
	g_texture_cache = nullptr;
	/* Its maps' nodes are all back now: the slabs can go. */
	gs_node_pools_release();
}


/* --- the C API the game's fixes call (GSRendererHWState.h) --- */

static GSRendererHW* HWOfC(gs_renderer_hw* r)
{
	return static_cast<GSRendererHW*>(reinterpret_cast<GSState*>(&r->gs));
}

