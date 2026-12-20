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


#ifndef GRANITE_BUFFER_BLOCK_H
#define GRANITE_BUFFER_BLOCK_H

#include <stddef.h>
#include <stdint.h>
#include "vulkan_headers.h"
#include "buffer_pool.h"

/* The blocks command buffers carve their constant data and staging from
 * (buffer_block.c, was BufferBlock and Device::request_block): a block
 * holds a reference to its buffer and its mapping; a full one is given
 * back to the frame (kept by its pool when the frame is done, if there
 * is room) and a new one taken from the pool or made. What needs the
 * device comes through granite_block_host. */

struct granite_buffer_handle;
struct granite_buffer_info;

typedef struct granite_buffer_block
{
	struct granite_buffer_handle *buffer; /* a reference held; NULL for none */
	VkDeviceSize offset;
	VkDeviceSize alignment;
	VkDeviceSize size;
	uint8_t *mapped;
} granite_buffer_block;

/* Room carved from a block: where to write it, and where it is. */
typedef struct granite_block_allocation
{
	uint8_t *host;
	const struct granite_buffer_handle *buffer;
	VkDeviceSize offset;
	VkDeviceSize padded_size;
} granite_block_allocation;

/* A frame's blocks given back, kept by their pool when the frame is done. */
typedef struct granite_block_list
{
	granite_buffer_block *blocks;
	size_t count, capacity;
} granite_block_list;

typedef struct granite_block_host
{
	/* a new buffer (its reference the caller's), named for captures */
	struct granite_buffer_handle *(*create)(void *user, const struct granite_buffer_info *info);
	/* mapped for writing, NULL where it cannot be; and unmapped */
	void *(*map)(void *user, struct granite_buffer_handle *buffer);
	void (*unmap)(void *user, struct granite_buffer_handle *buffer);
	void *user;
} granite_block_host;

#ifdef __cplusplus
extern "C" {
#endif

/* @size bytes of @block: 1 and *@out, or 0 when they do not fit. */
int granite_buffer_block_allocate(granite_buffer_block *block, VkDeviceSize size, granite_block_allocation *out);

/* @block replaced (unmapped, given back: kept by @pool if it was never
 * carved from, else to @recycle until the frame is done) by a new one of
 * at least @size from @pool, or by none for @size 0. 0 when @recycle had
 * no room to be had (the block let go instead). */
int granite_buffer_block_request(const granite_block_host *host, granite_buffer_block *block, VkDeviceSize size,
	granite_buffer_pool *pool, granite_block_list *recycle);

/* @block kept by @pool if there is room, else let go; emptied. */
void granite_buffer_block_recycle(granite_buffer_pool *pool, granite_buffer_block *block);

/* Room for @capacity blocks made up front. 0 when it cannot be had. */
int granite_block_list_init(granite_block_list *list, size_t capacity);
/* The frame done: each block kept by @pool or let go, the list emptied. */
void granite_block_list_recycle(granite_block_list *list, granite_buffer_pool *pool);
/* Each block let go, the list emptied (a reset). */
void granite_block_list_clear(granite_block_list *list);
/* The blocks let go and the room. */
void granite_block_list_free(granite_block_list *list);

#ifdef __cplusplus
}
#endif

#endif
