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


/* The device's frame contexts and what goes through them: see
 * device_frames.h. MSVC C89. */

#include <stdlib.h>
#include <string.h>

#include "device_frames.h"
#include "buffer_create.h"
#include "object_cache.h"
#include "../util/logging.h"

int granite_frames_init(granite_frames *f)
{
	int ok;
	memset(f, 0, sizeof(*f));
	granite_handed_back_init(&f->handed_back);
	ok = granite_submitter_init(&f->submitter);
	granite_slot_pool_init(&f->cmdbufs, sizeof(granite_cmdbuf), offsetof(struct { char c; granite_cmdbuf t; }, t));
	retro_atomic_int_init(&f->counter, 0);
	f->drained_ok = retro_eventcount_init(&f->drained) != 0;
	f->num_threads = 1;
	return ok && f->drained_ok;
}

static void granite_frames_unmake(granite_frames *f)
{
	unsigned i;
	for (i = 0; i < f->num_frames; i++)
		granite_frame_deinit(&f->frames[i]);
	free(f->frames);
	f->frames = NULL;
	f->num_frames = 0;
}

void granite_frames_free(granite_frames *f)
{
	granite_submitter_free(&f->submitter);
	granite_frames_unmake(f);
	granite_handed_back_free(&f->handed_back);
	/* (every command buffer given back by now) */
	granite_slot_pool_clear(&f->cmdbufs);
	if (f->drained_ok)
		retro_eventcount_free(&f->drained);
	f->drained_ok = 0;
}

int granite_frames_make(granite_frames *f, unsigned count)
{
	VkSemaphore timelines[GRANITE_QUEUE_COUNT];
	unsigned i;
	int ok = 1;

	granite_frames_wait_idle(f);

	/* (caches that might hold stale data from now on cleared) */
	granite_frames_unmake(f);

	f->frame_device.device = f->device;
	f->frame_device.table = f->table;
	f->frame_device.sync = f->submitter.sync;
	f->frame_device.memory = f->memory;
	f->frame_device.ubo = f->ubo;
	f->frame_device.staging = f->staging;
	f->frame_device.handed_back = &f->handed_back;
	f->frame_device.timeline = f->submitter.timeline;

	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		timelines[i] = f->submitter.queue[i].timeline_semaphore;

	/* (one array; zeroed, as a frame torn down half made expects) */
	f->frames = (granite_frame *)calloc(count ? count : 1, sizeof(granite_frame));
	if (!f->frames)
	{
		pgs_log(3, "No room for the frame contexts.\n");
		return 0;
	}
	for (i = 0; i < count; i++)
		ok &= granite_frame_init(&f->frames[i], &f->frame_device, i, f->num_threads, f->families, timelines) != 0;
	f->num_frames = count;
	/* (fewer frames than before: the index back in range, where the old
	 * code read past its frames) */
	if (f->index >= count)
		f->index = 0;
	/* (set allocators made from now on keep a state per frame) */
	if (f->caches)
		f->caches->num_frames = count;
	return ok;
}

granite_cmdbuf *granite_frames_request(granite_frames *f, unsigned thread, unsigned queue)
{
	VkCommandBufferBeginInfo info;
	VkCommandBuffer vk_cmd;
	granite_cmdbuf *cmd = (granite_cmdbuf *)granite_slot_pool_take(&f->cmdbufs);
	if (!cmd)
	{
		pgs_log(3, "No room for a command buffer.\n");
		return NULL;
	}
	vk_cmd = granite_command_pool_request(&granite_frames_current(f)->cmd_pools[queue][thread]);

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	f->table->vkBeginCommandBuffer(vk_cmd, &info);
	retro_atomic_inc_int(&f->counter);

	granite_cmdbuf_init(cmd, f->table, f->device, vk_cmd, (int)queue, f->cache, f->subgroup_tag, f->builder,
	                    f->hooks, f->stock_samplers, &f->index, f->debug_markers);
	cmd->draw_state.thread_index = thread;
	return cmd;
}

