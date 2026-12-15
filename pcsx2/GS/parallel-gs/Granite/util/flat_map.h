/* Copyright (c) 2017-2026 Hans-Kristian Arntzen
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef GRANITE_FLAT_MAP_H
#define GRANITE_FLAT_MAP_H

#include <stddef.h>
#include <stdint.h>

#include <retro_inline.h>

/* A map from a 64-bit hash to a small entry held in the table itself, for
 * one thread (flat_map.c): the render pass's state vectors and textures,
 * a program's staged pipelines. An entry is a struct whose first member
 * is its uint64_t key.
 *
 * Open addressing with linear probing, never more than half full.
 * Each slot has a stamp, and holds an entry when its stamp is the map's
 * generation, so clearing the map is one increment, however full it is.
 * Erasing shifts the entries after it back, so there are no tombstones.
 * reserve makes the room up front, and the map allocates again only past
 * it. An entry's address holds until the next insert or erase. */
typedef struct granite_flat_map
{
	unsigned char *granite_flat_entries;
	uint32_t *granite_flat_stamps;
	size_t granite_flat_mask;
	size_t granite_flat_count;
	size_t granite_flat_entry_size;
	uint32_t granite_flat_generation;
} granite_flat_map;

#ifdef __cplusplus
extern "C" {
#endif

/* An empty map of entries @entry_size bytes long (a multiple of 8, the
 * key first). It allocates nothing until reserve or the first insert. */
void granite_flat_map_init(granite_flat_map *map, size_t entry_size);
void granite_flat_map_free(granite_flat_map *map);

/* Room for @n entries without allocating. 0 if out of memory. */
int granite_flat_map_reserve(granite_flat_map *map, size_t n);

/* The entry for @key, or NULL. */
void *granite_flat_map_find(const granite_flat_map *map, uint64_t key);

/* The entry for @key: the one there, or a new one with only its key set
 * (*@created then 1). NULL if out of memory. */
void *granite_flat_map_insert(granite_flat_map *map, uint64_t key, int *created);

/* Removes the entry for @key; 1 if there was one. */
int granite_flat_map_erase(granite_flat_map *map, uint64_t key);

/* Empties the map, keeping its room. */
void granite_flat_map_clear(granite_flat_map *map);

static INLINE size_t granite_flat_map_count(const granite_flat_map *map)
{
	return map->granite_flat_count;
}

/* The entries one by one: start *@cursor at 0, and each call gives the
 * next, or NULL after the last. Nothing may be inserted or erased
 * meanwhile. */
void *granite_flat_map_next(const granite_flat_map *map, size_t *cursor);

#ifdef __cplusplus
}
#endif

#endif
