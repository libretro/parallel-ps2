/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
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

/* The hardware renderer's life between draws (GSRendererHW::SetTCOffset,
 * Destroy, PurgeTextureCache, ReadbackTextureCache, LookupPaletteSource,
 * Reset and UpdateSettings, as they were in C++): the settings it keeps,
 * the texture cache emptied or read back, a reset and a state load.
 * tests/gshwhle holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include <stdlib.h>
#include <string.h>
#include <memalign.h>

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCPaletteSource.h"
#include "GSTCReadback.h"
#include "GSTCTargetLife.h"
#include "GSObjectPool.h"
#include "../Common/GSRenderer.h"
#include "../Common/GSDeviceBase.h"
#include "../../../GS.h" /* GSSnapshotLoad, GSSnapshotKey */

void gs_hw_set_tc_offset(gs_renderer_hw* r)
{
	gs_hw_state* const h    = &r->hw;
	h->m_userhacks_tcoffset_x = pcsx2_max_i(GSConfig.UserHacks_TCOffsetX, 0) / -1000.0f;
	h->m_userhacks_tcoffset_y = pcsx2_max_i(GSConfig.UserHacks_TCOffsetY, 0) / -1000.0f;
	h->m_userhacks_tcoffset   = h->m_userhacks_tcoffset_x < 0.0f || h->m_userhacks_tcoffset_y < 0.0f;
}

void gs_hw_destroy(gs_renderer_hw* r)
{
	gs_hw_gpu24_release(r);
	gs_tc_remove_all(g_tc, true, true, true);
}

void gs_hw_purge_texture_cache(gs_renderer_hw* r, bool sources, bool targets, bool hash_cache)
{
	(void)r;
	gs_tc_remove_all(g_tc, sources, targets, hash_cache);
}

void gs_hw_readback_texture_cache(gs_renderer_hw* r)
{
	(void)r;
	gs_tc_readback_all(g_tc);
}

GS_TC_TEX* gs_hw_lookup_palette_source(gs_renderer_hw* r, u32 CBP, u32 CPSM, u32 CBW, gs_point* offset, float* scale,
	float* sample, const gs_point* size)
{
	int sz[2], off[2];
	gs_tc_target* t;
	(void)r;
	sz[0] = size->x;
	sz[1] = size->y;
	t = gs_tc_lookup_palette_target(&g_tc->dst[GS_TC_RENDER_TARGET], CBP, CPSM, CBW, sz, GSConfig.UserHacks_HalfPixelOffset,
		off, scale, sample);
	if (!t)
		return NULL;
	offset->x = off[0];
	offset->y = off[1];
	return t->m_texture;
}

void gs_hw_reset(gs_renderer_hw* r, bool hardware_reset)
{
	struct gs_state* const gs = &r->gs;

	r->hw.m_rr5_native_depth_draw = ~(u64)0;
	/* read back on a CSR reset; on a render swap and the rest, elsewhere */
	if (!hardware_reset)
		gs_tc_readback_all(g_tc);

	/* The hash cache stays: its entries are found by the bytes and
	 * registers that made them, so a reset or a state load cannot make
	 * one wrong. The sources dropped here give their references back.
	 * A load of a state this instance took gets the targets back as they
	 * were when it was taken; any other reset or load starts without. */
	r->hw.m_display_after_load = false;
	if (!(gs->m_state_loading && GSSnapshotLoad && gs_tc_snapshot_restore(gs_tc_life_env_of(g_tc), GSSnapshotKey)))
	{
		if (gs->m_state_loading)
			gs_tc_pages_restored_targets(&g_tc->rb, g_tc->lists);
		gs_tc_remove_all(g_tc, true, true, false);
		r->hw.m_display_after_load = gs->m_state_loading;
	}

	gs_state_reset_base(gs, hardware_reset);
}

