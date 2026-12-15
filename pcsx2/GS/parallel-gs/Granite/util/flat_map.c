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

/* The flat map (flat_map.h). */

#include <string.h>

#include <memalign.h>

#include "flat_map.h"

static size_t granite_flat_home(const granite_flat_map *map, uint64_t key)
{
	return (size_t)(key ^ (key >> 32)) & map->granite_flat_mask;
}

static unsigned char *granite_flat_entry(const granite_flat_map *map, size_t i)
{
	return map->granite_flat_entries + i * map->granite_flat_entry_size;
}

static uint64_t granite_flat_key(const granite_flat_map *map, size_t i)
{
	uint64_t key;
	memcpy(&key, granite_flat_entry(map, i), sizeof(key));
	return key;
}

static int granite_flat_full(const granite_flat_map *map, size_t i)
{
	return map->granite_flat_stamps[i] == map->granite_flat_generation;
}

void granite_flat_map_init(granite_flat_map *map, size_t entry_size)
{
	memset(map, 0, sizeof(*map));
	map->granite_flat_entry_size = entry_size;
	map->granite_flat_generation = 1;
}

void granite_flat_map_free(granite_flat_map *map)
{
	memalign_free(map->granite_flat_entries);
	memalign_free(map->granite_flat_stamps);
	granite_flat_map_init(map, map->granite_flat_entry_size);
}

/* A table of @capacity slots (a power of two) with every entry moved in. */
static int granite_flat_rehash(granite_flat_map *map, size_t capacity)
{
	granite_flat_map old = *map;
	size_t i;
	/* (cache-line aligned: a probe's first slot one line) */
	map->granite_flat_entries = (unsigned char *)memalign_alloc(64, capacity * map->granite_flat_entry_size);
	map->granite_flat_stamps = (uint32_t *)memalign_alloc(64, capacity * sizeof(uint32_t));
	if (!map->granite_flat_entries || !map->granite_flat_stamps)
	{
		memalign_free(map->granite_flat_entries);
		memalign_free(map->granite_flat_stamps);
		*map = old;
		return 0;
	}
	memset(map->granite_flat_stamps, 0, capacity * sizeof(uint32_t));
	map->granite_flat_mask = capacity - 1;
	map->granite_flat_generation = 1;
	map->granite_flat_count = 0;
	if (old.granite_flat_entries)
	{
		for (i = 0; i <= old.granite_flat_mask; i++)
		{
			int created;
			if (!granite_flat_full(&old, i))
				continue;
			memcpy(granite_flat_map_insert(map, granite_flat_key(&old, i), &created), granite_flat_entry(&old, i),
				map->granite_flat_entry_size);
		}
	}
	memalign_free(old.granite_flat_entries);
	memalign_free(old.granite_flat_stamps);
	return 1;
}

int granite_flat_map_reserve(granite_flat_map *map, size_t n)
{
	size_t capacity = 16;
	while (capacity < 2 * n)
		capacity <<= 1;
	if (map->granite_flat_entries && capacity <= map->granite_flat_mask + 1)
		return 1;
	return granite_flat_rehash(map, capacity);
}

void *granite_flat_map_find(const granite_flat_map *map, uint64_t key)
{
	size_t i;
	if (!map->granite_flat_count)
		return NULL;
	for (i = granite_flat_home(map, key); granite_flat_full(map, i); i = (i + 1) & map->granite_flat_mask)
		if (granite_flat_key(map, i) == key)
			return granite_flat_entry(map, i);
	return NULL;
}

void *granite_flat_map_insert(granite_flat_map *map, uint64_t key, int *created)
{
	size_t i;
	*created = 0;
	if (!map->granite_flat_entries || 2 * (map->granite_flat_count + 1) > map->granite_flat_mask + 1)
	{
		/* (a find first: an entry already there needs no room) */
		void *found = granite_flat_map_find(map, key);
		if (found)
			return found;
		if (!granite_flat_rehash(map, map->granite_flat_entries ? 2 * (map->granite_flat_mask + 1) : 16))
			return NULL;
	}
	for (i = granite_flat_home(map, key); granite_flat_full(map, i); i = (i + 1) & map->granite_flat_mask)
		if (granite_flat_key(map, i) == key)
			return granite_flat_entry(map, i);
	map->granite_flat_stamps[i] = map->granite_flat_generation;
	memset(granite_flat_entry(map, i), 0, map->granite_flat_entry_size);
	memcpy(granite_flat_entry(map, i), &key, sizeof(key));
	map->granite_flat_count++;
	*created = 1;
	return granite_flat_entry(map, i);
}

int granite_flat_map_erase(granite_flat_map *map, uint64_t key)
{
	unsigned char *entry = (unsigned char *)granite_flat_map_find(map, key);
	size_t hole, j;
	if (!entry)
		return 0;
	hole = (size_t)(entry - map->granite_flat_entries) / map->granite_flat_entry_size;
	/* Each entry after the hole, up to the first empty slot, moves back
	 * into it unless its home lies after the hole (cyclically): then it
	 * is still found from its home. */
	for (j = (hole + 1) & map->granite_flat_mask; granite_flat_full(map, j); j = (j + 1) & map->granite_flat_mask)
	{
		const size_t home = granite_flat_home(map, granite_flat_key(map, j));
		if (((j - home) & map->granite_flat_mask) >= ((j - hole) & map->granite_flat_mask))
		{
			memcpy(granite_flat_entry(map, hole), granite_flat_entry(map, j), map->granite_flat_entry_size);
			hole = j;
		}
	}
	map->granite_flat_stamps[hole] = 0;
	map->granite_flat_count--;
	return 1;
}

void granite_flat_map_clear(granite_flat_map *map)
{
	map->granite_flat_count = 0;
	if (!map->granite_flat_entries)
		return;
	/* A stamp from before can never match again, until the generation
	 * wraps round: then every stamp goes back to 0. */
	if (++map->granite_flat_generation == 0)
	{
		memset(map->granite_flat_stamps, 0, (map->granite_flat_mask + 1) * sizeof(uint32_t));
		map->granite_flat_generation = 1;
	}
}

void *granite_flat_map_next(const granite_flat_map *map, size_t *cursor)
{
	size_t i;
	if (!map->granite_flat_entries)
		return NULL;
	for (i = *cursor; i <= map->granite_flat_mask; i++)
		if (granite_flat_full(map, i))
		{
			*cursor = i + 1;
			return granite_flat_entry(map, i);
		}
	*cursor = i;
	return NULL;
}
