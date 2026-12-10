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

/* Targets read back to local memory: the rect copied off the GPU into a
 * download texture, converted on the way where the target's format
 * needs it, then written into local memory with only the bytes the
 * target holds; reads batched so the GPU is waited for once; and per
 * page of memory, the newest draw a read put there and whether a
 * savestate replaced it. C89. */

#ifndef GS_TC_READBACK_H
#define GS_TC_READBACK_H

#include "GSTCSurface.h"
#include "../Common/GSFastList.h"
#include "../../GSLocalMemory.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A copy recorded, to be written to local memory once it is done */
typedef struct gs_tc_pending_read
{
	struct gs_download_texture* dl;
	GIFRegTEX0 TEX0;
	u32 base_block; /* physical address; TEX0 retains its hardware width */
	int tr[4];  /* in the target */
	int drc[4]; /* in the download texture */
	u32 write_mask;
	int last_draw;
} gs_tc_pending_read;

/* The reads one invalidation takes: every copy recorded, then one wait
 * and the stores in the same order. A read retires its drawn area when
 * queued, as the loop deciding the next read needs to see it; a store
 * that fails puts the area back. */
#define GS_TC_READ_BATCH_MAX 8u
typedef struct gs_tc_read_batch
{
	gs_tc_pending_read pending[GS_TC_READ_BATCH_MAX];
	gs_tc_target* target[GS_TC_READ_BATCH_MAX];
	int drawn_before[GS_TC_READ_BATCH_MAX][4];
	u32 count;
	u32 shared_used;
} gs_tc_read_batch;

/* The cache's readback state */
typedef struct gs_tc_readback
{
	/* kept, a format each, growing to the targets read; and a batch's own,
	 * for the reads of a format after its first */
	struct gs_download_texture* dl_color;
	struct gs_download_texture* dl_u16;
	struct gs_download_texture* dl_u32;
	struct gs_download_texture* batch[GS_TC_READ_BATCH_MAX];
	/* Per channel and page of local memory, the last draw of the newest
	 * target pixels a read put there, or -1 */
	int page_read_draw[4][GS_MAX_PAGES];
	/* The pages a savestate put into local memory no target has taken */
	u32 restored[GS_MAX_PAGES / 32];
	/* Separate banks preserve the legacy row strides and borrowed views. */
	int upper_page_read_draw[4][GS_MAX_PAGES];
	u32 upper_restored[GS_MAX_PAGES / 32];
	/* set before each use */
	gs_local_memory* mem;
	int half_pixel_offset;
	bool partial; /* stores as a transfer writes, where they can be */
} gs_tc_readback;

void gs_tc_readback_init(gs_tc_readback* rb);
/* The download textures freed */
void gs_tc_readback_release(gs_tc_readback* rb);

/* *tex at least w by h of format, grown to the extent read from */
bool gs_tc_prepare_download(struct gs_download_texture** tex, u32 w, u32 h, unsigned format, u32 extent_w, u32 extent_h);
/* The copy of r of t (the channels given) recorded into out; with own
 * given, a kept texture used the first time in shared_used and own after
 * that, so a batch's copies do not share one. False: nothing to read */
bool gs_tc_read_queue(gs_tc_readback* rb, gs_tc_target* t, const int r[4], struct gs_download_texture** own, u32* shared_used,
	gs_tc_pending_read* out, u32 channels);
/* Waits for the copy and writes it to local memory */
bool gs_tc_read_store(gs_tc_readback* rb, const gs_tc_pending_read* p);
bool gs_tc_read(gs_tc_readback* rb, gs_tc_target* t, const int r[4]);
/* A source's texture read back whole into local memory (r clamped to it) */
void gs_tc_read_source(gs_tc_readback* rb, gs_tc_source* s, const int r[4]);
bool gs_tc_read_batch_queue(gs_tc_readback* rb, gs_tc_read_batch* b, gs_tc_target* t, const int r[4], u32 channels);
void gs_tc_read_batch_store(gs_tc_readback* rb, gs_tc_read_batch* b);

void gs_tc_page_reads_clear(gs_tc_readback* rb);
/* Every page r touches stamped with draw for the channels given */
void gs_tc_page_reads_stamp(gs_tc_readback* rb, const GIFRegTEX0* TEX0, const int r[4], int draw, u32 channels);
/* The pages set in changed restored from a savestate */
void gs_tc_pages_restored(gs_tc_readback* rb, const u32* changed);
void gs_tc_page_reads_stamp_at(gs_tc_readback* rb, const GIFRegTEX0* TEX0, u32 bp, const int r[4], int draw, u32 channels);
/* ... every page the targets of lists hold valid, as they go unread */
void gs_tc_pages_restored_targets(gs_tc_readback* rb, gs_fast_list* const lists[2]);
/* Whether a page of r at bp holds restored memory no target has taken;
 * the pages are the caller's from here */
bool gs_tc_take_restored_pages(gs_tc_readback* rb, u32 bp, u32 bw, u32 psm, const int r[4]);

#ifdef __cplusplus
}
#endif

#endif
