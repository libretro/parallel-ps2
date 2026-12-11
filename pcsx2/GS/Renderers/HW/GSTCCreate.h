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

/* Targets made: the texture, what local memory holds over it marked
 * dirty (the EE's uploads since, or the whole of it), the targets it
 * overlaps given their pages and parked, its channels known valid; and
 * the display's target, found or made for an uploaded frame. C89. */

#ifndef GS_TC_CREATE_H
#define GS_TC_CREATE_H

#include "GSTCSurface.h"
#include "GSTCTargetLife.h"
#include "GSTCReadback.h"
#include "GSTCDisplay.h"
#include "../Common/GSArray.h"
#include "../Common/GSFlatMap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What making a target takes from the cache and the renderer */
typedef struct gs_tc_create_env
{
	const gs_tc_life_env* life; /* the pool, lists, park and memory */
	gs_array_t* transfers;      /* the draws' gs_upload_queue, the newest last */
	gs_tc_readback* rb;         /* the pages a savestate restored */
	gs_flat_map_t* offsets;     /* surface offsets found */
	bool no_depth;              /* depth emulation off: depth formats not loaded */
	gs_tc_update_fn update;     /* a target's dirty rects into it */
	/* The target at TEX0 of size, of the display, or NULL */
	gs_tc_target* (*lookup_display)(void* ctx, GIFRegTEX0 TEX0, const int size[2], float scale);
	void* ctx;
} gs_tc_create_env;

/* dst, just made at TEX0 of size (valid_size of it valid), marked dirty
 * where local memory holds what it should: the uploads since the draws
 * or, for a frame or a preload, all of it; the targets it overlaps give
 * it their pages and go. src, a source the draw reads, follows a target
 * that went into dst. Whether the writes over it were a clear. */
bool gs_tc_preload_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	bool is_frame, bool preload, bool preserve_target, const int draw_rect[4], gs_tc_target* dst, gs_tc_source* src);
/* A target at TEX0 of type, size, its texture of scale; NULL when the
 * size is empty or none can be made */
gs_tc_target* gs_tc_new_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src);
/* Physical creation for the selected backing. Upper-bank preloads are
 * currently depth-only; unsupported upper-bank colour targets are refused. */
gs_tc_target* gs_tc_new_target_at(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src, u32 bp, u32 bytes);
/* The display's target at TEX0: the one there, else one made for a frame
 * the EE uploaded (or the display reading itself back), else NULL */
gs_tc_target* gs_tc_lookup_display_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], float scale,
	bool is_feedback, bool preload);

#ifdef __cplusplus
}
#endif

#endif