/* (one fewer outstanding: the frame may advance at none) */
static void granite_frames_decrement(granite_frames *f)
{
	VK_ASSERT(retro_atomic_load_acquire_int(&f->counter) > 0);
	if (retro_atomic_fetch_sub_int(&f->counter, 1) == 1 && f->drained_ok)
		retro_eventcount_notify(&f->drained);
}

void granite_frames_submit(granite_frames *f, granite_cmdbuf **cmd, unsigned count, granite_semaphore *semaphores)
{
	granite_cmdbuf *c = *cmd;
	const unsigned queue = (unsigned)c->type;

	/* (ended: only its VkCommandBuffer is needed to submit it, and the
	 * slot goes back to the pool) */
	granite_cmdbuf_end(c);
	granite_frame_push_submission(granite_frames_current(f), queue, c->cmd);
	granite_slot_pool_give(&f->cmdbufs, c);
	*cmd = NULL;

	if (count)
		granite_submitter_submit(&f->submitter, granite_frames_current(f), queue, NULL, NULL, count, semaphores);

	granite_frames_decrement(f);
}

void granite_frames_discard(granite_frames *f, granite_cmdbuf **cmd)
{
	granite_cmdbuf_end(*cmd);
	granite_slot_pool_give(&f->cmdbufs, *cmd);
	*cmd = NULL;
	granite_frames_decrement(f);
}

void granite_frames_submit_and_sync(granite_frames *f, granite_cmdbuf **cmd, uint32_t sync_to_queues)
{
	const unsigned queue = (unsigned)(*cmd)->type;
	granite_submitter_resolve_cycles(&f->submitter, granite_frames_current(f), queue, sync_to_queues);
	granite_frames_submit(f, cmd, 0, NULL);
	granite_submitter_mark_sync(&f->submitter, queue, sync_to_queues);
}

/* The frame advances (and wait_idle drains) only with every command
 * buffer requested in it submitted. The owner requests and submits its
 * own, so this is normally zero already; otherwise it sleeps until the
 * count comes down. */
void granite_frames_wait_drained(granite_frames *f)
{
	for (;;)
	{
		int key;
		if (retro_atomic_load_acquire_int(&f->counter) == 0 || !f->drained_ok)
			return;
		key = retro_eventcount_prepare_wait(&f->drained);
		if (retro_atomic_load_acquire_int(&f->counter) == 0)
		{
			retro_eventcount_cancel_wait(&f->drained);
			return;
		}
		retro_eventcount_commit_wait(&f->drained, key);
	}
}

/* (a kept block's reference dropped) */
static void granite_frames_release_block(void *ctx, void *buffer)
{
	(void)ctx;
	granite_buffer_release((granite_buffer_handle *)buffer);
}

void granite_frames_wait_idle(granite_frames *f)
{
	unsigned i;

	granite_frames_wait_drained(f);
	if (f->num_frames)
	{
		granite_frame_drain(granite_frames_current(f));
		granite_submitter_end_frame(&f->submitter, granite_frames_current(f));
	}

	if (f->device != VK_NULL_HANDLE)
	{
		VkResult result;
		if (f->submitter.lock)
			f->submitter.lock(f->submitter.lock_user);
		result = f->table->vkDeviceWaitIdle(f->device);
		if (result != VK_SUCCESS)
			pgs_log(3, "vkDeviceWaitIdle failed with code: %d\n", (int)result);
		if (f->submitter.unlock)
			f->submitter.unlock(f->submitter.lock_user);
	}

	/* the upload pools' memory let go */
	if (f->ubo)
		granite_buffer_pool_clear(f->ubo, granite_frames_release_block, NULL);
	if (f->staging)
		granite_buffer_pool_clear(f->staging, granite_frames_release_block, NULL);
	for (i = 0; i < f->num_frames; i++)
	{
		granite_block_list_clear(&f->frames[i].ubo_blocks);
		granite_block_list_clear(&f->frames[i].staging_blocks);
	}

	/* (the descriptor set allocators keep their pools: the frames after
	 * take their sets from them, rather than making them again) */

	for (i = 0; i < f->num_frames; i++)
	{
		granite_frame_begin(&f->frames[i]);
		granite_frame_trim(&f->frames[i]);
	}

	if (f->memory)
		granite_device_allocator_garbage_collect(f->memory);
}

