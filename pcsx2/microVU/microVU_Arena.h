/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2010  PCSX2 Dev Team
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

/* The arena and lists both microVU backends (x86/microVU, arm64/aVU) keep
 * their programs in. */

#pragma once

#include <stddef.h>
#include <string.h>
#include <memalign.h>
#include <retro_inline.h>
#include "common/Pcsx2Defs.h"

typedef struct microRange
{
	s32 start; /* Start PC (The opcode the block starts at) */
	s32 end;   /* End PC   (The opcode the block ends with) */
} microRange;

/* Programs, block managers, blocks, jump caches and the lists below are
 * taken from one arena per VU, made at init and emptied whole when the
 * cache resets, so compiling during play allocates nothing. Past its end
 * (more than one execution compiles in the safe zone) it spills to the
 * heap, and the next clean-up resets the cache. */
typedef struct microArena
{
	u8*    base;
	size_t size;
	size_t used;
	void*  spill; /* heap chunks, each led by the next one's address */
} microArena;

#define mVUarenaSafeZone ((size_t)4 * 1024 * 1024)

static INLINE void* mvu_arena_take(microArena* a, size_t n, size_t align)
{
	/* the address is aligned, not the offset: malloc gives only 16 */
	const size_t at = (((size_t)a->base + a->used + align - 1) & ~(align - 1)) - (size_t)a->base;
	void** chunk;
	if (a->base && at + n <= a->size)
	{
		a->used = at + n;
		return a->base + at;
	}
	chunk  = (void**)memalign_alloc(64, 64 + n);
	*chunk = a->spill;
	a->spill = chunk;
	return (u8*)chunk + 64;
}

static INLINE void mvu_arena_reset(microArena* a)
{
	while (a->spill)
	{
		void* next = *(void**)a->spill;
		memalign_free(a->spill);
		a->spill = next;
	}
	a->used = 0;
}

/* The cache resets at the next clean-up once this holds. */
static INLINE int mvu_arena_low(const microArena* a)
{
	return a->spill || a->used + mVUarenaSafeZone > a->size;
}

/* Flat lists in place of std::deque: prepend, erase mid-iteration and
 * indexed access, grown by doubling into the arena (the old array stays
 * there until the reset). */
typedef struct microRangeList
{
	microRange* data;
	u32         count;
	u32         capacity;
} microRangeList;

typedef struct microProgramList
{
	struct microProgram** data;
	u32            count;
	u32            capacity;
} microProgramList;

/* Grows an array of count used entries of size bytes to hold need. */
static INLINE void* mvu_list_grow(microArena* a, void* data, u32 count, u32* capacity, u32 need, size_t size)
{
	u32 cap;
	void* grown;
	if (need <= *capacity)
		return data;
	cap = *capacity ? *capacity * 2 : 4;
	if (cap < need)
		cap = need;
	grown = mvu_arena_take(a, cap * size, 16);
	if (count)
		memcpy(grown, data, count * size);
	*capacity = cap;
	return grown;
}

/* Insert at the front (index 0), shifting existing entries up. */
static INLINE void mvu_rangelist_push_front(microRangeList* l, microRange r, microArena* a)
{
	l->data = (microRange*)mvu_list_grow(a, l->data, l->count, &l->capacity, l->count + 1, sizeof(microRange));
	memmove(&l->data[1], &l->data[0], l->count * sizeof(microRange));
	l->data[0] = r;
	l->count++;
}

/* Erase the entry at index i, shifting the tail down. Mirrors deque::erase:
 * the slot at i now holds what was the next entry, so the caller must NOT
 * advance its index when it erases. */
static INLINE void mvu_rangelist_erase(microRangeList* l, u32 i)
{
	memmove(&l->data[i], &l->data[i + 1], (l->count - i - 1) * sizeof(microRange));
	l->count--;
}

/* Empties the list and drops its array, which the arena reset takes. */
static INLINE void mvu_proglist_clear(microProgramList* l)
{
	l->data     = NULL;
	l->count    = 0;
	l->capacity = 0;
}

static INLINE void mvu_proglist_push_front(microProgramList* l, struct microProgram* p, microArena* a)
{
	l->data = (struct microProgram**)mvu_list_grow(a, l->data, l->count, &l->capacity, l->count + 1, sizeof(struct microProgram*));
	memmove(&l->data[1], &l->data[0], l->count * sizeof(struct microProgram*));
	l->data[0] = p;
	l->count++;
}

static INLINE void mvu_proglist_erase(microProgramList* l, u32 i)
{
	memmove(&l->data[i], &l->data[i + 1], (l->count - i - 1) * sizeof(struct microProgram*));
	l->count--;
}
