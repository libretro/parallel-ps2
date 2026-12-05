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

/* Targets found in the texture cache's lists (a gs_tc_target* each, the
 * most recently used first; lists[0] the render targets, lists[1] the
 * depth buffers) by where they are and what they overlap. C89. */

#ifndef GS_TC_TARGET_FIND_H
#define GS_TC_TARGET_FIND_H

#include "GSTCSurface.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* At BP with width BW, reaching end_bp at least; made the front */
gs_tc_target* gs_tc_get_exact_target(gs_fast_list* l, u32 BP, u32 BW, u32 end_bp);
bool gs_tc_has_target_at(gs_fast_list* const lists[2], u32 BP, u32 BW);
/* Of PSM's kind, sharing bits with BP in PSM (a target's alpha its own
 * when it has valid alpha) */
gs_tc_target* gs_tc_target_with_shared_bits(gs_fast_list* const lists[2], u32 BP, u32 PSM);
gs_tc_target* gs_tc_find_depth_target(gs_fast_list* dss, u32 BP);
/* Another target whose blocks overlap target's, or the range's */
gs_tc_target* gs_tc_find_overlapping(gs_fast_list* const lists[2], const gs_tc_target* target);
gs_tc_target* gs_tc_find_overlapping_range(gs_fast_list* const lists[2], u32 BP, u32 end_bp);
/* Another of l at target's width, starting in it and ending by its end,
 * with bits compatible with psm */
gs_tc_target* gs_tc_find_target_overlap(gs_fast_list* l, const gs_tc_target* target, u32 psm);

#ifdef __cplusplus
}
#endif

#endif
