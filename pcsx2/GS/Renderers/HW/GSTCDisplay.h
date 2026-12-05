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

/* The texture cache's targets around scanout and the writes that drop
 * them: a sub-target seeded from the target enclosing it before a draw
 * and folded back into it for display, a display target grown to what
 * is read of it, whether the frame read was uploaded, and the targets a
 * write or a draw of the other kind leaves stale. C89. */

#ifndef GS_TC_DISPLAY_H
#define GS_TC_DISPLAY_H

#include "GSTCSurface.h"
#include "GSTCDrop.h"
#include "../Common/GSFastList.h"
#include "../Common/GSArray.h"

#ifdef __cplusplus
extern "C" {
#endif

/* t's dirty rects into it */
typedef void (*gs_tc_update_fn)(void* ctx, gs_tc_target* t);

/* Before a draw to rt, a page-row sub-view of a target in rts drawn to
 * more recently: the enclosing target's rows it aliases copied in */
void gs_tc_seed_sub_target(gs_fast_list* rts, gs_tc_target* rt, gs_tc_update_fn update, void* ctx);
/* At scanout of rt: the newer sub-targets inside it copied in */
void gs_tc_sync_sub_targets(gs_fast_list* rts, gs_tc_target* rt, gs_tc_update_fn update, void* ctx);

/* Whether a frame at TEX0, w x h, no target holds was uploaded by the EE
 * (transfers: the draws' gs_upload_queue, the newest last) and is worth
 * a target; the transfer exactly the frame is taken off the queue */
bool gs_tc_display_uploaded(gs_array_t* transfers, GIFRegTEX0 TEX0, int w, int h);

/* t grown to what a display at dispfb (its TBP0, TBW) real_w x real_h
 * reads of it, the new area dirty, the size remembered in heights */
void gs_tc_scale_target_for_display(gs_tc_target* t, u32 disp_tbp0, u32 disp_tbw, int real_w, int real_h, u64* memory,
	gs_fast_list* heights);

/* A write of write_psm over [start_bp, end_bp]: the targets inside it
 * lose the channels it writes, and go when none is left */
void gs_tc_invalidate_contained_targets(const gs_tc_drop_env* e, u32 start_bp, u32 end_bp, u32 write_psm);
/* A draw at bp of the other kind (write_psm, frame mask write_fbmsk):
 * the first target of type there, but keep (and, dirty_only, a clean
 * one), keeps the channels the draw leaves or goes */
void gs_tc_invalidate_type(const gs_tc_drop_env* e, int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only,
	const gs_tc_target* keep);

#ifdef __cplusplus
}
#endif

#endif
