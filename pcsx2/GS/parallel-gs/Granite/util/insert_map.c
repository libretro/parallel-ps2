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

/* The insert-only map (insert_map.h). */

#include <string.h>

#include <memalign.h>
#include <retro_atomic.h>

#include "insert_map.h"

#ifndef RETRO_ATOMIC_HAS_PTR
#error "insert_map.c needs pointer atomics (retro_atomic.h)"
#endif

typedef struct granite_insert_segment
{
	struct granite_insert_segment *older; /* immutable once published */
	size_t mask;
	retro_atomic_int_t used;
	retro_atomic_ptr_t slots[1];
} granite_insert_segment;

typedef struct granite_insert_map_impl
{
	retro_atomic_ptr_t head;
	/* where an object's hash is: set by the first insert, before the
	 * object is published, so a lookup that finds an object sees it */
	retro_atomic_int_t key_offset;
	/* reserve's objects: slab_count of them, the next at slab_next */
	retro_atomic_int_t slab_next;
	size_t first_capacity;
	unsigned char *slab;
	size_t slab_count;
	size_t slab_stride;
	size_t slab_align;
} granite_insert_map_impl;

/* the impl fits the storage its owner holds */
typedef char granite_insert_map_fits[sizeof(granite_insert_map_impl) <= sizeof(granite_insert_map) ? 1 : -1];

/* Odd, so never an object. */
#define GRANITE_INSERT_SEALED ((void *)(uintptr_t)1)

static granite_insert_map_impl *granite_insert_impl(const granite_insert_map *map)
{
	return (granite_insert_map_impl *)(void *)map;
}

static uint64_t granite_insert_key(const void *object, int key_offset)
{
	uint64_t key;
	memcpy(&key, (const unsigned char *)object + key_offset, sizeof(key));
	return key;
}

static void *granite_insert_load(granite_insert_segment *seg, size_t i)
{
	return retro_atomic_load_acquire_ptr(&seg->slots[i]);
}

/* Linear probing on an insert-only table: an entry sits before the
 * first slot that was empty when it went in, and occupied slots stay
 * occupied, so the first empty or sealed one ends the search. */
static void *granite_insert_segment_find(granite_insert_segment *seg, uint64_t hash, int key_offset)
{
	size_t i = (size_t)hash & seg->mask;
	size_t n;
	for (n = 0; n <= seg->mask; n++, i = (i + 1) & seg->mask)
	{
		void *t = granite_insert_load(seg, i);
		if (!t || t == GRANITE_INSERT_SEALED)
			return NULL;
		if (granite_insert_key(t, key_offset) == hash)
			return t;
	}
	return NULL;
}

static granite_insert_segment *granite_insert_segment_make(size_t capacity, granite_insert_segment *older)
{
	size_t bytes = sizeof(granite_insert_segment) + (capacity - 1) * sizeof(retro_atomic_ptr_t);
	granite_insert_segment *seg = (granite_insert_segment *)memalign_alloc(64, bytes);
	size_t i;
	if (!seg)
		return NULL;
	memset(seg, 0, bytes);
	seg->older = older;
	seg->mask = capacity - 1;
	retro_atomic_int_init(&seg->used, 0);
	for (i = 0; i < capacity; i++)
		retro_atomic_ptr_init(&seg->slots[i], NULL);
	return seg;
}

void granite_insert_map_init(granite_insert_map *map, size_t initial_capacity)
{
	granite_insert_map_impl *m = granite_insert_impl(map);
	size_t cap = 16;
	memset(map, 0, sizeof(*map));
	while (cap < initial_capacity)
		cap <<= 1;
	m->first_capacity = cap;
	retro_atomic_ptr_init(&m->head, NULL);
	retro_atomic_int_init(&m->key_offset, -1);
	retro_atomic_int_init(&m->slab_next, 0);
}

void granite_insert_map_reserve(granite_insert_map *map, size_t n, size_t size, size_t align)
{
	granite_insert_map_impl *m = granite_insert_impl(map);
	size_t cap = m->first_capacity;
	if (m->slab || !n)
		return;
	while (cap < 2 * n + 2)
		cap <<= 1;
	if (!retro_atomic_load_relaxed_ptr(&m->head))
	{
		granite_insert_segment *first = granite_insert_segment_make(cap, NULL);
		if (first)
			retro_atomic_store_release_ptr(&m->head, first);
	}
	m->slab_align = align > 64 ? align : 64;
	m->slab_stride = (size + m->slab_align - 1) & ~(m->slab_align - 1);
	m->slab = (unsigned char *)memalign_alloc(m->slab_align, n * m->slab_stride);
	m->slab_count = m->slab ? n : 0;
}

static int granite_insert_in_slab(const granite_insert_map_impl *m, const void *object)
{
	const unsigned char *p = (const unsigned char *)object;
	return m->slab && p >= m->slab && p < m->slab + m->slab_count * m->slab_stride;
}

void *granite_insert_map_alloc(granite_insert_map *map, size_t size, size_t align)
{
	granite_insert_map_impl *m = granite_insert_impl(map);
	if (m->slab && size <= m->slab_stride && align <= m->slab_align)
	{
		const size_t k = (size_t)retro_atomic_fetch_add_int(&m->slab_next, 1);
		if (k < m->slab_count)
			return m->slab + k * m->slab_stride;
	}
	return memalign_alloc(align > 64 ? align : 64, size);
}