void granite_frames_next(granite_frames *f)
{
	granite_frames_wait_drained(f);

	granite_frame_drain(granite_frames_current(f));
	/* flushed here: the init stage may have left staging command buffers */
	granite_submitter_end_frame(&f->submitter, granite_frames_current(f));

	/* (with the frame index as it stands, before it moves on) */
	if (f->caches)
		granite_caches_begin_frame(f->caches, f->index);

	VK_ASSERT(f->num_frames);
	if (++f->index >= f->num_frames)
		f->index = 0;

	granite_frame_begin(granite_frames_current(f));
}

granite_semaphore granite_frames_request_semaphore(granite_frames *f, VkSemaphoreType type, VkSemaphore handle,
	int owned)
{
	granite_semaphore ret;
	memset(&ret, 0, sizeof(ret));
	if (type == VK_SEMAPHORE_TYPE_TIMELINE && !f->submitter.timeline)
	{
		pgs_log(3, "Timeline semaphores not supported.\n");
		return ret;
	}

	if (handle == VK_NULL_HANDLE)
	{
		if (type == VK_SEMAPHORE_TYPE_BINARY)
			handle = granite_sync_pool_semaphore(f->submitter.sync);
		else
		{
			VkSemaphoreTypeCreateInfo type_info;
			VkSemaphoreCreateInfo info;
			memset(&type_info, 0, sizeof(type_info));
			memset(&info, 0, sizeof(info));
			type_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
			type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
			info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
			info.pNext = &type_info;
			if (f->table->vkCreateSemaphore(f->device, &info, NULL, &handle) != VK_SUCCESS)
			{
				pgs_log(3, "Failed to create semaphore.\n");
				return ret;
			}
		}
		owned = 1;
	}

	ret.semaphore = handle;
	ret.timeline = type == VK_SEMAPHORE_TYPE_TIMELINE;
	ret.owned = (uint8_t)(owned != 0);
	return ret;
}

void granite_frames_release_semaphore(granite_frames *f, granite_semaphore *semaphore)
{
	if (semaphore->owned)
	{
		/* a binary one signalled and never waited for cannot be reused */
		if (semaphore->timeline || semaphore->signalled)
			granite_deferred_list_push(&f->handed_back.semaphores, &semaphore->semaphore);
		else
			granite_deferred_list_push(&f->handed_back.recycled_semaphores, &semaphore->semaphore);
	}
	memset(semaphore, 0, sizeof(*semaphore));
}

granite_semaphore granite_frames_timeline_value(const granite_semaphore *timeline, uint64_t value)
{
	granite_semaphore ret;
	VK_ASSERT(timeline->timeline && !timeline->value);
	memset(&ret, 0, sizeof(ret));
	ret.semaphore = timeline->semaphore;
	ret.value = value;
	ret.timeline = 1;
	return ret;
}

void granite_frames_wait_timeline(granite_frames *f, const granite_semaphore *timeline, uint64_t value)
{
	VkSemaphoreWaitInfo wait_info;
	VK_ASSERT(timeline->timeline);
	memset(&wait_info, 0, sizeof(wait_info));
	wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
	wait_info.pSemaphores = &timeline->semaphore;
	wait_info.semaphoreCount = 1;
	wait_info.pValues = &value;
	f->table->vkWaitSemaphores(f->device, &wait_info, UINT64_MAX);
}

void granite_frames_add_wait(granite_frames *f, unsigned queue, const granite_semaphore *semaphore,
	VkPipelineStageFlags2 stages, int flush)
{
	if (flush)
		granite_submitter_flush(&f->submitter, granite_frames_current(f), queue);
	granite_submitter_add_wait(&f->submitter, queue, semaphore, stages);
	f->submitter.queue[queue].need_fence = 1;

	/* (sanity) */
	VK_ASSERT(f->submitter.queue[queue].waits.count < 16 * 1024);
}
