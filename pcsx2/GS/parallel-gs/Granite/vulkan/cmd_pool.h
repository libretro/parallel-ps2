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

#ifndef GRANITE_COMMAND_POOL_H
#define GRANITE_COMMAND_POOL_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* One thread's command buffers for one queue in one frame: a transient
 * VkCommandPool and the buffers allocated from it, kept in fixed room
 * and handed out again from the start each time the frame comes round
 * (begin resets the pool). Past the room a buffer is allocated and used
 * once, not kept (logged): the pool frees it when it goes. */
#define GRANITE_COMMAND_POOL_ROOM 256

typedef struct granite_command_pool
{
	VkDevice device;
	PFN_vkAllocateCommandBuffers allocate_command_buffers;
	PFN_vkFreeCommandBuffers free_command_buffers;
	PFN_vkResetCommandPool reset_command_pool;
	PFN_vkTrimCommandPool trim_command_pool;
	PFN_vkDestroyCommandPool destroy_command_pool;
	VkCommandPool pool;
	/* buffers kept, buffers handed out since begin (counting those past
	 * the room) */
	unsigned count, index;
	VkCommandBuffer buffers[GRANITE_COMMAND_POOL_ROOM];
} granite_command_pool;

#ifdef __cplusplus
extern "C" {
#endif

/* No VkCommandPool for VK_QUEUE_FAMILY_IGNORED (a queue the device has
 * not): begin and trim do nothing then. */
void granite_command_pool_init(granite_command_pool *p, VkDevice device, uint32_t queue_family_index,
                               PFN_vkCreateCommandPool create_command_pool,
                               PFN_vkDestroyCommandPool destroy_command_pool,
                               PFN_vkAllocateCommandBuffers allocate_command_buffers,
                               PFN_vkFreeCommandBuffers free_command_buffers,
                               PFN_vkResetCommandPool reset_command_pool,
                               PFN_vkTrimCommandPool trim_command_pool);
/* Frees the buffers and the pool; nothing for one all zero. */
void granite_command_pool_deinit(granite_command_pool *p);

/* The frame's work on the last round is done: the pool is reset and its
 * buffers handed out again from the first. */
void granite_command_pool_begin(granite_command_pool *p);
/* Gives the pool's memory back: every buffer freed, none kept. */
void granite_command_pool_trim(granite_command_pool *p);
/* A primary command buffer to record, VK_NULL_HANDLE when one cannot be
 * allocated. */
VkCommandBuffer granite_command_pool_request(granite_command_pool *p);

#ifdef __cplusplus
}
#endif

#endif
