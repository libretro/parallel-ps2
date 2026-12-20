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


/* The device's submissions: see queue_submit.h. MSVC C89. */

#include <string.h>

#include "queue_submit.h"
#include "../util/logging.h"

static const unsigned granite_queue_flush_order[] = { GRANITE_QUEUE_TRANSFER, GRANITE_QUEUE_GRAPHICS };

static unsigned granite_lowest_bit(uint32_t bits)
{
	unsigned i = 0;
	while (!(bits & 1u))
	{
		bits >>= 1;
		i++;
	}
	return i;
}

int granite_submitter_init(granite_submitter *s)
{
	int ok = 1;
	unsigned i;
	memset(s, 0, sizeof(*s));
	if (!granite_batch_init(&s->batch))
	{
		pgs_log(3, "Failed to allocate the submission batches.\n");
		ok = 0;
	}
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		if (!granite_queue_waits_init(&s->queue[i].waits))
		{
			pgs_log(3, "Failed to allocate a queue's waits.\n");
			ok = 0;
		}
	return ok;
}

void granite_submitter_free(granite_submitter *s)
{
	unsigned i;
	granite_batch_free(&s->batch);
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		granite_queue_waits_free(&s->queue[i].waits);
}

void granite_submitter_add_wait(granite_submitter *s, unsigned queue, const granite_semaphore *semaphore,
	VkPipelineStageFlags2 stages)
{
	if (!granite_queue_waits_push(&s->queue[queue].waits, semaphore->semaphore, semaphore->value, stages,
	                              semaphore->timeline, semaphore->owned))
		pgs_log(3, "Out of memory for a queue's waits.\n");
}

/* (a binary semaphore waited on goes back to the frame's pool) */
static void granite_submitter_recycle_waited(void *frame, VkSemaphore semaphore)
{
	granite_frame_push_recycled_semaphore((granite_frame *)frame, semaphore);
}

static void granite_submitter_signals(granite_submitter *s, granite_semaphore *external, VkSemaphore sem,
	uint64_t timeline, granite_fence_signal *fence, unsigned count, granite_semaphore *semaphores)
{
	unsigned i;

	if (external)
	{
		VK_ASSERT(!external->signalled && external->semaphore);
		external->signalled = 1;
		granite_batch_add_signal(&s->batch, external->semaphore, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		                         external->timeline ? external->value : 0);
		/* (the external one seen signalled before any fence is) */
		granite_batch_begin(&s->batch);
	}

	if (s->timeline)
	{
		/* signalled once, the value given to all */
		granite_batch_add_signal(&s->batch, sem, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timeline);
		if (fence)
		{
			fence->timeline = sem;
			fence->value = timeline;
			fence->fence = VK_NULL_HANDLE;
		}
		for (i = 0; i < count; i++)
		{
			VK_ASSERT(!semaphores[i].semaphore);
			memset(&semaphores[i], 0, sizeof(semaphores[i]));
			semaphores[i].semaphore = sem;
			semaphores[i].value = timeline;
			semaphores[i].timeline = 1;
			semaphores[i].signalled = 1;
		}
	}
	else
	{
		if (fence)
		{
			fence->timeline = VK_NULL_HANDLE;
			fence->value = 0;
		}
		for (i = 0; i < count; i++)
		{
			VkSemaphore cleared = granite_sync_pool_semaphore(s->sync);
			granite_batch_add_signal(&s->batch, cleared, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0);
			VK_ASSERT(!semaphores[i].semaphore);
			memset(&semaphores[i], 0, sizeof(semaphores[i]));
			semaphores[i].semaphore = cleared;
			semaphores[i].signalled = 1;
			semaphores[i].owned = 1;
		}
	}
}

static VkResult granite_submitter_batches(granite_submitter *s, VkQueue queue, VkFence fence)
{
	const VkSubmitInfo2 *submits = NULL;
	const uint32_t count = granite_batch_bake(&s->batch, &submits);
	VkResult result;
	if (s->lock)
		s->lock(s->lock_user);
	result = s->table->vkQueueSubmit2(queue, count, submits, fence);
	if (s->unlock)
		s->unlock(s->lock_user);
	return result;
}

