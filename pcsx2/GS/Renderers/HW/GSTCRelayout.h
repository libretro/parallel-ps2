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

/* The texture cache's targets reshaped: a texture grown or shrunk, a
 * target widened or grown to a rect, its pages laid out at another buffer
 * width, and the pages one target takes from another. What they share
 * with the cache, its target memory count and remembered heights, is
 * bound once at its start. C89. */

#ifndef GS_TC_RELAYOUT_H
#define GS_TC_RELAYOUT_H

#include "GSTCSurface.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

void gs_tc_relayout_bind(u64* target_memory, gs_fast_list* heights);

/* The texture at a new unscaled size, what it held kept where both reach;
 * the old one recycled, or freed */
bool gs_tc_target_resize_texture_ex(gs_tc_target* t, int new_unscaled_width, int new_unscaled_height, bool recycle_old);
bool gs_tc_target_resize_texture(gs_tc_target* t, int new_unscaled_width, int new_unscaled_height);

/* A target valid over all of its texture grown to take in rect, the new
 * part dirty (rows of one, bilinear's reach, left alone) */
void gs_tc_resize_target(gs_tc_target* t, const int rect[4], u32 tbp, u32 psm, u32 tbw);

/* Wider, to new_width at most its buffer width; the new columns dirty */
bool gs_tc_widen_target(gs_tc_target* t, int new_width);

/* t's pages copied into dst where dst's width puts them (see the C) */
bool gs_tc_copy_target_pages_into(gs_tc_target* t, gs_tc_target* dst, const int draw_rect[4], bool keep_under_draw);

/* A 32-bit colour target's pages laid out at new_tbw, down to max_height
 * (0: all), taken from `from` through `shader` when given */
bool gs_tc_relayout_target_width(gs_tc_target* t, u32 new_tbw, int max_height, GS_TC_TEX* from, int shader);

/* Any target's pages laid out at tbw, keeping their addresses */
bool gs_tc_relayout_target(gs_tc_target* t, u32 tbw, bool keep_none, const int draw_rect[4]);

/* The cache's own: the sources made from t dropped */
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t);

#ifdef __cplusplus
}
#endif

#endif
