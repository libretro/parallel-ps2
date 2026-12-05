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

/* A source brought up to date from local memory: the blocks of a rect
 * not yet valid read out, joined into as few rects as they make, and
 * written into its texture, mapped where they fall inside it; or, where
 * the texture is small enough, the level hashed and preloaded whole when
 * the hash moved. C89. */

#ifndef GS_TC_SOURCE_UPDATE_H
#define GS_TC_SOURCE_UPDATE_H

#include "GSTCSurface.h"
#include "GSTCHashCache.h"

#ifdef __cplusplus
extern "C" {
#endif

/* rect: in the level's texels; rd: local memory, the scratch, the
 * preload level and whether textures may be written in place */
void gs_tc_source_update(gs_tc_source* s, const int rect[4], int level, const gs_tc_hash_read* rd);
/* ... a mip level of another TEX0, once per TEX0 */
void gs_tc_source_update_layer(gs_tc_source* s, const GIFRegTEX0* TEX0, const int rect[4], int layer,
	const gs_tc_hash_read* rd);

#ifdef __cplusplus
}
#endif

#endif
