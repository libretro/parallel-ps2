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


/* The blocks command buffers carve their constant data and staging from:
 * see buffer_block.h. MSVC C89. */

#include <stdlib.h>
#include <string.h>

#include "buffer_block.h"
#include "buffer_create.h"
#include "memory_select.h"

int granite_buffer_block_allocate(granite_buffer_block *block, VkDeviceSize size, granite_block_allocation *out)
{
	VkDeviceSize at;
	if (!block->buffer || !granite_buffer_block_carve(&block->offset, block->alignment, block->size, size, &at))
	{
		memset(out, 0, sizeof(*out));
		return 0;
	}
	out->host = block->mapped + at;
	out->buffer = block->buffer;
	out->offset = at;
	out->padded_size = size;
	return 1;
}

void granite_buffer_block_recycle(granite_buffer_pool *pool, granite_buffer_block *block)
{
	/* (kept: the pool takes the block's reference) */
	if (!granite_buffer_pool_keep(pool, block->buffer, block->size))
		granite_buffer_release(block->buffer);
	memset(block, 0, sizeof(*block));
}

static int granite_block_list_push(granite_block_list *list, const granite_buffer_block *block)
{
	if (list->count == list->capacity)
	{
		const size_t capacity = list->capacity ? 2 * list->capacity : 16;
		granite_buffer_block *blocks = (granite_buffer_block *)realloc(list->blocks, capacity * sizeof(*blocks));
		if (!blocks)
			return 0;
		list->blocks = blocks;
		list->capacity = capacity;
	}
	list->blocks[list->count++] = *block;
	return 1;
}

int granite_buffer_block_request(const granite_block_host *host, granite_buffer_block *block, VkDeviceSize size,
	granite_buffer_pool *pool, granite_block_list *recycle)
{
	int ok = 1;

	if (block->mapped)
	{
		host->unmap(host->user, block->buffer);
		block->mapped = NULL;
	}

	/* A block larger than the pool's goes back as well: the pool keeps
	 * what fits its budget. One never carved from goes back now, one in
	 * use when the frame is done; a smaller one is let go. */
	if (block->buffer)
	{
		if (block->size < pool->block_size)
			granite_buffer_release(block->buffer);
		else if (block->offset == 0)
			granite_buffer_block_recycle(pool, block);
		else if (!granite_block_list_push(recycle, block))
		{
			granite_buffer_release(block->buffer);
			ok = 0;
		}
	}
	memset(block, 0, sizeof(*block));

	if (size)
	{
		VkDeviceSize block_size;
		struct granite_buffer_handle *buffer =
			(struct granite_buffer_handle *)granite_buffer_pool_take(pool, size, &block_size);
		if (!buffer)
		{
			struct granite_buffer_info info;
			memset(&info, 0, sizeof(info));
			info.domain = (pool->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0 ? GRANITE_BUFFER_DOMAIN_HOST :
			              GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST;
			info.size = block_size;
			info.usage = pool->usage;
			buffer = host->create(host->user, &info);
		}
		block->buffer = buffer;
		/* (mapped where the memory is host visible) */
		block->mapped = buffer ? (uint8_t *)host->map(host->user, buffer) : NULL;
		block->offset = 0;
		block->alignment = pool->alignment;
		block->size = block_size;
	}
	return ok;
}

int granite_block_list_init(granite_block_list *list, size_t capacity)
{
	memset(list, 0, sizeof(*list));
	if (!capacity)
		return 1;
	list->blocks = (granite_buffer_block *)malloc(capacity * sizeof(*list->blocks));
	if (!list->blocks)
		return 0;
	list->capacity = capacity;
	return 1;
}

void granite_block_list_recycle(granite_block_list *list, granite_buffer_pool *pool)
{
	size_t i;
	for (i = 0; i < list->count; i++)
		granite_buffer_block_recycle(pool, &list->blocks[i]);
	list->count = 0;
}

void granite_block_list_clear(granite_block_list *list)
{
	size_t i;
	for (i = 0; i < list->count; i++)
		granite_buffer_release(list->blocks[i].buffer);
	list->count = 0;
}

void granite_block_list_free(granite_block_list *list)
{
	granite_block_list_clear(list);
	free(list->blocks);
	memset(list, 0, sizeof(*list));
}
