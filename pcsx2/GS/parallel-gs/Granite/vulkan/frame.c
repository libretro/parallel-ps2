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


/* A device frame context: see frame.h. MSVC C89. */

#include <stdlib.h>
#include <string.h>

#include "frame.h"
#include "../util/logging.h"

/* (a type's alignment, in C89) */
#define GRANITE_FRAME_ALIGNOF(type) offsetof(struct { char c; type t; }, t)

void granite_handed_back_init(granite_handed_back *h)
{
	granite_deferred_list_init(&h->framebuffers, sizeof(VkFramebuffer), GRANITE_FRAME_ALIGNOF(VkFramebuffer));
	granite_deferred_list_init(&h->image_views, sizeof(VkImageView), GRANITE_FRAME_ALIGNOF(VkImageView));
	granite_deferred_list_init(&h->buffer_views, sizeof(VkBufferView), GRANITE_FRAME_ALIGNOF(VkBufferView));
	granite_deferred_list_init(&h->images, sizeof(granite_retired_image), GRANITE_FRAME_ALIGNOF(granite_retired_image));
	granite_deferred_list_init(&h->buffers, sizeof(granite_retired_buffer),
	                           GRANITE_FRAME_ALIGNOF(granite_retired_buffer));
	granite_deferred_list_init(&h->descriptor_pools, sizeof(VkDescriptorPool), GRANITE_FRAME_ALIGNOF(VkDescriptorPool));
	granite_deferred_list_init(&h->recycled_semaphores, sizeof(VkSemaphore), GRANITE_FRAME_ALIGNOF(VkSemaphore));
	granite_deferred_list_init(&h->semaphores, sizeof(VkSemaphore), GRANITE_FRAME_ALIGNOF(VkSemaphore));
}

void granite_handed_back_free(granite_handed_back *h)
{
	granite_deferred_list_free(&h->framebuffers);
	granite_deferred_list_free(&h->image_views);
	granite_deferred_list_free(&h->buffer_views);
	granite_deferred_list_free(&h->images);
	granite_deferred_list_free(&h->buffers);
	granite_deferred_list_free(&h->descriptor_pools);
	granite_deferred_list_free(&h->recycled_semaphores);
	granite_deferred_list_free(&h->semaphores);
}

static void granite_retired_init(granite_retired *r)
{
	r->head = NULL;
	r->tail = &r->head;
}

/* (room for @capacity values of @size made up front) */
static int granite_frame_array_init(void **array, size_t *capacity, size_t size, size_t count)
{
	*array = malloc(size * count);
	*capacity = *array ? count : 0;
	return *array != NULL;
}

static int granite_frame_array_push(void **array, size_t *count, size_t *capacity, size_t size, const void *value)
{
	if (*count == *capacity)
	{
		const size_t grown = *capacity ? *capacity * 2 : 16;
		void *p = realloc(*array, grown * size);
		if (!p)
			return 0;
		*array = p;
		*capacity = grown;
	}
	memcpy((uint8_t *)*array + *count * size, value, size);
	(*count)++;
	return 1;
}

int granite_frame_init(granite_frame *frame, const granite_frame_device *dev, unsigned index, unsigned num_threads,
	const uint32_t *family_indices, const VkSemaphore *timeline_semaphores)
{
	const struct VulkanDeviceTable *table = dev->table;
	int ok = 1;
	unsigned i, j;
	void *array;

	memset(frame, 0, sizeof(*frame));
	frame->dev = dev;
	frame->index = index;
	frame->num_cmd_pools = num_threads;
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
	{
		frame->timeline_semaphores[i] = timeline_semaphores[i];
		frame->cmd_pools[i] = (granite_command_pool *)calloc(num_threads, sizeof(granite_command_pool));
		if (!frame->cmd_pools[i])
		{
			pgs_log(3, "Failed to allocate the frame's command pools.\n");
			ok = 0;
			continue;
		}
		for (j = 0; j < num_threads; j++)
			granite_command_pool_init(&frame->cmd_pools[i][j], dev->device, family_indices[i],
			                          table->vkCreateCommandPool, table->vkDestroyCommandPool,
			                          table->vkAllocateCommandBuffers, table->vkFreeCommandBuffers,
			                          table->vkResetCommandPool, table->vkTrimCommandPool);
	}

	/* What a frame hands back when it retires, with room for a busy
	 * frame's worth: draining into these during play never grows them */
	if (!granite_block_list_init(&frame->ubo_blocks, 64) || !granite_block_list_init(&frame->staging_blocks, 256))
	{
		pgs_log(3, "No room for a frame's upload blocks.\n");
		ok = 0;
	}
	ok &= granite_frame_array_init(&array, &frame->fences_capacity, sizeof(VkFence), 64);
	frame->fences = (VkFence *)array;
	ok &= granite_frame_array_init(&array, &frame->recycled_semaphores_capacity, sizeof(VkSemaphore), 64);
	frame->recycled_semaphores = (VkSemaphore *)array;

	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
	{
		ok &= granite_frame_array_init(&array, &frame->submissions_capacity[i], sizeof(VkCommandBuffer), 64);
		frame->submissions[i] = (VkCommandBuffer *)array;
	}

	granite_retired_init(&frame->framebuffers);
	granite_retired_init(&frame->image_views);
	granite_retired_init(&frame->buffer_views);
	granite_retired_init(&frame->images);
	granite_retired_init(&frame->buffers);
	granite_retired_init(&frame->descriptor_pools);
	granite_retired_init(&frame->handed_back_semaphores);
	granite_retired_init(&frame->semaphores);
	return ok;
}

