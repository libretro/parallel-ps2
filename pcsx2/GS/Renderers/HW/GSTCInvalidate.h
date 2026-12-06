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

/* Local memory written and read, as the texture cache sees it: a write
 * drops the sources it changes (or the tiles of them) and marks the
 * targets under it dirty, those dirty all over going; a read takes back
 * what the targets drew over what it reads first. C89. */

#ifndef GS_TC_INVALIDATE_H
#define GS_TC_INVALIDATE_H

#include "GSTCSurface.h"
#include "GSTCSourceMap.h"
#include "GSTCDrop.h"
#include "GSTCReadback.h"
#include "../Common/GSFlatMap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the writes and reads take from the cache and the settings */
typedef struct gs_tc_invalidate_env
{
	gs_tc_source_map* src;
	gs_tc_source_destroy_fn src_destroy;
	const gs_tc_drop_env* drop_env; /* the targets and their destruction */
	gs_tc_park* park;
	gs_tc_readback* rb;
	gs_flat_map_t* offsets;
	int preloading;         /* GS_PRELOAD_*: what a source can preload */
	bool partial_off;       /* repeating sources dropped, not their tiles */
	bool downloads;         /* GPU downloads on */
	bool no_depth;          /* depth emulation off */
	void (*update)(void* ctx, gs_tc_target* t);
	void* ctx;
} gs_tc_invalidate_env;

/* A write of psm (frame mask fbmsk) over rect of the buffer at bp, bw.
 * target: a draw's, the targets left alone; keep, one the caller has
 * brought up to date. */
void gs_tc_invalidate_write(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int rect[4], bool target,
	const gs_tc_target* keep, u32 fbmsk);
/* A read of psm over r of the buffer at bp, bw: what the targets drew
 * there queued into b to be read back first. full_flush: a move within
 * the buffer. */
void gs_tc_invalidate_reads(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int r[4], bool full_flush,
	gs_tc_read_batch* b);

#ifdef __cplusplus
}
#endif

#endif
