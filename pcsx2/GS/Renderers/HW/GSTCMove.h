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

/* Local-memory moves (the GS's host-local-host transfers) done on the
 * targets holding them instead: a copy between targets, a page-aligned
 * one by pages, Final Fantasy XII's red-green to blue-alpha shuffle, and
 * a move between formats as a remap (GSTCMoveRemap.h). Each answers
 * whether it was done; when not, the move goes through local memory.
 * C89. */

#ifndef GS_TC_MOVE_H
#define GS_TC_MOVE_H

#include "GSTCSurface.h"
#include "GSTCMoveRemap.h"
#include "../Common/GSFastList.h"
#include "../Common/GSFlatMap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A run of strips one move after another: where the next is expected
 * and the targets the first was between, -1 for none */
typedef struct gs_tc_move_state
{
	int expected_src_bp;
	int remembered_src_bp;
	int expected_dst_bp;
	int remembered_dst_bp;
} gs_tc_move_state;
void gs_tc_move_state_reset(gs_tc_move_state* s);

/* What a move takes from the cache */
typedef struct gs_tc_move_env
{
	void* ctx;
	gs_fast_list* lists[2];       /* the targets, colour and depth */
	gs_fast_list* heights;        /* the heights remembered */
	gs_flat_map_t* offsets;       /* the surface offsets found */
	gs_tc_move_remaps* remaps;
	gs_tc_move_state* state;
	/* the device copies no part of a depth texture, nor within one */
	bool no_partial_copy;
	/* t's dirty rects into it (all, or those meeting rc) */
	void (*update)(void* ctx, gs_tc_target* t);
	void (*update_if_dirty)(void* ctx, gs_tc_target* t, const int rc[4]);
	/* A target at TEX0 of size, looked up past keep or made; NULL on none */
	gs_tc_target* (*target_for)(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale, int type,
		const gs_tc_target* keep);
	/* The sources over r of the buffer at bp, bw, psm are stale */
	void (*invalidate)(void* ctx, u32 bp, u32 bw, u32 psm, const int r[4]);
	/* t's red-green read and written to blue-alpha over bbox, or the
	 * other way, by the renderer */
	void (*shuffle_draw)(void* ctx, gs_tc_target* t, const int bbox[4], bool read_ba, bool write_rg);
} gs_tc_move_env;

bool gs_tc_move(const gs_tc_move_env* e, u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM,
	int dx, int dy, int w, int h);
/* A move between word targets, element by element (MoveTexelsConstants) */
bool gs_tc_move_in_targets(const gs_tc_move_env* e, u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW,
	u32 DPSM, int dx, int dy, int w, int h);
bool gs_tc_shuffle_move(const gs_tc_move_env* e, u32 BP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h);
bool gs_tc_page_move(const gs_tc_move_env* e, u32 SBP, u32 DBP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy,
	int w, int h);

#ifdef __cplusplus
}
#endif

#endif
