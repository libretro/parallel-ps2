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

#ifndef GRANITE_BUFFER_POOL_H
#define GRANITE_BUFFER_POOL_H

#include <stddef.h>
#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* The blocks the device's uniform and staging uploads are carved from
 * (buffer_pool.c): which kept block a request is given, which given back
 * are kept, and the carving itself. The buffers are the caller's, held
 * here as opaque pointers with a reference each: one taken out comes with
 * its reference, one kept takes the caller's. */

typedef struct granite_retained_block
{
	void *buffer;
	VkDeviceSize size;
} granite_retained_block;

typedef struct granite_buffer_pool
{
	VkDeviceSize block_size;
	VkDeviceSize alignment;
	VkBufferUsageFlags usage;
	size_t max_retained_blocks;
	/* The blocks kept, any size: one larger than block_size (a host
	 * upload bigger than a block takes one of its own) comes back for
	 * the next request it fits, within max_retained_blocks blocks'
	 * worth of bytes. */
	VkDeviceSize retained_bytes;
	granite_retained_block *blocks;
	size_t count, capacity;
} granite_buffer_pool;

#ifdef __cplusplus
extern "C" {
#endif

void granite_buffer_pool_init(granite_buffer_pool *pool, VkDeviceSize block_size, VkDeviceSize alignment,
	VkBufferUsageFlags usage);
/* How many blocks it may keep; room for that many made now, so that
 * giving a block back never allocates. 0 when the room could not be
 * made (the old room and limit kept). */
int granite_buffer_pool_set_max_retained_blocks(granite_buffer_pool *pool, size_t max_blocks);
/* The room given back. Every kept block must have been cleared first
 * (granite_buffer_pool_clear). */
void granite_buffer_pool_deinit(granite_buffer_pool *pool);

/* A kept block for a request of minimum_size: the newest that fits, and
 * only a plain one (block_size) for a request that a plain one holds.
 * With none, NULL, and *size what to make: block_size or minimum_size if
 * larger. Either way *size is the block's size. */
void *granite_buffer_pool_take(granite_buffer_pool *pool, VkDeviceSize minimum_size, VkDeviceSize *size);
/* A block given back (size at least block_size): kept, taking the
 * reference (1), when there is room in count and bytes; else 0, and the
 * caller drops it. */
int granite_buffer_pool_keep(granite_buffer_pool *pool, void *buffer, VkDeviceSize size);
/* Empties the pool, handing each kept block's buffer and reference to
 * release, oldest first: how a reset drops them. */
void granite_buffer_pool_clear(granite_buffer_pool *pool, void (*release)(void *ctx, void *buffer), void *ctx);

/* Carves allocate_size bytes, aligned, from a block of size whose next
 * free byte is *offset: 1 and the place in *allocated_offset (then
 * *offset moves past it), 0 when it does not fit (*offset kept). */
int granite_buffer_block_carve(VkDeviceSize *offset, VkDeviceSize alignment, VkDeviceSize size,
	VkDeviceSize allocate_size, VkDeviceSize *allocated_offset);

#ifdef __cplusplus
}
#endif

#endif
