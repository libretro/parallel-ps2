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

/* A target brought up to date from local memory: its dirty rects read
 * out, unswizzled into a texture and drawn into the target through the
 * shader its format takes, with the alpha range they bring. C89. */

#ifndef GS_TC_TARGET_UPDATE_H
#define GS_TC_TARGET_UPDATE_H

#include "GSTCSurface.h"
#include "../../GSLocalMemory.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the update takes from the rest of the core */
typedef struct gs_tc_update_env
{
	gs_local_memory* mem;
	u8* scratch;   /* GS_TC_SCRATCH_SIZE bytes, vector aligned: a rect read out */
	bool no_depth; /* depth emulation off: a depth target's dirt dropped */
	bool partial;  /* rects apart go up one by one when that is less */
} gs_tc_update_env;

void gs_tc_target_update_init(void);
void gs_tc_target_update_free(void);

void gs_tc_target_update_dirty(gs_tc_target* t, bool cannot_scale, const gs_tc_update_env* env);
/* ... only when a dirty rect meets rc */
void gs_tc_target_update_if_dirty_intersects(gs_tc_target* t, const int rc[4], const gs_tc_update_env* env);

/* The cache's own: parked targets' pixels in the range given to local memory */
void gs_tc_flush_parked(u32 bp, u32 end_bp);

#ifdef __cplusplus
}
#endif

#endif
