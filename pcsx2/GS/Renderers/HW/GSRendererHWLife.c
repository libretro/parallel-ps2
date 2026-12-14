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

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCPaletteSource.h"
#include "GSTCReadback.h"
#include "GSTCTargetLife.h"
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
	(void)r;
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
