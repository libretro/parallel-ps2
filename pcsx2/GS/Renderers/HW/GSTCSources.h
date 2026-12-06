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

/* The texture cache's sources as objects - made in a pool slot, destroyed
 * with their texture and palette - found in the source map, and a depth
 * buffer's source: one sharing a target's texture. C89. */

#ifndef GS_TC_SOURCES_H
#define GS_TC_SOURCES_H

#include "GSTCSourceMap.h"
#include "GSTCPaletteMap.h"
#include "GSTCHashCache.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The sources' pool, of size-byte slots, made once */
void gs_tc_source_pool_init(size_t size, unsigned count);
/* A source for TEX0, TEXA in a slot of the pool, or NULL with none left */
gs_tc_source* gs_tc_source_new(const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA);
/* s destroyed and its slot given back: its texture recycled and out of
 * memory's count (unless shared), its palette and tile map given back.
 * One not a live source frees nothing. */
void gs_tc_source_delete(gs_tc_source* s, u64* memory);

/* The source in l for TEX0 (its base, width, format and size), front of
 * l when found: one from a target, else one converted the same way (the
 * CLUT, a GPU CLUT, TEXA for 16/24-bit formats), of the same region when
 * either has one (fixed, a TEX0 its region reaches past) and lod */
gs_tc_source* gs_tc_find_source(gs_fast_list* l, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA, const u32* clut,
	const void* gpu_clut, const int lod[2], gs_tc_region region, bool fixed);

/* What looking up sources takes from the cache and the draw */
typedef struct gs_tc_sources_env
{
	gs_tc_source_map* src;
	gs_fast_list* lists[2];   /* render targets, depth stencils */
	gs_tc_palette_map* palettes;
	const u32* clut;          /* the CLUT */
	void* gpu_clut;           /* the GPU's CLUT texture, or NULL */
	const gs_tc_hash_read* rd;
	gs_tc_source** temporary; /* the draw's source kept out of the map */
	u64* target_memory;
	gs_fast_list* heights;    /* the heights remembered */
	void (*update_target)(gs_tc_target* t);
	bool no_depth;            /* depth emulation off */
	/* Whether a TBP is the draw's frame or depth buffer */
	bool (*frame_or_z)(void* ctx, u32 tbp);
	void* ctx;
} gs_tc_sources_env;

/* The draw's texture */
typedef struct gs_tc_source_args
{
	GIFRegTEX0 TEX0;
	GIFRegTEXA TEXA;
	GIFRegCLAMP CLAMP;
	int r[4];
	bool linear;
} gs_tc_source_args;

/* A depth buffer's source (is_depth: read as depth) for a draw: the one
 * in the map, else one sharing the texture of the depth target there or
 * holding it, a colour target holding its alpha, or (as depth) a colour
 * target there; NULL when none. *as_colour: none, look the texture up as
 * colour (from local memory). palette: its palette attached. */
gs_tc_source* gs_tc_lookup_depth_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_depth,
	bool palette, bool* as_colour);

#ifdef __cplusplus
}
#endif

#endif
