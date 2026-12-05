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

/* Where a source's palette comes from: a render target holding the CLUT's
 * blocks, read on the GPU, or the CPU's copy out of the palette map. C89. */

#ifndef GS_TC_PALETTE_SOURCE_H
#define GS_TC_PALETTE_SOURCE_H

#include "GSTCSurface.h"
#include "GSTCPaletteMap.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where a target's native pixel is sampled from: its centre, or under the
 * half-pixel offset that shifts it, its top left fragment's at a scale */
float gs_tc_native_sample(const gs_tc_target* t, int half_pixel_offset);

/* The render target (of rts, gs_tc_target* each) the palette at CBP is
 * read from: one starting there, then one holding it laid out as it is;
 * all of the palette's area valid, some drawn since the last read and
 * none dirty. Its alpha unscaled; offset, scale and sample are where to
 * read. NULL: the CPU's palette stands. */
gs_tc_target* gs_tc_lookup_palette_target(gs_fast_list* rts, u32 CBP, u32 CPSM, u32 CBW, const int size[2],
	int half_pixel_offset, int offset[2], float* scale, float* sample);

/* s's palette, the map's for the CLUT given (its GS texture if wanted),
 * with its alpha range if asked; or a GPU CLUT's, whose alpha is unknown */
void gs_tc_source_attach_palette(gs_tc_source* s, gs_tc_palette_map* map, const u32* clut, u16 pal, bool need_gs_texture,
	bool update_alpha_minmax);
void gs_tc_source_attach_gpu_clut(gs_tc_source* s, GS_TC_TEX* gpu_clut);

#ifdef __cplusplus
}
#endif

#endif