void granite_insert_map_free_object(granite_insert_map *map, void *object)
{
	if (object && !granite_insert_in_slab(granite_insert_impl(map), object))
		memalign_free(object);
}

void *granite_insert_map_find(const granite_insert_map *map, uint64_t hash)
{
	granite_insert_map_impl *m = granite_insert_impl(map);
	granite_insert_segment *seg = (granite_insert_segment *)retro_atomic_load_acquire_ptr(&m->head);
	int key_offset;
	if (!seg)
		return NULL;
	/* (any object a probe finds was published after this was set) */
	key_offset = retro_atomic_load_relaxed_int(&m->key_offset);
	for (; seg; seg = seg->older)
	{
		void *t = granite_insert_segment_find(seg, hash, key_offset);
		if (t)
			return t;
	}
	return NULL;
}

/* Every empty slot of @seg sealed (any thread may help), then a segment
 * twice its size in front of it, unless one already is. */
static int granite_insert_grow(granite_insert_map_impl *m, granite_insert_segment *seg)
{
	granite_insert_segment *next;
	size_t i;
	for (i = 0; i <= seg->mask; i++)
		if (!retro_atomic_load_acquire_ptr(&seg->slots[i]))
			retro_atomic_cas_ptr(&seg->slots[i], NULL, GRANITE_INSERT_SEALED);

	if (retro_atomic_load_acquire_ptr(&m->head) != (void *)seg)
		return 1;
	next = granite_insert_segment_make((seg->mask + 1) * 2, seg);
	if (!next)
		return 0;
	if (!retro_atomic_cas_ptr(&m->head, seg, next))
		memalign_free(next);
	return 1;
}

void *granite_insert_map_insert(granite_insert_map *map, void *object, size_t key_offset)
{
	granite_insert_map_impl *m = granite_insert_impl(map);
	const uint64_t hash = granite_insert_key(object, (int)key_offset);

	/* Every object has its hash in the same place: the first insert says
	 * where, and every insert after says the same. The store is before
	 * the object's CAS, which releases it. */
	if (retro_atomic_load_relaxed_int(&m->key_offset) != (int)key_offset)
		retro_atomic_store_relaxed_int(&m->key_offset, (int)key_offset);

	for (;;)
	{
		granite_insert_segment *seg = (granite_insert_segment *)retro_atomic_load_acquire_ptr(&m->head);
		granite_insert_segment *s;
		size_t i, n;
		if (!seg)
		{
			granite_insert_segment *first = granite_insert_segment_make(m->first_capacity, NULL);
			if (!first)
				return NULL;
			if (!retro_atomic_cas_ptr(&m->head, NULL, first))
				memalign_free(first);
			continue;
		}

		/* Already there, in an older segment. */
		for (s = seg->older; s; s = s->older)
		{
			void *found = granite_insert_segment_find(s, hash, (int)key_offset);
			if (found)
				return found;
		}

		if ((size_t)retro_atomic_load_acquire_int(&seg->used) * 2 > seg->mask + 1)
		{
			if (!granite_insert_grow(m, seg))
				return NULL;
			continue;
		}

		i = (size_t)hash & seg->mask;
		for (n = 0; n <= seg->mask; n++, i = (i + 1) & seg->mask)
		{
			void *cur = granite_insert_load(seg, i);
			if (!cur)
			{
				if (retro_atomic_cas_ptr(&seg->slots[i], NULL, object))
				{
					retro_atomic_fetch_add_int(&seg->used, 1);
					return object;
				}
				/* Lost the slot: look at what took it. */
				cur = granite_insert_load(seg, i);
			}
			if (cur == GRANITE_INSERT_SEALED)
				break;
			if (granite_insert_key(cur, (int)key_offset) == hash)
				return cur;
		}
		/* Sealed under us, or full: on to the newer segment. */
		if (!granite_insert_grow(m, seg))
			return NULL;
	}
}

void granite_insert_map_for_each(const granite_insert_map *map, void (*func)(void *object, void *user), void *user)
{
	granite_insert_map_impl *m = granite_insert_impl(map);
	granite_insert_segment *seg = (granite_insert_segment *)retro_atomic_load_acquire_ptr(&m->head);
	size_t i;
	for (; seg; seg = seg->older)
		for (i = 0; i <= seg->mask; i++)
		{
			void *t = granite_insert_load(seg, i);
			if (t && t != GRANITE_INSERT_SEALED)
				func(t, user);
		}
}

void granite_insert_map_clear(granite_insert_map *map, void (*destroy)(void *object, void *user), void *user)
{
	granite_insert_map_impl *m = granite_insert_impl(map);
	granite_insert_segment *seg = (granite_insert_segment *)retro_atomic_load_relaxed_ptr(&m->head);
	retro_atomic_store_relaxed_ptr(&m->head, NULL);
	while (seg)
	{
		granite_insert_segment *older = seg->older;
		size_t i;
		for (i = 0; i <= seg->mask; i++)
		{
			void *t = granite_insert_load(seg, i);
			if (t && t != GRANITE_INSERT_SEALED)
				destroy(t, user);
		}
		memalign_free(seg);
		seg = older;
	}
	memalign_free(m->slab);
	m->slab = NULL;
	m->slab_count = 0;
	retro_atomic_store_relaxed_int(&m->slab_next, 0);
}