void gs_hw_update_settings(gs_renderer_hw* r, const EmuGSOptions* old_config)
{
	struct gs_state* const gs = &r->gs;
	gs_state_update_settings_base(gs, old_config);
	gs->m_mipmap = (GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED);
	gs_hw_set_tc_offset(r);
	/* the same test CanUseTexIsFB starts with */
	gs->m_pixel_feedback_ok = g_gs_device_c && g_gs_device_c->m_features.texture_barrier
		&& GSConfig.AccurateBlendingUnit != GS_BLEND_MINIMUM;
}

/* --- the renderer made and freed, and its table ---------------------------
 * (GSState calls the renderer through its gs_state_ops; each entry is the
 * hardware renderer's own of that name) */

/* the most indices a draw has: the state's index buffer */
#define HWL_RUNS_MAX_INDICES (GS_STATE_VERTEX_CAPACITY * 6)

#define HWL_OF(gs) ((gs_renderer_hw*)(void*)(gs))

static void hwl_free(gs_state_self* gs)
{
	gs_renderer_hw* const r = HWL_OF(gs);
	free(r->hw.m_runs_index);
	free(r->hw.m_runs_groups);
	gs_hw_edges_destroy(r);
	gs_renderer_hw_sw_release(r);
	gs_tc_destroy(g_tc);
	/* (its maps' nodes are all back now: the slabs can go) */
	gs_node_pools_release();
	gs_state_deinit(&r->gs);
	gs_state_mem_deinit(&r->gs);
	memalign_free(r);
}
static void hwl_destroy(gs_state_self* gs) { gs_hw_destroy(HWL_OF(gs)); }
static void hwl_reset(gs_state_self* gs, bool hard) { gs_hw_reset(HWL_OF(gs), hard); }
static void hwl_update_settings(gs_state_self* gs, const EmuGSOptions* old_config)
{
	gs_hw_update_settings(HWL_OF(gs), old_config);
}
static void hwl_update_render_fixes(gs_state_self* gs) { gs_renderer_hw_update_render_fixes(HWL_OF(gs)); }
static void hwl_vsync(gs_state_self* gs, u32 field, bool registers_written, bool idle_frame)
{
	gs_hw_vsync(HWL_OF(gs), field, registers_written, idle_frame);
}
static void hwl_draw(gs_state_self* gs) { gs_hw_draw(HWL_OF(gs)); }
static void hwl_move(gs_state_self* gs) { gs_hw_move(HWL_OF(gs)); }
static void hwl_purge_texture_cache(gs_state_self* gs, bool sources, bool targets, bool hash_cache)
{
	gs_hw_purge_texture_cache(HWL_OF(gs), sources, targets, hash_cache);
}
static void hwl_readback_texture_cache(gs_state_self* gs) { gs_hw_readback_texture_cache(HWL_OF(gs)); }
static void hwl_invalidate_video_mem(gs_state_self* gs, const GIFRegBITBLTBUF* b, const GS_STATE_OPV4I* rc)
{
	gs_hw_invalidate_video_mem(HWL_OF(gs), b, (const int*)(const void*)rc);
}
static void hwl_invalidate_local_mem(gs_state_self* gs, const GIFRegBITBLTBUF* b, const GS_STATE_OPV4I* rc, bool clut)
{
	gs_hw_invalidate_local_mem(HWL_OF(gs), b, (const int*)(const void*)rc, clut);
}
static bool hwl_can_upscale(gs_state_self* gs)
{
	(void)gs;
	return gs_hw_can_upscale();
}
static float hwl_get_upscale_multiplier(gs_state_self* gs)
{
	(void)gs;
	return GSConfig.UpscaleMultiplier;
}
static float hwl_get_texture_scale_factor(gs_state_self* gs) { return gs_renderer_hw_texture_scale_factor(HWL_OF(gs)); }
static struct GSTexture* hwl_lookup_palette_source(gs_state_self* gs, u32 CBP, u32 CPSM, u32 CBW, struct GSVector2i* offset,
	float* scale, float* sample, const struct GSVector2i* size)
{
	return (struct GSTexture*)gs_hw_lookup_palette_source(HWL_OF(gs), CBP, CPSM, CBW, (gs_point*)(void*)offset, scale, sample,
		(const gs_point*)(const void*)size);
}
static struct GSTexture* hwl_get_output(gs_state_self* gs, int i, float* scale, int* y_offset)
{
	return (struct GSTexture*)gs_hw_get_output(HWL_OF(gs), i, scale, y_offset);
}
static struct GSTexture* hwl_get_feedback_output(gs_state_self* gs, float* scale)
{
	return (struct GSTexture*)gs_hw_get_feedback_output(HWL_OF(gs), scale);
}
static bool hwl_get_vr_depth(gs_state_self* gs, struct GSTexture* color, struct GSTexture** depth, bool* encoded, float* z_scale)
{
	return gs_hw_get_vr_depth(HWL_OF(gs), (gs_texture*)(void*)color, (gs_texture**)(void*)depth, encoded, z_scale);
}
static void hwl_mem_restored(gs_state_self* gs, const u32* changed)
{
	(void)gs;
	gs_tc_pages_restored(&g_tc->rb, changed);
}
static void hwl_snapshot_targets(gs_state_self* gs, u64 key)
{
	(void)gs;
	gs_tc_snapshot_take(gs_tc_life_env_of(g_tc), key);
}
static bool hwl_can_draw_runs(gs_state_self* gs) { return gs_hw_can_draw_runs(HWL_OF(gs)); }

