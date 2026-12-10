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

/* Targets leaving the texture cache: what each drew since local memory
 * last had it, that is still its own, read back to local memory before
 * it is destroyed, a batch at a time; and targets parked, out of the
 * lists but keeping their textures until their pages are read, written
 * over or wanted. C89. */

#ifndef GS_TC_DROP_H
#define GS_TC_DROP_H

#include "GSTCSurface.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What dropping takes from the cache: its target lists, its readbacks
 * (reads: the batch they gather in, the cache's own) and how a target
 * is destroyed */
typedef struct gs_tc_drop_env
{
	void* ctx;
	gs_fast_list* lists[2];
	int (*page_read_draw)[GS_MAX_PAGES];
	int (*upper_page_read_draw)[GS_MAX_PAGES];
	bool download; /* readbacks on: what a dropped target drew is kept */
	void* reads;
	void (*read_init)(void* ctx, void* reads);
	void (*read_queue)(void* ctx, void* reads, gs_tc_target* t, const int r[4], u32 channels);
	void (*read_store)(void* ctx, void* reads);
	void (*destroy)(void* ctx, gs_tc_target* t);
	u64* memory; /* the targets' texture memory, counted */
} gs_tc_drop_env;

#define GS_TC_DROP_MAX 32u
typedef struct gs_tc_drop
{
	gs_tc_target* target[GS_TC_DROP_MAX];
	u32 count;
	/* Per channel and page of memory, the last draw of the newest dropped
	 * target whose pixels of that channel go there, or -1 */
	int page_draw[4][GS_MAX_PAGES];
	int upper_page_draw[4][GS_MAX_PAGES];
	bool upper_ready;
	bool busy;
} gs_tc_drop;

/* The batch, or NULL when one is open already (no drop starts another) */
gs_tc_drop* gs_tc_drop_begin(gs_tc_drop* d, const gs_tc_drop_env* env);
void gs_tc_drop_end(gs_tc_drop* d);
/* t's pages that go to local memory queued as reads, a read for each run
 * of pages keeping the same channels */
void gs_tc_drop_queue(gs_tc_drop* d, gs_tc_target* t, const gs_tc_drop_env* env);
/* ... and t destroyed with the batch */
void gs_tc_drop_target(gs_tc_drop* d, gs_tc_target* t, const gs_tc_drop_env* env);
/* The reads stored, the batch's targets destroyed */
void gs_tc_drop_flush(gs_tc_drop* d, const gs_tc_drop_env* env);

/* Every block dirty, in the channels of mask (a target's alpha alone made
 * invalid instead for 32-bit colour), or all it drew since matched */
bool gs_tc_full_rect_dirty_mask(gs_tc_target* t, u32 mask);
bool gs_tc_full_rect_dirty(gs_tc_target* t);

/* (parked targets are the pool's: as many as it holds) */
#define GS_TC_PARK_MAX 384u
typedef struct gs_tc_park
{
	gs_tc_target* target[GS_TC_PARK_MAX];
	u32 count;
} gs_tc_park;

/* t out of the lists, parked; with no room, its pages go now */
void gs_tc_park_target(gs_tc_park* p, gs_tc_drop* d, gs_tc_target* t, const gs_tc_drop_env* env);
/* The parked targets over [bp, end_bp] dropped */
void gs_tc_park_flush(gs_tc_park* p, gs_tc_drop* d, u32 bp, u32 end_bp, const gs_tc_drop_env* env);
/* A write over parked targets' pages: those pages are the write's, and a
 * target with nothing left that local memory lacks destroyed */
void gs_tc_park_retire(gs_tc_park* p, u32 bp, u32 bw, u32 psm, const int r[4], const gs_tc_drop_env* env);
void gs_tc_park_delete(gs_tc_park* p, const gs_tc_drop_env* env);

/* A frame on: each target a frame older; one unused past max_age goes when
 * every block of it is dirty, is parked when another overlaps it, and is
 * kept otherwise, aged back to 10 */
void gs_tc_age_targets(gs_tc_park* p, gs_tc_drop* d, int max_age, const gs_tc_drop_env* env);
/* Past budget, the parked targets go, then those GSTargetBudget.c picks
 * from what each holds; still past it, said once for each size the set
 * settles at (warned_mb) */
void gs_tc_enforce_budget(gs_tc_park* p, gs_tc_drop* d, u64 budget, u64* warned_mb, const gs_tc_drop_env* env);

#ifdef __cplusplus
}
#endif

#endif
