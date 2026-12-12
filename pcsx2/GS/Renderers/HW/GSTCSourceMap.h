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

/* The texture cache's sources: every one in a flat list, and in a list
 * per page of local memory it covers, front the most recently found.
 * C89. */

#ifndef GS_TC_SOURCE_MAP_H
#define GS_TC_SOURCE_MAP_H

#include "GSTCSurface.h"
#include "GSTCPhysicalPages.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* As many sources as the cache's pool holds */
#define GS_TC_SOURCE_MAP_MAX 384u
#if GS_TC_SOURCE_MAP_MAX != GS_TC_PHYSICAL_SOURCES
#error Physical source index and source pool bounds must agree
#endif
/* What the page lists' arrays come from (other cache lists share it) */
#define GS_TC_SOURCE_MAP_HEAP (4u * 1024u * 1024u)

typedef struct gs_tc_source_map
{
	/* Every source, in no order: surfaces[i] has m_surface_index i, and
	 * one taken out has the last moved into its place, so a walk
	 * downwards may take out the source it is at and go on. */
	gs_tc_source* surfaces[GS_TC_SOURCE_MAP_MAX];
	u32 count;
	gs_fast_list_heap heap;
	/* a gs_tc_source* each */
	gs_fast_list map[GS_MAX_PAGES];
	/* Allocated only for eight-MiB backing, before any source is live. */
	gs_tc_physical_index* physical;
} gs_tc_source_map;

/* How a source taken out is destroyed: the cache's, the pool's object */
typedef void (*gs_tc_source_destroy_fn)(gs_tc_source* s);

void gs_tc_source_map_init(gs_tc_source_map* m);
/* Renderer initialization only. Allocation failure retains the correct scalar fallback. */
int gs_tc_source_map_init_physical(gs_tc_source_map* m);
void gs_tc_source_map_free(gs_tc_source_map* m);

/* s listed, and in the lists of its pages (m_pages) */
void gs_tc_source_map_add(gs_tc_source_map* m, gs_tc_source* s);
/* Every source on old_tex on new_tex instead */
void gs_tc_source_map_swap_texture(gs_tc_source_map* m, GS_TC_TEX* old_tex, GS_TC_TEX* new_tex);
/* s out of the flat list only (looked for when its index is stale) */
void gs_tc_source_map_unlist(gs_tc_source_map* m, gs_tc_source* s);
/* s out of every list, its hash cache entry given back and destroyed; one
 * already destroyed only unlisted */
void gs_tc_source_map_remove_at(gs_tc_source_map* m, gs_tc_source* s, gs_tc_source_destroy_fn destroy);
void gs_tc_source_map_remove_all(gs_tc_source_map* m, gs_tc_source_destroy_fn destroy);

/* A frame on: each source a frame older, those unused past a few frames
 * (a preloadable one not from the hash cache, which costs more to make
 * again, past thirty) taken out */
void gs_tc_source_map_age(gs_tc_source_map* m, int preloading, gs_tc_source_destroy_fn destroy);
/* Past keep sources, the oldest taken out, a whole age at a time and
 * never those of the frame just ended (GSTargetBudget.c) */
void gs_tc_source_map_trim(gs_tc_source_map* m, u32 keep, gs_tc_source_destroy_fn destroy);

#ifdef __cplusplus
}
#endif

#endif