/* A list taken whole and linked after what the frame has already: its
 * nodes, not copies of their values. */
static void granite_frame_take(granite_deferred_list *list, granite_retired *retired)
{
	granite_deferred_node *n = granite_deferred_list_take(list);
	if (!n)
		return;
	*retired->tail = n;
	while (n->next)
		n = n->next;
	retired->tail = &n->next;
}

void granite_frame_drain(granite_frame *frame)
{
	granite_handed_back *h = frame->dev->handed_back;
	granite_frame_take(&h->framebuffers, &frame->framebuffers);
	granite_frame_take(&h->image_views, &frame->image_views);
	granite_frame_take(&h->buffer_views, &frame->buffer_views);
	granite_frame_take(&h->images, &frame->images);
	granite_frame_take(&h->buffers, &frame->buffers);
	granite_frame_take(&h->descriptor_pools, &frame->descriptor_pools);
	granite_frame_take(&h->recycled_semaphores, &frame->handed_back_semaphores);
	granite_frame_take(&h->semaphores, &frame->semaphores);
}

int granite_frame_wait(granite_frame *frame, uint64_t timeout)
{
	const granite_frame_device *dev = frame->dev;
	int has_timeline = 1;
	size_t k;
	unsigned i;

	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		if (frame->timeline_semaphores[i] == VK_NULL_HANDLE)
			has_timeline = 0;

	if (dev->timeline && has_timeline)
	{
		VkSemaphoreWaitInfo info;
		VkSemaphore sems[GRANITE_QUEUE_COUNT];
		uint64_t values[GRANITE_QUEUE_COUNT];
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
		for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		{
			if (frame->timeline_fences[i])
			{
				sems[info.semaphoreCount] = frame->timeline_semaphores[i];
				values[info.semaphoreCount] = frame->timeline_fences[i];
				info.semaphoreCount++;
			}
		}
		if (info.semaphoreCount)
		{
			info.pSemaphores = sems;
			info.pValues = values;
			if (dev->table->vkWaitSemaphores(dev->device, &info, timeout) != VK_SUCCESS)
				return 0;
		}
	}

	/* (with timeline semaphores these are never there, or only for
	 * swapchain maintenance) */
	if (frame->num_fences)
	{
		if (dev->table->vkWaitForFences(dev->device, (uint32_t)frame->num_fences, frame->fences, VK_TRUE, timeout) !=
		    VK_SUCCESS)
			return 0;
		dev->table->vkResetFences(dev->device, (uint32_t)frame->num_fences, frame->fences);
		for (k = 0; k < frame->num_fences; k++)
			granite_sync_pool_recycle_fence(dev->sync, frame->fences[k]);
		frame->num_fences = 0;
	}
	return 1;
}

/* Each node's value to the frame's handler, in the order taken, the node
 * given back. */
typedef void (*granite_frame_retire_fn)(const granite_frame_device *dev, void *value);

static void granite_frame_retire(const granite_frame_device *dev, granite_deferred_list *list,
	granite_retired *retired, granite_frame_retire_fn fn)
{
	granite_deferred_node *n = retired->head;
	while (n)
	{
		granite_deferred_node *next = n->next;
		fn(dev, granite_deferred_list_value(list, n));
		granite_deferred_list_release(list, n);
		n = next;
	}
	granite_retired_init(retired);
}

static void granite_frame_destroy_framebuffer(const granite_frame_device *dev, void *value)
{
	dev->table->vkDestroyFramebuffer(dev->device, *(VkFramebuffer *)value, NULL);
}
static void granite_frame_destroy_image_view(const granite_frame_device *dev, void *value)
{
	dev->table->vkDestroyImageView(dev->device, *(VkImageView *)value, NULL);
}
static void granite_frame_destroy_buffer_view(const granite_frame_device *dev, void *value)
{
	dev->table->vkDestroyBufferView(dev->device, *(VkBufferView *)value, NULL);
}
static void granite_frame_destroy_image(const granite_frame_device *dev, void *value)
{
	granite_device_allocator_destroy_image(dev->memory, (granite_retired_image *)value);
}
static void granite_frame_destroy_buffer(const granite_frame_device *dev, void *value)
{
	granite_device_allocator_destroy_buffer(dev->memory, (granite_retired_buffer *)value);
}
static void granite_frame_destroy_semaphore(const granite_frame_device *dev, void *value)
{
	dev->table->vkDestroySemaphore(dev->device, *(VkSemaphore *)value, NULL);
}
static void granite_frame_destroy_descriptor_pool(const granite_frame_device *dev, void *value)
{
	dev->table->vkDestroyDescriptorPool(dev->device, *(VkDescriptorPool *)value, NULL);
}
static void granite_frame_recycle_semaphore(const granite_frame_device *dev, void *value)
{
	granite_sync_pool_recycle_semaphore(dev->sync, *(VkSemaphore *)value);
}

