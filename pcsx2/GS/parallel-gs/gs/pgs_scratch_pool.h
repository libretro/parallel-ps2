/* SPDX-License-Identifier: LGPL-3.0+ */

/* Scratch buffers filled up and set aside (pgs_scratch_pool.c), each with
 * the timeline value whose signal says the GPU is done with it: the next
 * scratch of its kind takes one rather than a new buffer. Buffers are the
 * host's (a Vulkan::Buffer), each pointer one reference that the host's
 * release drops. */

#ifndef PGS_SCRATCH_POOL_H_
#define PGS_SCRATCH_POOL_H_

#include <stdint.h>

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* The most a pool can keep; each keeps up to its own most, past which
 * the oldest goes */
#define PGS_SCRATCH_POOL_ROOM 8

typedef struct pgs_retired_scratch
{
	void *buffer;
	uint64_t size;
	/* the buffer's memory domain: a scratch takes only its own */
	uint32_t kind;
	/* UINT64_MAX until a submission carries a value */
	uint64_t release_value;
} pgs_retired_scratch;

typedef struct pgs_scratch_pool
{
	pgs_retired_scratch retired[PGS_SCRATCH_POOL_ROOM];
	unsigned count, max;
} pgs_scratch_pool;

/* An empty pool keeping up to @max (1 to PGS_SCRATCH_POOL_ROOM) */
void pgs_scratch_pool_init(pgs_scratch_pool *pool, unsigned max);

/* @buffer (@size bytes, of @kind; its reference the pool's now) set
 * aside, the oldest released first when the pool is full */
void pgs_scratch_pool_retire(pgs_scratch_pool *pool, void *buffer, uint64_t size, uint32_t kind,
	void (*release)(void *buffer));
/* A buffer of @kind and at least @size bytes the GPU is done with (the
 * submissions up to @done are), its reference the caller's; the last set
 * aside takes its place. NULL for none. */
void *pgs_scratch_pool_take(pgs_scratch_pool *pool, uint64_t size, uint32_t kind, uint64_t done);
/* A submission carrying @value: the GPU is done with every buffer set
 * aside since the last one when it signals */
void pgs_scratch_pool_release(pgs_scratch_pool *pool, uint64_t value);
/* Every buffer released */
void pgs_scratch_pool_clear(pgs_scratch_pool *pool, void (*release)(void *buffer));

#ifdef __cplusplus
}
}
#endif

#endif
