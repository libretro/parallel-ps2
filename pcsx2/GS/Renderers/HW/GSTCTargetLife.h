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

/* The texture cache's targets as objects: made in a pool slot with their
 * texture, destroyed with it, copied for a snapshot of the cache, and the
 * snapshots kept, discarded and restored. C89. */

#ifndef GS_TC_TARGET_LIFE_H
#define GS_TC_TARGET_LIFE_H

#include "GSTCSurface.h"
#include "GSTCDrop.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The targets' pool, of size-byte slots (the C++ object's size), made
 * once */
void gs_tc_target_pool_init(size_t size, unsigned count);
void* gs_tc_target_pool_take(void);
void gs_tc_target_pool_give(void* slot);

/* A target made in slot: what a value-made one holds, then these */
void gs_tc_target_construct(gs_tc_target* t, GIFRegTEX0 TEX0, int type, int w, int h, float scale, GS_TC_TEX* tex, bool upscaling);
/* What destroying one gives back besides its slot: its texture, out of
 * memory's count */
void gs_tc_target_release(gs_tc_target* t, u64* memory);

/* The cache's snapshots of its targets (a gs_tc_target* each in its
 * lists, as the cache's own) */
#define GS_TC_SNAPSHOTS 2
typedef struct gs_tc_snapshots
{
	gs_fast_list lists[GS_TC_SNAPSHOTS][2];
	u64 key[GS_TC_SNAPSHOTS];
	bool used[GS_TC_SNAPSHOTS];
	u32 next;
	bool keep; /* the cache's emptying leaves them */
} gs_tc_snapshots;
void gs_tc_snapshots_init(gs_tc_snapshots* s, gs_fast_list_heap* heap);
void gs_tc_snapshots_free(gs_tc_snapshots* s);

/* What making and keeping targets takes from the cache */
typedef struct gs_tc_life_env
{
	const gs_tc_drop_env* drop_env; /* lists, memory, destruction */
	gs_tc_drop* drop;
	gs_tc_park* park;
	gs_tc_snapshots* snap;
	float upscale;
	void (*remove_all)(void* ctx); /* sources and targets, the hash cache kept */
} gs_tc_life_env;

/* A target's slot, or NULL with none left: the snapshots' targets go,
 * then the parked ones, unless it is for a snapshot */
void* gs_tc_target_slot(const gs_tc_life_env* e, bool for_snapshot);
/* A new target at the front of its list, its texture made and counted */
gs_tc_target* gs_tc_target_create(const gs_tc_life_env* e, GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear);
/* Physical creation validates the independent base before taking a slot. */
gs_tc_target* gs_tc_target_create_at(const gs_tc_life_env* e, GIFRegTEX0 TEX0, int w, int h, float scale, int type,
	bool clear, u32 bp, u32 bytes);
/* t copied for a snapshot, its texture too, uncounted; NULL on none */
gs_tc_target* gs_tc_target_clone(const gs_tc_life_env* e, const gs_tc_target* t);

void gs_tc_snapshot_discard(const gs_tc_life_env* e, u32 slot);
/* Every target copied under key, in its lists' order, into the oldest
 * slot; a snapshot missing a target is none */
void gs_tc_snapshot_take(const gs_tc_life_env* e, u64 key);
/* The newest snapshot under key becomes the cache's targets, once */
bool gs_tc_snapshot_restore(const gs_tc_life_env* e, u64 key);

#ifdef __cplusplus
}
#endif

#endif
