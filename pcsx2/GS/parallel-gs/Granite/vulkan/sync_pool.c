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

#include <stddef.h>

#include "sync_pool.h"

/* Granite's log (logging.hpp), the frontend's from any thread. */
void pgs_log(int level, const char *fmt, ...);

void granite_sync_pool_init(granite_sync_pool *pool, VkDevice device, PFN_vkCreateFence create_fence,
                            PFN_vkDestroyFence destroy_fence, PFN_vkCreateSemaphore create_semaphore,
                            PFN_vkDestroySemaphore destroy_semaphore)
{
	pool->device = device;
	pool->create_fence = create_fence;
	pool->destroy_fence = destroy_fence;
	pool->create_semaphore = create_semaphore;
	pool->destroy_semaphore = destroy_semaphore;
	pool->fence_count = 0;
	pool->semaphore_count = 0;
}

void granite_sync_pool_deinit(granite_sync_pool *pool)
{
	unsigned i;
	for (i = 0; i < pool->fence_count; i++)
		pool->destroy_fence(pool->device, pool->fences[i], NULL);
	for (i = 0; i < pool->semaphore_count; i++)
		pool->destroy_semaphore(pool->device, pool->semaphores[i], NULL);
	pool->fence_count = 0;
	pool->semaphore_count = 0;
}

VkFence granite_sync_pool_fence(granite_sync_pool *pool)
{
	VkFenceCreateInfo info;
	VkFence fence = VK_NULL_HANDLE;
	if (pool->fence_count)
		return pool->fences[--pool->fence_count];
	info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	info.pNext = NULL;
	info.flags = 0;
	if (pool->create_fence(pool->device, &info, NULL, &fence) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to create fence.\n");
		fence = VK_NULL_HANDLE;
	}
	return fence;
}

void granite_sync_pool_recycle_fence(granite_sync_pool *pool, VkFence fence)
{
	if (fence == VK_NULL_HANDLE)
		return;
	if (pool->fence_count < GRANITE_SYNC_POOL_ROOM)
		pool->fences[pool->fence_count++] = fence;
	else
		pool->destroy_fence(pool->device, fence, NULL);
}

VkSemaphore granite_sync_pool_semaphore(granite_sync_pool *pool)
{
	VkSemaphoreCreateInfo info;
	VkSemaphore semaphore = VK_NULL_HANDLE;
	if (pool->semaphore_count)
		return pool->semaphores[--pool->semaphore_count];
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	info.pNext = NULL;
	info.flags = 0;
	if (pool->create_semaphore(pool->device, &info, NULL, &semaphore) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to create semaphore.\n");
		semaphore = VK_NULL_HANDLE;
	}
	return semaphore;
}

void granite_sync_pool_recycle_semaphore(granite_sync_pool *pool, VkSemaphore semaphore)
{
	if (semaphore == VK_NULL_HANDLE)
		return;
	if (pool->semaphore_count < GRANITE_SYNC_POOL_ROOM)
		pool->semaphores[pool->semaphore_count++] = semaphore;
	else
		pool->destroy_semaphore(pool->device, semaphore, NULL);
}
