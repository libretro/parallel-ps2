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


#ifndef GRANITE_FRAME_H
#define GRANITE_FRAME_H

/* A device frame context (frame.c, was Device::PerFrame and
 * Device::Deferred): what any thread hands back for deletion or
 * recycling, pushed without a lock and filed into the current frame when
 * the frame advances; and each frame's command pools, timeline values,
 * fences, upload blocks and what was handed back, waited on and retired
 * when the frame comes round again. MSVC C89. */

#include <stddef.h>
#include <stdint.h>
#include "vulkan_headers.h"
#include "deferred_list.h"
#include "queue_plan.h"
#include "buffer_block.h"
#include "cmd_pool.h"
#include "sync_pool.h"
#include "memory_allocator.h"

struct VulkanDeviceTable;

#ifdef __cplusplus
extern "C" {
#endif

/* What any thread hands back: each list holding values of one type. */
typedef struct granite_handed_back
{
	granite_deferred_list framebuffers;       /* VkFramebuffer */
	granite_deferred_list image_views;        /* VkImageView */
	granite_deferred_list buffer_views;       /* VkBufferView */
	granite_deferred_list images;             /* granite_retired_image */
	granite_deferred_list buffers;            /* granite_retired_buffer */
	granite_deferred_list descriptor_pools;   /* VkDescriptorPool */
	granite_deferred_list recycled_semaphores; /* VkSemaphore, for reuse */
	granite_deferred_list semaphores;         /* VkSemaphore, to destroy */
} granite_handed_back;

void granite_handed_back_init(granite_handed_back *h);
void granite_handed_back_free(granite_handed_back *h);

/* A frame's share of a list: its nodes, taken whole, in order. */
typedef struct granite_retired
{
	granite_deferred_node *head;
	granite_deferred_node **tail;
} granite_retired;

/* What a frame works with: the device's. */
typedef struct granite_frame_device
{
	VkDevice device;
	const struct VulkanDeviceTable *table;
	granite_sync_pool *sync;
	granite_device_allocator *memory;
	granite_buffer_pool *ubo;
	granite_buffer_pool *staging;
	granite_handed_back *handed_back;
	int timeline; /* the device waits on timeline semaphores */
} granite_frame_device;

typedef struct granite_frame
{
	const granite_frame_device *dev;
	unsigned index;

	/* a command pool a thread index, a queue (NULL where not made) */
	granite_command_pool *cmd_pools[GRANITE_QUEUE_COUNT];
	unsigned num_cmd_pools;
	VkSemaphore timeline_semaphores[GRANITE_QUEUE_COUNT];
	uint64_t timeline_fences[GRANITE_QUEUE_COUNT];

	granite_block_list ubo_blocks;
	granite_block_list staging_blocks;

	/* fences to wait on and give back, without timeline semaphores */
	VkFence *fences;
	size_t num_fences, fences_capacity;
	/* the waits' own semaphores, pushed on the submitting thread */
	VkSemaphore *recycled_semaphores;
	size_t num_recycled_semaphores, recycled_semaphores_capacity;

	granite_retired framebuffers, image_views, buffer_views, images, buffers, descriptor_pools;
	granite_retired handed_back_semaphores, semaphores;

	/* the command buffers ended and waiting for their queue's next
	 * submission (queue_submit.c) */
	VkCommandBuffer *submissions[GRANITE_QUEUE_COUNT];
	size_t num_submissions[GRANITE_QUEUE_COUNT], submissions_capacity[GRANITE_QUEUE_COUNT];
} granite_frame;

/* @frame made: @num_threads command pools a queue (on @family_indices),
 * the queues' timeline semaphores, and room for a busy frame made up
 * front. 0 if some of it could not be had (the rest is usable). */
int granite_frame_init(granite_frame *frame, const granite_frame_device *dev, unsigned index, unsigned num_threads,
	const uint32_t *family_indices, const VkSemaphore *timeline_semaphores);

/* Everything handed back so far filed into @frame. */
void granite_frame_drain(granite_frame *frame);

/* The frame's work waited on (up to @timeout); its fences given back.
 * 0 when it did not finish in time. */
int granite_frame_wait(granite_frame *frame, uint64_t timeout);

/* The frame come round again: waited on, its command pools reset, its
 * blocks back to the pools, what it holds destroyed or recycled. */
void granite_frame_begin(granite_frame *frame);

/* The command pools' unused memory given back. */
void granite_frame_trim(granite_frame *frame);

/* A fence to wait on and a semaphore to recycle when the frame comes
 * round. 0 when there was no room (the fence waited on at once, the
 * semaphore recycled at once). */
int granite_frame_push_fence(granite_frame *frame, VkFence fence);
int granite_frame_push_recycled_semaphore(granite_frame *frame, VkSemaphore semaphore);

/* An ended command buffer for @queue's next submission. 0 when there was
 * no room (it is not submitted). */
int granite_frame_push_submission(granite_frame *frame, unsigned queue, VkCommandBuffer cmd);

/* @frame torn down: what was handed back since filed and retired, then
 * its room and command pools freed. */
void granite_frame_deinit(granite_frame *frame);

#ifdef __cplusplus
}
#endif

#endif