static void granite_submitter_empty(granite_submitter *s, granite_frame *frame, unsigned queue,
	granite_fence_signal *fence, granite_semaphore *external, unsigned count, granite_semaphore *semaphores);

/* The queues asked to sync to @queue made to wait on what it signalled:
 * its timeline, or without timelines a binary semaphore signalled by an
 * empty submission each. */
static void granite_submitter_implicit_sync(granite_submitter *s, granite_frame *frame, unsigned queue)
{
	granite_queue_state *data = &s->queue[queue];
	uint32_t bits = data->implicit_sync_to_queues;
	/* (cleared first: no endless recursion) */
	data->implicit_sync_to_queues = 0;

	for (; bits; bits &= bits - 1)
	{
		const unsigned other = granite_lowest_bit(bits);
		granite_semaphore sem;
		memset(&sem, 0, sizeof(sem));
		if (s->timeline)
		{
			sem.semaphore = data->timeline_semaphore;
			sem.value = data->current_timeline;
			sem.timeline = 1;
			sem.signalled = 1;
		}
		else
		{
			sem.semaphore = granite_sync_pool_semaphore(s->sync);
			sem.owned = 1;
			granite_submitter_empty(s, frame, queue, NULL, &sem, 0, NULL);
		}
		/* every pending command buffer sees the wait, as the signal was put off */
		granite_submitter_add_wait(s, other, &sem, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
		s->queue[other].has_incoming_queue_dependencies &= ~(1u << queue);
	}
}

/* (a fence for the submission, from the pool unless one was given;
 * none with timeline semaphores) */
static VkFence granite_submitter_fence(granite_submitter *s, granite_fence_signal *fence)
{
	VkFence cleared = !fence || s->timeline ? VK_NULL_HANDLE :
	                  fence->fence ? fence->fence : granite_sync_pool_fence(s->sync);
	if (fence)
		fence->fence = cleared;
	return cleared;
}

static void granite_submitter_empty(granite_submitter *s, granite_frame *frame, unsigned queue,
	granite_fence_signal *fence, granite_semaphore *external, unsigned count, granite_semaphore *semaphores)
{
	granite_queue_state *data = &s->queue[queue];
	const VkSemaphore timeline_semaphore = data->timeline_semaphore;
	const uint64_t timeline_value = ++data->current_timeline;
	VkFence cleared;
	VkResult result;

	frame->timeline_fences[queue] = data->current_timeline;

	granite_batch_reset(&s->batch);
	if (!granite_queue_waits_flush(&data->waits, &s->batch, granite_submitter_recycle_waited, frame))
		pgs_log(3, "Out of memory for a submission's waits.\n");

	granite_submitter_signals(s, external, timeline_semaphore, timeline_value, fence, count, semaphores);
	cleared = granite_submitter_fence(s, fence);

	result = granite_submitter_batches(s, s->queues[queue], cleared);

	granite_submitter_implicit_sync(s, frame, queue);

	if (result != VK_SUCCESS)
		pgs_log(3, "vkQueueSubmit2 failed (code: %d).\n", (int)result);
	if (!s->timeline)
		data->need_fence = 1;
}

void granite_submitter_submit(granite_submitter *s, granite_frame *frame, unsigned queue, granite_fence_signal *fence,
	granite_semaphore *external, unsigned count, granite_semaphore *semaphores)
{
	granite_queue_state *data = &s->queue[queue];
	VkSemaphore timeline_semaphore;
	uint64_t timeline_value;
	VkFence cleared;
	VkResult result;
	uint32_t bits;
	size_t i;

	/* (the dependencies as they stand now; submitting them clears them) */
	for (bits = data->has_incoming_queue_dependencies; bits; bits &= bits - 1)
	{
		VK_ASSERT(queue != granite_lowest_bit(bits));
		granite_submitter_submit(s, frame, granite_lowest_bit(bits), NULL, NULL, 0, NULL);
	}
	VK_ASSERT(data->has_incoming_queue_dependencies == 0);

	if (!frame->num_submissions[queue])
	{
		if (fence || count || external || data->implicit_sync_to_queues || data->waits.count)
			granite_submitter_empty(s, frame, queue, fence, external, count, semaphores);
		return;
	}

	timeline_semaphore = data->timeline_semaphore;
	timeline_value = ++data->current_timeline;
	frame->timeline_fences[queue] = data->current_timeline;

	granite_batch_reset(&s->batch);
	if (!granite_queue_waits_flush(&data->waits, &s->batch, granite_submitter_recycle_waited, frame))
		pgs_log(3, "Out of memory for a submission's waits.\n");

	for (i = 0; i < frame->num_submissions[queue]; i++)
		if (!granite_batch_add_command_buffer(&s->batch, frame->submissions[queue][i]))
			pgs_log(3, "Out of memory for a submission's command buffers.\n");

	cleared = granite_submitter_fence(s, fence);
	granite_submitter_signals(s, external, timeline_semaphore, timeline_value, fence, count, semaphores);

	result = granite_submitter_batches(s, s->queues[queue], cleared);
	if (result != VK_SUCCESS)
		pgs_log(3, "vkQueueSubmit2 failed (code: %d).\n", (int)result);

	frame->num_submissions[queue] = 0;

	granite_submitter_implicit_sync(s, frame, queue);

	if (!s->timeline)
		data->need_fence = 1;
}

void granite_submitter_flush(granite_submitter *s, granite_frame *frame, unsigned queue)
{
	if (s->queues[queue] != VK_NULL_HANDLE)
		granite_submitter_submit(s, frame, queue, NULL, NULL, 0, NULL);
}

void granite_submitter_flush_all(granite_submitter *s, granite_frame *frame)
{
	unsigned i;
	for (i = 0; i < sizeof(granite_queue_flush_order) / sizeof(granite_queue_flush_order[0]); i++)
		granite_submitter_flush(s, frame, granite_queue_flush_order[i]);
}

void granite_submitter_end_frame(granite_submitter *s, granite_frame *frame)
{
	unsigned i;

	/* Flushing one queue may need flushes on the other: everything
	 * resolved before the fences are looked at (with timeline semaphores
	 * mostly unneeded). */
	granite_submitter_flush_all(s, frame);

	/* a fence covering all the frame's submissions on each queue */
	for (i = 0; i < sizeof(granite_queue_flush_order) / sizeof(granite_queue_flush_order[0]); i++)
	{
		const unsigned q = granite_queue_flush_order[i];
		if (s->queue[q].need_fence || frame->num_submissions[q])
		{
			granite_fence_signal fence;
			memset(&fence, 0, sizeof(fence));
			granite_submitter_submit(s, frame, q, &fence, NULL, 0, NULL);
			if (fence.fence != VK_NULL_HANDLE)
				granite_frame_push_fence(frame, fence.fence);
			s->queue[q].need_fence = 0;
			VK_ASSERT(s->queue[q].waits.count == 0);
		}
	}
}

void granite_submitter_resolve_cycles(granite_submitter *s, granite_frame *frame, unsigned queue,
	uint32_t sync_to_queues)
{
	uint32_t cycles = s->queue[queue].has_incoming_queue_dependencies & sync_to_queues;
	for (; cycles; cycles &= cycles - 1)
		granite_submitter_flush(s, frame, granite_lowest_bit(cycles));
}

void granite_submitter_mark_sync(granite_submitter *s, unsigned queue, uint32_t sync_to_queues)
{
	uint32_t bits;
	/* (never to itself: that would loop) */
	sync_to_queues &= ~(1u << queue);
	s->queue[queue].implicit_sync_to_queues |= sync_to_queues;
	for (bits = sync_to_queues; bits; bits &= bits - 1)
		s->queue[granite_lowest_bit(bits)].has_incoming_queue_dependencies |= 1u << queue;
}
