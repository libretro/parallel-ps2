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

#ifndef GRANITE_INSERT_MAP_H
#define GRANITE_INSERT_MAP_H

#include <stddef.h>
#include <stdint.h>

/* An insert-only map from a 64-bit hash to an object, for the device's
 * caches (shaders, programs, layouts, render passes, descriptor set
 * allocators, and each program's pipelines), none of which removes an
 * entry before the map itself goes (insert_map.c).
 *
 * The objects stay where they are made, each holding its own hash at the
 * same offset: the map holds pointers to them, in open-addressed slots.
 * A slot is claimed with one pointer CAS; a lookup is acquire loads and
 * never waits on anything. Two threads inserting the same hash race on
 * the CAS: one wins, and the other gets the winner's object back to use
 * instead of its own.
 *
 * Slots live in segments. When one is half full it is sealed - every
 * slot still empty gets a sentinel, so nothing lands in it any more -
 * and a segment twice its size goes in front of it with one release
 * store. Nothing is copied or moved, and a segment is freed only with
 * the map. A lookup probes the newest segment first. An insert that
 * finds a sealed slot helps seal and moves on to the newer segment; the
 * sealing happens before the newer segment is published, so an entry
 * that made it into the old one is seen by whoever searches after.
 *
 * Nothing a lookup can reach is freed while the map exists - not an
 * object, not a segment - so there is no grace period to wait out and
 * nothing a reader has to announce.
 *
 * The map holds its own room for objects too: reserve sets aside room
 * for n of them, each taken with one atomic add, so inserting them
 * allocates nothing. Objects must be at least 2-byte aligned. */

/* The map, held inline by its owner; what is in it is insert_map.c's. */
typedef struct granite_insert_map
{
	void *granite_insert_map_storage[8];
} granite_insert_map;

#ifdef __cplusplus
extern "C" {
#endif

void granite_insert_map_init(granite_insert_map *map, size_t initial_capacity);

/* Room for @n objects of @size bytes at @align, made now: their first
 * segment, at most half full with them, and the memory they are made
 * in. Before any other thread uses the map, and once. */
void granite_insert_map_reserve(granite_insert_map *map, size_t n, size_t size, size_t align);

/* Memory for an object: a reserved one, or a new allocation. NULL when
 * out of memory. */
void *granite_insert_map_alloc(granite_insert_map *map, size_t size, size_t align);
/* An object's memory back, after the object is gone. */
void granite_insert_map_free_object(granite_insert_map *map, void *object);

/* The object holding @hash, or NULL. */
void *granite_insert_map_find(const granite_insert_map *map, uint64_t hash);

/* Adds @object, whose hash is the uint64_t at @key_offset in it: returns
 * it, or the object already there for that hash (then @object is the
 * caller's to destroy). NULL when out of memory. */
void *granite_insert_map_insert(granite_insert_map *map, void *object, size_t key_offset);

/* Every object; safe alongside lookups and inserts, though an insert
 * racing the walk may or may not be visited. */
void granite_insert_map_for_each(const granite_insert_map *map, void (*func)(void *object, void *user), void *user);

/* Every object handed to @destroy (which ends it and gives its memory
 * back with granite_insert_map_free_object), then the map's own memory
 * freed: empty again. No lookup or insert may run alongside this. */
void granite_insert_map_clear(granite_insert_map *map, void (*destroy)(void *object, void *user), void *user);

#ifdef __cplusplus
}
#endif

#endif
