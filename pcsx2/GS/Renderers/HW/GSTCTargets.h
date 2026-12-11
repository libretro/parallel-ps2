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

/* Questions asked of the texture cache's targets: one target's pages, and
 * the two lists of them (colour, depth; gs_fast_lists of target pointers,
 * the most recently used first). C89. */

#ifndef GS_TC_TARGETS_H
#define GS_TC_TARGETS_H

#include "GSTCSurface.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif


/* The right edge a read at bw of psm reaches: one past a whole buffer
 * width counts as the width (a read's rect is exclusive and the texture
 * min/max adds one) */
int gs_tc_read_end_x(u32 bw, u32 psm, const int r[4]);

/* Whether every page r of the buffer at bp, bw in psm covers is a whole,
 * clean page of the target, the read's pages at the target's layout. */
bool gs_tc_pages_in_target(const gs_tc_target* t, u32 bp, u32 bw, u32 psm, const int r[4]);

/* r's pages at another buffer width (pgs: the page size), the rectangle
 * they cover there: zero for an empty r. */
void gs_tc_relayout_rect(int out[4], const int r[4], gs_int2 pgs, int old_tbw, int tbw);

/* A 32-bit target at bp, colour first; moved to the front of its list */
bool gs_tc_has_32bit_target(gs_fast_list* const lists[2], u32 bp);

/* The latest colour target with colour a depth write of r at zbp, bw in
 * zpsm lands on, if no depth target as recent holds the same memory */
gs_tc_target* gs_tc_find_colour_under_depth_write(gs_fast_list* const lists[2], u32 zbp, u32 bw, u32 zpsm,
	const int r[4]);

/* The colour target a draw at BP, BW in PSM is a page of, its pixel
 * offset out in x, y (page_in_draw: the draw's page, a draw within one
 * page; -1 for a wider one, laid out as the target). NULL when none, or
 * when another target is based at BP and is not an older one of the same
 * layout; such an older one is given out in *stale, for the caller to
 * drop. */
gs_tc_target* gs_tc_find_page_owner(gs_fast_list* rts, u32 BP, u32 BW, u32 PSM, int* x, int* y, int page_in_draw,
	u16* stale);

/* The channels (RGBA bits) of page px, py of t that dropping t would
 * write back: those t holds that are not dirty, not held by a later
 * target, and not later drawn or read there (page_draw, per channel and
 * page of memory: the latest dropped target's draw, updated for those
 * kept; page_read_draw: the latest read) */
u32 gs_tc_drop_keeps_page(gs_fast_list* const lists[2], const gs_tc_target* t, int px, int py,
	int (*page_draw)[GS_MAX_PAGES], int (*const page_read_draw)[GS_MAX_PAGES]);

/* The size each buffer's target has had, by its base, width and format:
 * a gs_fast_list of these, the most recently asked first */
typedef struct gs_tc_target_height
{
	u32 key; /* bp, fbw, psm: 14, 6 and 6 bits */
	s32 width;
	s32 height;
	u32 age; /* frames since last asked */
} gs_tc_target_height;

/* The size a target of the buffer should have: at least min_w x min_h,
 * grown to what it has had (and that grown to the minimum, can_expand),
 * the entry made young and moved to the front; a new one when unknown. */
void gs_tc_target_size(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand,
	int out[2]);
/* Whether the buffer has a size kept no older than max_age frames */
bool gs_tc_target_height_known(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, u32 max_age, bool move_front);
/* A frame on: entries max_age old go, the rest age */
/* Expanded-backing variants retain physical block bit fourteen. */
void gs_tc_target_size_at(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2]);
bool gs_tc_target_height_known_at(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, u32 max_age, bool move_front);
void gs_tc_target_heights_age(gs_fast_list* heights, u32 max_age);

/* A depth read back (normalised; clip_control: 32-bit, else 24) as the
 * colour a conversion writes: RGB5A1 from 16 bits, else the word */
u32 gs_tc_depth_to_colour(float d, bool rgb5a1, bool clip_control);

#ifdef __cplusplus
}
#endif

#endif
