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

/* The texture cache's hash cache: a texture found by a hash of the bytes
 * and registers that read it, shared by every source reading the same,
 * kept a while once nothing holds it, and dropped oldest first past a
 * count or a size. Its entries live in a GSStableMap, so a source may
 * hold one by address. C89. */

#ifndef GS_TC_HASH_CACHE_H
#define GS_TC_HASH_CACHE_H

#include "GSTCSurface.h"
#include "../Common/GSStableMap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What an entry is found by, compared and hashed byte for byte: no
 * padding in it */
typedef struct gs_tc_hash_key
{
	u64 TEX0Hash, CLUTHash;
	GIFRegTEX0 TEX0;
	GIFRegTEXA TEXA;
	u32 region_width;
	u32 region_height;
} gs_tc_hash_key;

typedef struct gs_tc_hash_cache
{
	gs_stable_map_t map;
	u64 memory_usage; /* the bytes of the textures held */
} gs_tc_hash_cache;

/* Past either, the oldest unused entries go. The count: Corvette draws
 * its FMV backgrounds as about 600 17x17 tiles a frame. The bytes, as a
 * count alone bounds nothing (a game of 1024x1024 textures reaches it at
 * four thousand times the memory): the game's own textures, all of them
 * in four megabytes of GS memory, with room for those kept past what is
 * live. */
#define GS_TC_HASH_MAX_COUNT 800u
#define GS_TC_HASH_MAX_BYTES ((u64)8 * VM_SIZE)
/* An unused entry older than this many frames goes anyway */
#define GS_TC_HASH_MAX_AGE 30u

/* An empty cache, its nodes from the pool given (which must outlive it,
 * sized GS_STABLE_MAP_NODE_SIZE(sizeof(gs_tc_hash_key),
 * sizeof(gs_tc_hash_entry))), with room made for reserve entries. */
void gs_tc_hash_init(gs_tc_hash_cache* c, gs_node_pool_t* nodes, size_t reserve);
void gs_tc_hash_free(gs_tc_hash_cache* c);
/* Every entry dropped, its texture recycled. */
void gs_tc_hash_clear(gs_tc_hash_cache* c);

gs_tc_hash_entry* gs_tc_hash_find(const gs_tc_hash_cache* c, const gs_tc_hash_key* key);
/* A new entry under key holding tex, with one reference (*inserted 1),
 * or the one there already, untouched (*inserted 0: tex is the caller's
 * still). NULL only out of room. */
gs_tc_hash_entry* gs_tc_hash_insert(gs_tc_hash_cache* c, const gs_tc_hash_key* key, GS_TC_TEX* tex,
	const GSAlphaMinMax* alpha_minmax, bool valid_alpha_minmax, int* inserted);
/* Drops the entry, recycling its texture. */
void gs_tc_hash_remove(gs_tc_hash_cache* c, gs_tc_hash_entry* e);
/* A source gives its reference back; the entry's age starts with the
 * last. */
void gs_tc_hash_release(gs_tc_hash_entry* e);
/* Once a frame: unused entries age, and go once too old or, oldest
 * first, while the cache is past its count or size. */
void gs_tc_hash_age(gs_tc_hash_cache* c);

#ifdef __cplusplus
}
#endif

#endif
