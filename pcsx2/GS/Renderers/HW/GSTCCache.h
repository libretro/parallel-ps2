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

/* The texture cache itself: its state, made and freed, the views of it
 * each part takes (the envs), and what is done to it as a whole -
 * emptied, read back, aged, a target and its sources dropped. The
 * renderer is reached through the host's calls. C89. */

#ifndef GS_TC_CACHE_H
#define GS_TC_CACHE_H

#include "GSTCSurface.h"
#include "GSTCHashCache.h"
#include "GSTCPaletteMap.h"
#include "GSTCMoveRemap.h"
#include "GSTCSourceMap.h"
#include "GSTCDrop.h"
#include "GSTCReadback.h"
#include "GSTCTargetLife.h"
#include "GSTCTargetUpdate.h"
#include "GSTCMove.h"
#include "GSTCCreate.h"
#include "GSTCLookup.h"
#include "GSTCInvalidate.h"
#include "GSTCSources.h"
#include "../Common/GSArray.h"
#include "../Common/GSFastList.h"
#include "../Common/GSFlatMap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Targets: a live set of up to 128 and a copy of it in each of the two
 * snapshots a savestate keeps. Sources: a frame uses a few dozen, and
 * ends with no more than GS_TC_SOURCE_KEEP; a draw finding none left
 * goes without. */
#define GS_TC_TARGET_POOL_SIZE (128 * 3)
#define GS_TC_SOURCE_POOL_SIZE 384
#define GS_TC_SOURCE_KEEP (GS_TC_SOURCE_POOL_SIZE / 2)
#define GS_TC_TARGET_SNAPSHOTS 2
/* (the target memory a live set and a copy of it can take) */
#define GS_TC_TARGET_LIVE_SETS 2

/* The renderer, as the cache needs it */
typedef struct gs_tc_host
{
	void* ctx;
	gs_local_memory* mem;
	const u32* clut;
	gs_array_t* transfers; /* the draws' gs_upload_queue, the newest last */
	/* The GPU's CLUT texture, or NULL; the scale targets are made at */
	void* (*gpu_clut)(void* ctx);
	float (*upscale)(void* ctx);
	/* The draw: its frame and depth buffer, whether a TBP is either (or
	 * the frame, sharing channels with the texture), whether it shuffles
	 * t's channels, its query, moved by pages and pixels */
	bool (*frame_or_z)(void* ctx, u32 tbp);
	u32 (*frame_block)(void* ctx);
	u32 (*zbuf_block)(void* ctx);
	u32 (*frame_fbmsk)(void* ctx);
	bool (*frame_shares_texture)(void* ctx, u32 tbp);
	bool (*channel_shuffle)(void* ctx, gs_tc_target* t);
	void (*draw_query)(void* ctx, struct gs_draw_query* q);
	void (*offset_draw)(void* ctx, s32 fbp_offset, s32 zbp_offset, s32 x, s32 y);
	/* A channel shuffle drawn on t within bbox */
	void (*shuffle_draw)(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg);
} gs_tc_host;

typedef struct gs_tc
{
	gs_tc_host host;
	gs_tc_palette_map palette_map;
	gs_tc_source_map src;
	u64 source_memory;
	gs_tc_hash_cache hash;
	gs_fast_list dst[2];   /* gs_tc_target*: render targets, depth buffers */
	gs_fast_list* lists[2]; /* the two, for the walks that take both */
	gs_fast_list heights;  /* gs_tc_target_height */
	gs_tc_snapshots snap;
	u64 target_memory;
	u64 budget_warned_mb;
	gs_tc_move_state move_state;
	gs_tc_move_remaps move_remaps;
	gs_flat_map_t offsets; /* surface offsets found */
	gs_tc_readback rb;
	gs_tc_drop drop;
	gs_tc_read_batch drop_reads;
	gs_tc_park park;
	gs_tc_source* temporary; /* the draw's source kept out of the map */
	u8* scratch;             /* GS_TC_SCRATCH_SIZE bytes, vector aligned */
	/* the views of it, made on asking */
	gs_tc_life_env life_env;
	gs_tc_move_env move_env;
	gs_tc_create_env create_env;
	gs_tc_lookup_env lookup_env;
	gs_tc_invalidate_env invalidate_env;
	gs_tc_sources_env sources_env;
	gs_tc_hash_read sources_rd;
	gs_tc_drop_env drop_env;
} gs_tc;