static const struct gs_state_ops s_hw_ops = {
	hwl_free,
	hwl_destroy,
	hwl_reset,
	hwl_update_settings,
	hwl_update_render_fixes,
	hwl_vsync,
	hwl_draw,
	hwl_move,
	hwl_purge_texture_cache,
	hwl_readback_texture_cache,
	hwl_invalidate_video_mem,
	hwl_invalidate_local_mem,
	hwl_can_upscale,
	hwl_get_upscale_multiplier,
	hwl_get_texture_scale_factor,
	hwl_lookup_palette_source,
	hwl_get_output,
	hwl_get_feedback_output,
	hwl_get_vr_depth,
	hwl_mem_restored,
	hwl_snapshot_targets,
	hwl_can_draw_runs
};

struct gs_state* gs_renderer_hw_create(void)
{
	gs_renderer_hw* const r = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	gs_hw_state* h;

	if (!r)
		return NULL;
	/* (the renderer's own all zero: the VR pairs, the outputs, the draw
	 * config among them) */
	memset(r, 0, sizeof(*r));
	h = &r->hw;
	gs_state_mem_init(&r->gs);
	gs_state_init(&r->gs);

	r->gs.m_ops                       = &s_hw_ops;
	h->m_last_channel_shuffle_pgs.x   = 64;
	h->m_last_channel_shuffle_pgs.y   = 32;
	h->m_runs_n_gs                    = 3;
	h->m_runs_rt_scale                = 1.0f;
	h->m_rr5_native_depth_draw        = ~(u64)0;
	gs_renderer_hw_cpu_init(r);
	/* a batch's runs: room for the most indices and primitives a draw has,
	 * made now rather than during play; a batch goes without what could
	 * not be made */
	h->m_runs_index      = (u16*)malloc(sizeof(u16) * HWL_RUNS_MAX_INDICES);
	h->m_runs_index_cap  = h->m_runs_index ? HWL_RUNS_MAX_INDICES : 0;
	h->m_runs_groups     = (u32*)malloc(sizeof(u32) * HWL_RUNS_MAX_INDICES);
	h->m_runs_groups_cap = h->m_runs_groups ? HWL_RUNS_MAX_INDICES : 0;
	gs_hw_edges_create(r);
	r->gs.m_mipmap       = (GSConfig.HWMipmapMode >= GS_MIPMAP_ENABLED);
	gs_hw_set_tc_offset(r);
	/* the same test CanUseTexIsFB starts with */
	r->gs.m_pixel_feedback_ok = g_gs_device_c && g_gs_device_c->m_features.texture_barrier
		&& GSConfig.AccurateBlendingUnit != GS_BLEND_MINIMUM;

	gs_tc_create(r);
	gs_hw_reset_states(r);
	return &r->gs;
}

void gs_renderer_hw_release_device(void) { gs_tc_release_device(g_tc); }
