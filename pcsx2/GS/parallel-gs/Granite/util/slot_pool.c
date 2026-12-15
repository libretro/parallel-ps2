/* Copyright (c) 2026 The RetroArch team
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

/* Lock-free fixed-size slots (slot_pool.h). */

#include <stdlib.h>

#include <memalign.h>

#include "slot_pool.h"

/* Between a pop's read of the top slot's next and its CAS: where another
 * thread's pop and push can land (the ABA case the tag is for). Nothing,
 * but tests/pgspool builds this with GRANITE_SLOT_POOL_TEST_HOOK and
 * yields there to make that interleaving happen. */
#ifdef GRANITE_SLOT_POOL_TEST_HOOK
void granite_slot_pool_between_read_and_cas(void);
#define GRANITE_SLOT_POOL_BETWEEN_READ_AND_CAS() granite_slot_pool_between_read_and_cas()
#else
#define GRANITE_SLOT_POOL_BETWEEN_READ_AND_CAS()
#endif

#define GRANITE_SLOT_POOL_FIRST 64

static size_t granite_block_slots(unsigned b) { return (size_t)GRANITE_SLOT_POOL_FIRST << b; }
static size_t granite_block_base(unsigned b) { return (size_t)GRANITE_SLOT_POOL_FIRST * (((size_t)1 << b) - 1); }

/* A block: its slots, then a next index for each (the slots' total is a
 * multiple of 64 bytes' worth of slots of at least 8, so the indices that
 * follow are aligned). */
static size_t granite_block_bytes(const granite_slot_pool *pool, unsigned b)
{
	return granite_block_slots(b) * pool->stride + granite_block_slots(b) * sizeof(retro_atomic_int_t);
}

static unsigned granite_block_of(size_t i)
{
	unsigned b = 0;
	while (i >= granite_block_base(b + 1))
		b++;
	return b;
}

static unsigned char *granite_block(granite_slot_pool *pool, unsigned b)
{
	return (unsigned char *)retro_atomic_load_acquire_ptr(&pool->blocks[b]);
}

static void *granite_slot(granite_slot_pool *pool, size_t i)
{
	const unsigned b = granite_block_of(i);
	return granite_block(pool, b) + (i - granite_block_base(b)) * pool->stride;
}

static retro_atomic_int_t *granite_next_of(granite_slot_pool *pool, size_t i)
{
	const unsigned b = granite_block_of(i);
	return (retro_atomic_int_t *)(void *)(granite_block(pool, b) + granite_block_slots(b) * pool->stride) +
	       (i - granite_block_base(b));
}

static uint32_t granite_index_of(granite_slot_pool *pool, const void *p)
{
	const unsigned char *q = (const unsigned char *)p;
	unsigned b;
	for (b = 0; b < GRANITE_SLOT_POOL_MAX_BLOCKS; b++)
	{
		const unsigned char *blk = granite_block(pool, b);
		if (!blk)
			break;
		if (q >= blk && q < blk + granite_block_slots(b) * pool->stride)
			return (uint32_t)(granite_block_base(b) + (size_t)(q - blk) / pool->stride);
	}
	abort(); /* not one of ours */
	return 0;
}

/* first .. last already linked to each other; link last to the top and
 * make first the top. */
static void granite_push_chain(granite_slot_pool *pool, uint32_t first, uint32_t last)
{
	for (;;)
	{
		const uint64_t head = (uint64_t)retro_atomic_load_acquire_64(&pool->top);
		const uint64_t want = (head & ~(uint64_t)0xffffffffu) | ((uint64_t)first + 1);
		retro_atomic_store_release_int(granite_next_of(pool, last), (int)(uint32_t)head);
		if (retro_atomic_cas_64(&pool->top, (int64_t)head, (int64_t)want))
			return;
	}
}

static int granite_grow(granite_slot_pool *pool)
{
	unsigned b = 0;
	unsigned char *blk;
	retro_atomic_int_t *next;
	size_t base, k, n;
	while (b < GRANITE_SLOT_POOL_MAX_BLOCKS && granite_block(pool, b))
		b++;
	if (b == GRANITE_SLOT_POOL_MAX_BLOCKS)
		return 0;
	blk = (unsigned char *)memalign_alloc(pool->align > 64 ? pool->align : 64, granite_block_bytes(pool, b));
	if (!blk)
		return 0;
	n = granite_block_slots(b);
	next = (retro_atomic_int_t *)(void *)(blk + n * pool->stride);
	base = granite_block_base(b);
	for (k = 0; k < n; k++)
		retro_atomic_int_init(&next[k], k + 1 < n ? (int)(base + k + 2) : 0);
	if (!retro_atomic_cas_ptr(&pool->blocks[b], NULL, blk))
	{
		/* another thread added this block: take from it */
		memalign_free(blk);
		return 1;
	}
	granite_push_chain(pool, (uint32_t)base, (uint32_t)(base + n - 1));
	return 1;
}

void granite_slot_pool_init(granite_slot_pool *pool, size_t size, size_t align)
{
	unsigned b;
	retro_atomic_64_init(&pool->top, 0);
	for (b = 0; b < GRANITE_SLOT_POOL_MAX_BLOCKS; b++)
		retro_atomic_ptr_init(&pool->blocks[b], NULL);
	pool->align = align < 8 ? 8 : align;
	pool->stride = (size + pool->align - 1) & ~(pool->align - 1);
}

void *granite_slot_pool_take(granite_slot_pool *pool)
{
	for (;;)
	{
		const uint64_t head = (uint64_t)retro_atomic_load_acquire_64(&pool->top);
		const uint32_t index1 = (uint32_t)head;
		uint32_t next1;
		uint64_t want;
		if (!index1)
		{
			if (!granite_grow(pool))
				return NULL;
			continue;
		}
		next1 = (uint32_t)retro_atomic_load_acquire_int(granite_next_of(pool, index1 - 1));
		GRANITE_SLOT_POOL_BETWEEN_READ_AND_CAS();
		want = ((head >> 32) + 1) << 32 | next1;
		if (retro_atomic_cas_64(&pool->top, (int64_t)head, (int64_t)want))
			return granite_slot(pool, index1 - 1);
	}
}

void granite_slot_pool_give(granite_slot_pool *pool, void *slot)
{
	const uint32_t index = granite_index_of(pool, slot);
	granite_push_chain(pool, index, index);
}

int granite_slot_pool_reserve(granite_slot_pool *pool, size_t n)
{
	unsigned b = 0;
	while (b < GRANITE_SLOT_POOL_MAX_BLOCKS && granite_block(pool, b))
		b++;
	while (granite_block_base(b) < n)
	{
		if (b == GRANITE_SLOT_POOL_MAX_BLOCKS || !granite_grow(pool))
			return 0;
		b++;
	}
	return 1;
}

void granite_slot_pool_clear(granite_slot_pool *pool)
{
	unsigned b;
	for (b = 0; b < GRANITE_SLOT_POOL_MAX_BLOCKS; b++)
	{
		void *blk = retro_atomic_load_relaxed_ptr(&pool->blocks[b]);
		if (!blk)
			break;
		memalign_free(blk);
		retro_atomic_store_relaxed_ptr(&pool->blocks[b], NULL);
	}
	retro_atomic_store_relaxed_64(&pool->top, 0);
}
