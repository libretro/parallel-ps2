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

/* The device's upload blocks (buffer_pool.h). */

#include <stdlib.h>
#include <string.h>

#include "buffer_pool.h"

void granite_buffer_pool_init(granite_buffer_pool *pool, VkDeviceSize block_size, VkDeviceSize alignment,
	VkBufferUsageFlags usage)
{
	pool->block_size = block_size;
	pool->alignment  = alignment;
	pool->usage      = usage;
}

int granite_buffer_pool_set_max_retained_blocks(granite_buffer_pool *pool, size_t max_blocks)
{
	if (max_blocks > pool->capacity)
	{
		granite_retained_block *const blocks =
			(granite_retained_block *)realloc(pool->blocks, max_blocks * sizeof(*blocks));
		if (!blocks)
			return 0;
		pool->blocks   = blocks;
		pool->capacity = max_blocks;
	}
	pool->max_retained_blocks = max_blocks;
	return 1;
}

void granite_buffer_pool_deinit(granite_buffer_pool *pool)
{
	free(pool->blocks);
	pool->blocks         = NULL;
	pool->count          = 0;
	pool->capacity       = 0;
	pool->retained_bytes = 0;
}

void *granite_buffer_pool_take(granite_buffer_pool *pool, VkDeviceSize minimum_size, VkDeviceSize *size)
{
	size_t i;
	for (i = pool->count; i-- > 0;)
	{
		void *buffer;
		if (pool->blocks[i].size < minimum_size)
			continue;
		if (minimum_size <= pool->block_size && pool->blocks[i].size != pool->block_size)
			continue;
		buffer = pool->blocks[i].buffer;
		*size  = pool->blocks[i].size;
		/* (the last one takes its place) */
		pool->blocks[i] = pool->blocks[--pool->count];
		pool->retained_bytes -= *size;
		return buffer;
	}
	*size = minimum_size > pool->block_size ? minimum_size : pool->block_size;
	return NULL;
}

int granite_buffer_pool_keep(granite_buffer_pool *pool, void *buffer, VkDeviceSize size)
{
	if (pool->count < pool->max_retained_blocks
		&& pool->retained_bytes + size <= (VkDeviceSize)pool->max_retained_blocks * pool->block_size)
	{
		pool->retained_bytes += size;
		pool->blocks[pool->count].buffer = buffer;
		pool->blocks[pool->count].size   = size;
		pool->count++;
		return 1;
	}
	return 0;
}

void granite_buffer_pool_clear(granite_buffer_pool *pool, void (*release)(void *ctx, void *buffer), void *ctx)
{
	size_t i;
	/* (count and bytes cleared first: release may come back to the pool) */
	const size_t count = pool->count;
	pool->count          = 0;
	pool->retained_bytes = 0;
	for (i = 0; i < count; i++)
		release(ctx, pool->blocks[i].buffer);
}

int granite_buffer_block_carve(VkDeviceSize *offset, VkDeviceSize alignment, VkDeviceSize size,
	VkDeviceSize allocate_size, VkDeviceSize *allocated_offset)
{
	const VkDeviceSize aligned = (*offset + alignment - 1) & ~(alignment - 1);
	if (aligned + allocate_size > size)
		return 0;
	*allocated_offset = aligned;
	*offset           = aligned + allocate_size;
	return 1;
}