/* The cache the core draws with, for what has no cache to hand */
extern gs_tc* g_tc;

/* tc made, all of it (pools, maps, scratch) now for none of it later;
 * g_tc it. Freed: emptied, all of it given back. */
void gs_tc_init(gs_tc* tc, const gs_tc_host* host);
void gs_tc_free(gs_tc* tc);

/* A target brought up to date from local memory (the global cache's) */
void gs_tc_target_update(gs_tc_target* t, bool cannot_scale);
/* The palette texture for the CLUT (the global cache's palette map) */
GS_TC_TEX* gs_tc_lookup_palette_object(const u32* clut, u16 pal, bool need_gs_texture);

/* The views of the cache each part takes, as the settings are now */
const gs_tc_life_env* gs_tc_life_env_of(gs_tc* tc);
const gs_tc_move_env* gs_tc_move_env_of(gs_tc* tc);
const gs_tc_create_env* gs_tc_create_env_of(gs_tc* tc);
const gs_tc_lookup_env* gs_tc_lookup_env_of(gs_tc* tc);
const gs_tc_invalidate_env* gs_tc_invalidate_env_of(gs_tc* tc);
const gs_tc_sources_env* gs_tc_sources_env_of(gs_tc* tc);
const gs_tc_drop_env* gs_tc_drop_env_of(gs_tc* tc);
gs_tc_readback* gs_tc_rb_of(gs_tc* tc);
gs_tc_update_env gs_tc_update_env_of(gs_tc* tc);
/* What the hash cache reads textures with, for the draw q (NULL: one
 * level only) */
gs_tc_hash_read gs_tc_hash_read_of(gs_tc* tc, const struct gs_draw_query* q);
/* The bytes of target memory the live sets may take */
u64 gs_tc_target_budget(void);

/* Emptied: the sources (with the palettes), the targets (with what is
 * remembered of them; the snapshots unless kept) and the hash cache, as
 * asked. The device going: all of it, the readbacks too. */
void gs_tc_remove_all(gs_tc* tc, bool sources, bool targets, bool hash_cache);
void gs_tc_release_device(gs_tc* tc);
/* Every target to local memory by the drop rule (the newest target's
 * page, channel by channel); the targets stay */
void gs_tc_readback_all(gs_tc* tc);
/* A frame on: sources, the hash cache, targets and heights aged, the
 * sources trimmed and the targets kept to the budget */
void gs_tc_inc_age(gs_tc* tc);
/* The render targets strictly inside rt at its width, and their sources,
 * gone (an FMV uploaded over the game's buffers) */
void gs_tc_drop_sub_targets(gs_tc* tc, const gs_tc_target* rt);
/* The draw's own source, gone */
void gs_tc_drop_temporary(gs_tc* tc);
/* Every source made from t (the temporary too), gone */
void gs_tc_drop_sources_of(gs_tc* tc, const gs_tc_target* t);
/* s on another texture (shared, the hash cache's or its own, counted) */
void gs_tc_replace_source_texture(gs_tc* tc, gs_tc_source* s, GS_TC_TEX* tex, float scale, int w, int h, gs_tc_hash_entry* hc,
	bool shared);
/* The render target with page BP as its own, at x, y in it (an older one
 * at BP of the same layout goes) */
gs_tc_target* gs_tc_page_owner(gs_tc* tc, u32 BP, u32 BW, u32 PSM, int* x, int* y, int page_in_draw);
/* What parked targets drew over bp, bw, psm, r, to local memory */
void gs_tc_flush_parked_rect(gs_tc* tc, u32 bp, u32 bw, u32 psm, const int r[4]);
/* Local memory under bp, bw, psm, r brought up to date from the targets
 * over it, before it is read */
void gs_tc_sync_local_mem(gs_tc* tc, u32 bp, u32 bw, u32 psm, const int r[4], bool full_flush);
/* t's slot given back, its texture and memory with it */
void gs_tc_target_destroy(gs_tc_target* t);
/* A target looked up, made where none is (a move's) */
gs_tc_target* gs_tc_target_for(gs_tc* tc, GIFRegTEX0 TEX0, const int size[2], float scale, int type, const gs_tc_target* keep);

#ifdef __cplusplus
}
#endif

#endif
