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

/* The hardware renderer's texture cache made and freed, and the renderer as
 * the cache's host (gs_tc_host): what the cache asks of the draw in hand. */

#include "common/Pcsx2Defs.h"
#include <stdio.h>
#include <stdlib.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "../Common/GSHWDrawConfig.h"
#include "../Common/GSTexturePool.h"
#include "../../GSDrawQuery.h"

/* (the host's context is the renderer) */
static gs_renderer_hw* tch_r(void* ctx) { return (gs_renderer_hw*)ctx; }

static void* tch_gpu_clut(void* ctx) { return GS_STATE_CLUT(&tch_r(ctx)->gs)->gpu_current; }

static float tch_upscale(void* ctx)
{
	(void)ctx;
	return GSConfig.UpscaleMultiplier;
}

static bool tch_frame_or_z(void* ctx, u32 tbp) { return gs_hw_is_tbp_frame_or_z(tch_r(ctx), tbp, false); }

static u32 tch_frame_block(void* ctx)
{
	gs_renderer_hw* const r = tch_r(ctx);
	return gs_frame_block_for_memory(&r->hw.m_cached_ctx.FRAME, r->gs.m_mem.lm.m_vm_bytes);
}

static u32 tch_zbuf_block(void* ctx)
{
	gs_renderer_hw* const r = tch_r(ctx);
	return gs_zbuf_block_for_memory(&r->hw.m_cached_ctx.ZBUF, r->gs.m_mem.lm.m_vm_bytes);
}

static u32 tch_frame_fbmsk(void* ctx) { return tch_r(ctx)->hw.m_cached_ctx.FRAME.FBMSK; }

static bool tch_frame_shares(void* ctx, u32 tbp)
{
	gs_renderer_hw* const r = tch_r(ctx);
	return gs_hw_is_tbp_frame_or_z(r, tbp, true) && gs_hw_channels_shared_tex0_frame(r);
}

static bool tch_channel_shuffle(void* ctx, gs_tc_target* t) { return gs_hw_test_channel_shuffle(tch_r(ctx), t); }

static void tch_draw_query(void* ctx, gs_draw_query* q) { *q = gs_state_draw_query(&tch_r(ctx)->gs); }

static void tch_offset_draw(void* ctx, s32 fbp_offset, s32 zbp_offset, s32 x, s32 y)
{
	gs_hw_offset_draw(tch_r(ctx), fbp_offset, zbp_offset, x, y);
}

/* Two channels of t moved across to the other two, on the GPU, as one
 * HLE draw over bbox */
static void tch_shuffle_draw(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg)
{
	gs_renderer_hw* const r = tch_r(ctx);
	gs_hw_draw_config* const config =
		gs_renderer_hw_begin_hle_draw(r, t->m_texture, NULL, t->m_scale, t->m_texture, t->m_scale, bbox);
	config->colormask.wrgba   = write_rg ? (1 | 2) : (4 | 8);
	config->ps.process_ba     = !write_rg ? 2 : 0;
	config->ps.process_rg     = write_rg ? 2 : 0;
	config->ps.shuffle_across = 1;
	config->ps.write_rg       = write_rg;
	config->ps.shuffle        = 1;
	(void)read_ba; /* (what is read follows from what is written) */
	gs_renderer_hw_end_hle_draw(r, false);
}

gs_tc* gs_tc_create(gs_renderer_hw* r)
{
	gs_tc* const tc = (gs_tc*)malloc(sizeof(gs_tc));
	gs_tc_host h;

	if (!tc)
		return NULL;
	h.ctx                  = r;
	h.mem                  = &r->gs.m_mem.lm;
	h.clut                 = GS_STATE_CLUT(&r->gs)->buff32;
	h.transfers            = &r->gs.m_draw_transfers;
	h.gpu_clut             = tch_gpu_clut;
	h.upscale              = tch_upscale;
	h.frame_or_z           = tch_frame_or_z;
	h.frame_block          = tch_frame_block;
	h.zbuf_block           = tch_zbuf_block;
	h.frame_fbmsk          = tch_frame_fbmsk;
	h.frame_shares_texture = tch_frame_shares;
	h.channel_shuffle      = tch_channel_shuffle;
	h.draw_query           = tch_draw_query;
	h.offset_draw          = tch_offset_draw;
	h.shuffle_draw         = tch_shuffle_draw;
	gs_tc_init(tc, &h);
	return tc;
}

void gs_tc_destroy(gs_tc* tc)
{
	if (!tc)
		return;
	gs_tc_free(tc);
	free(tc);
}

/* For the device's allocation failure message: who is holding the video
 * memory it could not get. Its own pool it knows; this is the rest. */
const char* gs_tc_memory_usage(void)
{
	/* (55 characters and four numbers of at most 10 digits (MB, in an unsigned long): it fits) */
	static char buf[192];
	if (!g_tc)
		return "no texture cache";
	sprintf(buf, "%lu MB targets (budget %lu), %lu MB sources, %lu MB hashed",
		(unsigned long)(g_tc->target_memory >> 20), (unsigned long)(gs_tc_target_budget() >> 20),
		(unsigned long)(g_tc->source_memory >> 20), (unsigned long)(g_tc->hash.memory_usage >> 20));
	return buf;
}
