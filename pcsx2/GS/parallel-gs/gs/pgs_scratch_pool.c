/* SPDX-License-Identifier: LGPL-3.0+ */

/* Scratch buffers set aside (pgs_scratch_pool.h). */

#include <string.h>

#include "pgs_scratch_pool.h"

void pgs_scratch_pool_init(pgs_scratch_pool *pool, unsigned max)
{
	memset(pool, 0, sizeof(*pool));
	pool->max = max < 1 ? 1 : max > PGS_SCRATCH_POOL_ROOM ? PGS_SCRATCH_POOL_ROOM : max;
}

void pgs_scratch_pool_retire(pgs_scratch_pool *pool, void *buffer, uint64_t size, uint32_t kind,
	void (*release)(void *buffer))
{
	pgs_retired_scratch *r;
	if (!buffer)
		return;
	if (pool->count >= pool->max)
	{
		release(pool->retired[0].buffer);
		memmove(&pool->retired[0], &pool->retired[1], (pool->count - 1) * sizeof(pool->retired[0]));
		pool->count--;
	}
	r = &pool->retired[pool->count++];
	r->buffer        = buffer;
	r->size          = size;
	r->kind          = kind;
	r->release_value = ~(uint64_t)0;
}

void *pgs_scratch_pool_take(pgs_scratch_pool *pool, uint64_t size, uint32_t kind, uint64_t done)
{
	unsigned i;
	for (i = 0; i < pool->count; i++)
	{
		pgs_retired_scratch *r = &pool->retired[i];
		void *buffer;
		if (r->release_value > done || r->size < size || r->kind != kind)
			continue;
		buffer = r->buffer;
		*r     = pool->retired[--pool->count];
		return buffer;
	}
	return NULL;
}

void pgs_scratch_pool_release(pgs_scratch_pool *pool, uint64_t value)
{
	unsigned i;
	for (i = 0; i < pool->count; i++)
		if (pool->retired[i].release_value == ~(uint64_t)0)
			pool->retired[i].release_value = value;
}

void pgs_scratch_pool_clear(pgs_scratch_pool *pool, void (*release)(void *buffer))
{
	unsigned i;
	for (i = 0; i < pool->count; i++)
		release(pool->retired[i].buffer);
	pool->count = 0;
}
