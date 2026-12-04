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

/* The texture cache's palettes: one per CLUT's contents, shared by every
 * source using it, with the GPU texture of it made when a draw first
 * wants one. The map owns them; a source holds a reference (m_refs, a
 * plain count: the GS is one thread). C89. */

#ifndef GS_TC_PALETTE_MAP_H
#define GS_TC_PALETTE_MAP_H

#include "GSTCSurface.h"
#include "../Common/GSStableMap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Palettes outlive a draw, and a game that animates its CLUT makes them
 * steadily. A source holds one, so with more than there are sources the
 * ones nothing holds can always make room. */
#define GS_TC_PALETTE_POOL_SIZE 512
/* Past this many in a map, the palettes nothing holds are dropped before
 * another is made: a few hundred is a lot, and a game can only use as
 * many at once as it draws with. */
#define GS_TC_PALETTE_MAP_MAX 1024

typedef struct gs_tc_palette_map
{
	/* 16-entry palettes and 256: the CLUT's contents (a copy in the node,
	 * compared whole) -> gs_tc_palette* */
	gs_stable_map_t maps[2];
	/* the source memory the palette textures count in */
	u64* memory_usage;
} gs_tc_palette_map;

/* The pools palettes and the maps' nodes come from, made once and kept. */
void gs_tc_palette_pools_init(void);

void gs_tc_palette_map_init(gs_tc_palette_map* m, u64* memory_usage);
void gs_tc_palette_map_free(gs_tc_palette_map* m);
/* Every palette dropped, its texture recycled. */
void gs_tc_palette_map_clear(gs_tc_palette_map* m);

/* The palette of these pal (16 or 256) entries, with a reference for the
 * caller to give back; its texture made too if need_texture and not yet
 * (NULL if none could be). NULL only with every palette in use. */
gs_tc_palette* gs_tc_palette_map_lookup(gs_tc_palette_map* m, const u32* clut, u16 pal, bool need_texture);
/* A reference given back. */
void gs_tc_palette_release(gs_tc_palette* p);
/* The alpha range of the entries min_index to max_index. */
GSAlphaMinMax gs_tc_palette_alpha_range(const gs_tc_palette* p, u8 min_index, u8 max_index);

#ifdef __cplusplus
}
#endif

#endif