void granite_frame_begin(granite_frame *frame)
{
	const granite_frame_device *dev = frame->dev;
	granite_handed_back *h = dev->handed_back;
	size_t k;
	unsigned i, j;

	granite_frame_wait(frame, UINT64_MAX);

	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		if (frame->cmd_pools[i])
			for (j = 0; j < frame->num_cmd_pools; j++)
				granite_command_pool_begin(&frame->cmd_pools[i][j]);

	granite_block_list_recycle(&frame->ubo_blocks, dev->ubo);
	granite_block_list_recycle(&frame->staging_blocks, dev->staging);

	granite_frame_retire(dev, &h->framebuffers, &frame->framebuffers, granite_frame_destroy_framebuffer);
	granite_frame_retire(dev, &h->image_views, &frame->image_views, granite_frame_destroy_image_view);
	granite_frame_retire(dev, &h->buffer_views, &frame->buffer_views, granite_frame_destroy_buffer_view);
	granite_frame_retire(dev, &h->images, &frame->images, granite_frame_destroy_image);
	granite_frame_retire(dev, &h->buffers, &frame->buffers, granite_frame_destroy_buffer);
	granite_frame_retire(dev, &h->semaphores, &frame->semaphores, granite_frame_destroy_semaphore);
	granite_frame_retire(dev, &h->descriptor_pools, &frame->descriptor_pools, granite_frame_destroy_descriptor_pool);
	for (k = 0; k < frame->num_recycled_semaphores; k++)
		granite_sync_pool_recycle_semaphore(dev->sync, frame->recycled_semaphores[k]);
	frame->num_recycled_semaphores = 0;
	granite_frame_retire(dev, &h->recycled_semaphores, &frame->handed_back_semaphores,
	                     granite_frame_recycle_semaphore);
}

void granite_frame_trim(granite_frame *frame)
{
	unsigned i, j;
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		if (frame->cmd_pools[i])
			for (j = 0; j < frame->num_cmd_pools; j++)
				granite_command_pool_trim(&frame->cmd_pools[i][j]);
}

int granite_frame_push_fence(granite_frame *frame, VkFence fence)
{
	void *array = frame->fences;
	const int ok = granite_frame_array_push(&array, &frame->num_fences, &frame->fences_capacity, sizeof(fence), &fence);
	frame->fences = (VkFence *)array;
	if (!ok)
	{
		/* (no room: waited on now) */
		const granite_frame_device *dev = frame->dev;
		dev->table->vkWaitForFences(dev->device, 1, &fence, VK_TRUE, UINT64_MAX);
		dev->table->vkResetFences(dev->device, 1, &fence);
		granite_sync_pool_recycle_fence(dev->sync, fence);
	}
	return ok;
}

int granite_frame_push_recycled_semaphore(granite_frame *frame, VkSemaphore semaphore)
{
	void *array = frame->recycled_semaphores;
	const int ok = granite_frame_array_push(&array, &frame->num_recycled_semaphores,
	                                        &frame->recycled_semaphores_capacity, sizeof(semaphore), &semaphore);
	frame->recycled_semaphores = (VkSemaphore *)array;
	if (!ok) /* (no room: the semaphore is let go instead, the waits it was for done) */
		frame->dev->table->vkDestroySemaphore(frame->dev->device, semaphore, NULL);
	return ok;
}

int granite_frame_push_submission(granite_frame *frame, unsigned queue, VkCommandBuffer cmd)
{
	void *array = frame->submissions[queue];
	const int ok = granite_frame_array_push(&array, &frame->num_submissions[queue], &frame->submissions_capacity[queue],
	                                        sizeof(cmd), &cmd);
	frame->submissions[queue] = (VkCommandBuffer *)array;
	if (!ok)
		pgs_log(3, "No room for a submission's command buffer.\n");
	return ok;
}

void granite_frame_deinit(granite_frame *frame)
{
	unsigned i, j;

	/* Anything handed back since the last drain, from the caches torn
	 * down after the device's own destructor, is deleted here. */
	granite_frame_drain(frame);
	granite_frame_begin(frame);
	granite_block_list_free(&frame->ubo_blocks);
	granite_block_list_free(&frame->staging_blocks);
	free(frame->fences);
	free(frame->recycled_semaphores);
	frame->fences = NULL;
	frame->recycled_semaphores = NULL;
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
	{
		free(frame->submissions[i]);
		frame->submissions[i] = NULL;
	}
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
	{
		if (!frame->cmd_pools[i])
			continue;
		for (j = 0; j < frame->num_cmd_pools; j++)
			granite_command_pool_deinit(&frame->cmd_pools[i][j]);
		free(frame->cmd_pools[i]);
		frame->cmd_pools[i] = NULL;
	}
}
