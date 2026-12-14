// SPDX-FileCopyrightText: 2002-2023 PCSX2 Dev Team
// SPDX-License-Identifier: LGPL-3.0+

#include "common/Pcsx2Defs.h"
#include <memalign.h>
#include <limits.h>
#include <math.h>
#include <string.h>
#include <inttypes.h>
#ifdef __APPLE__
#include <stdlib.h>
#else
#include <malloc.h>
#endif

#include "common/Align.h"
#include "GS/Renderers/Common/GSKeyHash.h"
#include "common/MathUtils.h"

#include "GSTextureCache.h"
#include "GS/GSAlphaRange.h"
#include "GSSurfaceSearch.h"
#include "../Common/GSScratch.h"
#include "GSTargetBudget.h"
#include "GSObjectPool.h"
#include "GSRendererHW.h"

#include "../../GSState.h"
#include "../../GSUtil.h"
#include <encodings/xxh3.h>
#include <new>

GSTextureCache* g_texture_cache = nullptr;

/* (the C makes and destroys sources and targets as their C structs) */
static_assert(sizeof(GSTextureCache::Source) == sizeof(gs_tc_source), "a source is its C struct");
static_assert(sizeof(GSTextureCache::Target) == sizeof(gs_tc_target), "a target is its C struct");
static_assert(GS_TC_PALETTE_POOL_SIZE > GSTextureCache::SOURCE_POOL_SIZE + 1,
	"a palette no source holds is always there to make room");

/* --- the renderer, for the C (GSTCCache.h) --- */

/* (the host's context is the renderer) */
static GSRendererHW* R(void* ctx)
{
	return static_cast<GSRendererHW*>(ctx);
}

void* GSTextureCache::HostGpuClut(void* ctx)
{
	return R(ctx)->m_mem.m_clut.GetGPUTexture();
}

float GSTextureCache::HostUpscale(void* ctx)
{
	return R(ctx)->GetUpscaleMultiplier();
}

bool GSTextureCache::HostFrameOrZ(void* ctx, u32 tbp)
{
	return R(ctx)->IsTBPFrameOrZ(tbp);
}

u32 GSTextureCache::HostFrameBlock(void* ctx)
{
	return gs_frame_block_for_memory(&R(ctx)->GetCachedCtx()->FRAME, R(ctx)->m_mem.m_vm_bytes);
}

u32 GSTextureCache::HostZbufBlock(void* ctx)
{
	return gs_zbuf_block_for_memory(&R(ctx)->GetCachedCtx()->ZBUF, R(ctx)->m_mem.m_vm_bytes);
}

u32 GSTextureCache::HostFrameMask(void* ctx)
{
	return R(ctx)->GetCachedCtx()->FRAME.FBMSK;
}

bool GSTextureCache::HostFrameShares(void* ctx, u32 tbp)
{
	return R(ctx)->IsTBPFrameOrZ(tbp, true) && R(ctx)->ChannelsSharedTEX0FRAME();
}

bool GSTextureCache::HostChannelShuffle(void* ctx, gs_tc_target* t)
{
	return R(ctx)->TestChannelShuffle(static_cast<Target*>(t));
}

void GSTextureCache::HostDrawQuery(void* ctx, gs_draw_query* q)
{
	*q = R(ctx)->DrawQuery();
}

void GSTextureCache::HostOffsetDraw(void* ctx, s32 fbp_offset, s32 zbp_offset, s32 x, s32 y)
{
	R(ctx)->OffsetDraw(fbp_offset, zbp_offset, x, y);
}

void GSTextureCache::HostShuffleDraw(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg)
{
	Target* const tgt = static_cast<Target*>(t);
	GSHWDrawConfig& config = R(ctx)->BeginHLEHardwareDraw(tgt->m_texture, nullptr, tgt->m_scale,
		tgt->m_texture, tgt->m_scale, GSVector4i(bbox[0], bbox[1], bbox[2], bbox[3]));
	config.colormask.wrgba = (write_rg ? (1 | 2) : (4 | 8));
	config.ps.process_ba = read_ba ? 1 : 0;
	config.ps.process_rg = !read_ba ? 1 : 0;
	config.ps.process_ba = !write_rg ? 2 : 0;
	config.ps.process_rg = write_rg ? 2 : 0;
	config.ps.shuffle_across = true;
	config.ps.write_rg = write_rg;
	config.ps.shuffle = true;
	R(ctx)->EndHLEHardwareDraw(false);
}

GSTextureCache::GSTextureCache(GSRendererHW* renderer)
{
	gs_tc_host h;
	h.ctx = renderer;
	h.mem = &renderer->m_mem;
	h.clut = renderer->m_mem.m_clut;
	h.transfers = &renderer->m_draw_transfers;
	h.gpu_clut = HostGpuClut;
	h.upscale = HostUpscale;
	h.frame_or_z = HostFrameOrZ;
	h.frame_block = HostFrameBlock;
	h.zbuf_block = HostZbufBlock;
	h.frame_fbmsk = HostFrameMask;
	h.frame_shares_texture = HostFrameShares;
	h.channel_shuffle = HostChannelShuffle;
	h.draw_query = HostDrawQuery;
	h.offset_draw = HostOffsetDraw;
	h.shuffle_draw = HostShuffleDraw;
	gs_tc_init(this, &h);
}

GSTextureCache::~GSTextureCache()
{
	gs_tc_free(this);
}

/* For the device's allocation failure message: who is holding the video
 * memory it could not get. Its own pool it knows; this is the rest. */
const char* GSTextureCacheMemoryUsage(void)
{
	static char buf[192];
	if (!g_texture_cache)
		return "no texture cache";
	snprintf(buf, sizeof(buf),
		"%llu MB targets (budget %llu), %llu MB sources, %llu MB hashed",
		(unsigned long long)(g_texture_cache->GetTargetMemoryUsage() >> 20),
		(unsigned long long)(gs_tc_target_budget() >> 20),
		(unsigned long long)(g_texture_cache->GetSourceMemoryUsage() >> 20),
		(unsigned long long)(g_texture_cache->GetHashCacheMemoryUsage() >> 20));
	return buf;
}
