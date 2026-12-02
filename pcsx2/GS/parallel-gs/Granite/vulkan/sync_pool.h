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

#ifndef GRANITE_SYNC_POOL_H
#define GRANITE_SYNC_POOL_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* The device's unsignalled binary semaphores and fences, handed back
 * once waited on and handed out again. Each kind keeps up to ROOM; one
 * handed back past that is destroyed, and one asked for with none kept
 * is created. Not thread-safe: the device's lock is held around it. */
#define GRANITE_SYNC_POOL_ROOM 64

typedef struct granite_sync_pool
{
	VkDevice device;
	PFN_vkCreateFence create_fence;
	PFN_vkDestroyFence destroy_fence;
	PFN_vkCreateSemaphore create_semaphore;
	PFN_vkDestroySemaphore destroy_semaphore;
	unsigned fence_count, semaphore_count;
	VkFence fences[GRANITE_SYNC_POOL_ROOM];
	VkSemaphore semaphores[GRANITE_SYNC_POOL_ROOM];
} granite_sync_pool;

#ifdef __cplusplus
extern "C" {
#endif

void granite_sync_pool_init(granite_sync_pool *pool, VkDevice device, PFN_vkCreateFence create_fence,
                            PFN_vkDestroyFence destroy_fence, PFN_vkCreateSemaphore create_semaphore,
                            PFN_vkDestroySemaphore destroy_semaphore);
/* Destroys what it keeps; nothing for one never set up (all zero). */
void granite_sync_pool_deinit(granite_sync_pool *pool);

/* An unsignalled fence, VK_NULL_HANDLE when one cannot be made. */
VkFence granite_sync_pool_fence(granite_sync_pool *pool);
/* A fence reset unsignalled, to be handed out again. */
void granite_sync_pool_recycle_fence(granite_sync_pool *pool, VkFence fence);

/* An unsignalled binary semaphore, VK_NULL_HANDLE when one cannot be
 * made. */
VkSemaphore granite_sync_pool_semaphore(granite_sync_pool *pool);
/* A semaphore waited on, to be handed out again; VK_NULL_HANDLE is
 * ignored. */
void granite_sync_pool_recycle_semaphore(granite_sync_pool *pool, VkSemaphore semaphore);

#ifdef __cplusplus
}
#endif

#endif
