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

/* Where a rectangle of one buffer lands in another over the same local
 * memory: by whole pages when the two lay their pages out alike enough
 * (gs_tc_can_translate, gs_tc_translate_rect_by_page), else by a search
 * of the other's blocks for the first and last of the rectangle (the
 * surface offset, remembered); and where a write leaves a target dirty.
 * Rectangles are left, top, right, bottom. C89. */

#ifndef GS_TC_TRANSLATE_H
#define GS_TC_TRANSLATE_H

#include "GSTCSurface.h"
#include "../Common/GSFlatMap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Whether r of the buffer at bp, bw in spsm maps page for page onto the
 * buffer at dbp, dbw in dpsm. */
bool gs_tc_can_translate(u32 bp, u32 bw, u32 spsm, const int r[4], u32 dbp, u32 dpsm, u32 dbw);

/* src_r of the buffer at sbp, sbw in spsm in the coordinates of the one
 * at tbp (ending at tebp), tbw in tpsm, by pages; zero when it does not
 * map to a rectangle (allowed, page rows rounded out, for an
 * invalidation). */
void gs_tc_translate_rect_by_page(int out[4], u32 tbp, u32 tebp, u32 tbw, u32 tpsm, u32 sbp, u32 spsm, u32 sbw,
	const int src_r[4], bool is_invalidation);

/* A buffer and a rectangle of it */
typedef struct gs_tc_area
{
	u32 psm;
	u32 bp;
	u32 bw;
	int rect[4];
} gs_tc_area;

typedef struct gs_tc_surface_offset
{
	bool is_valid;
	int b2a[4]; /* where A is in B's coordinates */
} gs_tc_surface_offset;

/* The searches' answers, by their two areas */
#define GS_TC_SURFACE_OFFSET_CACHE_MAX 4096
void gs_tc_surface_offset_cache_init(gs_flat_map_t* cache);

/* Where area A is in B's coordinates: valid when their blocks overlap
 * and A's first and last blocks are found in B (A starting before B:
 * B's start; ending after it: B's end). */
gs_tc_surface_offset gs_tc_surface_offset_find(gs_flat_map_t* cache, const gs_tc_area* a, const gs_tc_area* b);
/* ... where B is the target's valid area, and not valid either where
 * the target has dirty rectangles over what was found. */
gs_tc_surface_offset gs_tc_surface_offset_in_target(gs_flat_map_t* cache, u32 bp, u32 bw, u32 psm, const int r[4],
	const gs_tc_target* t);

/* Marks the target dirty where a write of src_r to the buffer at sbp,
 * sbw in spsm went: rectangles in the target's format and width, with
 * the channels written. */
void gs_tc_dirty_rect_by_page(u32 sbp, u32 spsm, u32 sbw, gs_tc_target* t, const int src_r[4]);

#ifdef __cplusplus
}
#endif

#endif
