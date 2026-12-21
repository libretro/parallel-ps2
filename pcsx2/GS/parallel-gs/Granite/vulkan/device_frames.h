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

#ifndef GRANITE_DEVICE_FRAMES_H
#define GRANITE_DEVICE_FRAMES_H

/* The device's frame contexts and what goes through them (was Device's
 * per_frame, frame counter, command buffer requests, submissions,
 * semaphores, wait_idle and next_frame_context): the frames in one
 * array, the command buffers in a slot pool, the queues' submissions in
 * the submitter. One owner at a time, as the device. MSVC C89. */

#include <stddef.h>
#include <stdint.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <rthreads/retro_eventcount.h>
#include "vulkan_headers.h"
#include "frame.h"
#include "queue_submit.h"
#include "cmdbuf.h"
#include "buffer_pool.h"
#include "slot_pool.h"

struct VulkanDeviceTable;
struct granite_object_caches;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct granite_frames
{
	const struct VulkanDeviceTable *table;
	VkDevice device;

	/* each queue's waits, timeline and submissions (queue_submit.c) */
	granite_submitter submitter;
	/* What any thread hands back: filed into the current frame as it
	 * advances (granite_frame_drain). */
	granite_handed_back handed_back;
	granite_frame_device frame_device;
	granite_frame *frames;
	unsigned num_frames, index;
	uint32_t families[GRANITE_QUEUE_COUNT];
	unsigned num_threads;

	/* the command buffers handed out, their slots */
	granite_slot_pool cmdbufs;
	/* what they record with (cmdbuf.h) */
	VkPipelineCache cache;
	uint32_t subgroup_tag;
	const granite_pipeline_builder *builder;
	const granite_cmdbuf_hooks *hooks;
	const VkSampler *stock_samplers;
	int debug_markers;

	/* Command buffers requested and not yet submitted. The frame advances
	 * only at zero; it sleeps on drained until then. */
	retro_atomic_int_t counter;
	retro_eventcount_t drained;
	int drained_ok;

	/* what wait_idle empties, and the caches told of each new frame */
	granite_buffer_pool *ubo, *staging;
	granite_device_allocator *memory;
	struct granite_object_caches *caches;
} granite_frames;

/* (no frames yet: granite_frames_make) */
int granite_frames_init(granite_frames *f);
/* The frames and what they hold let go, after the device is idle. */
void granite_frames_free(granite_frames *f);

/* @count frames made in place of the ones there were (the device idle
 * first). 0 if one could not be. */
int granite_frames_make(granite_frames *f, unsigned count);

static INLINE granite_frame *granite_frames_current(granite_frames *f)
{
	return &f->frames[f->index];
}

/* A command buffer begun for @queue on @thread's pool, recorded through
 * cmdbuf.h; null with no room for one. */
granite_cmdbuf *granite_frames_request(granite_frames *f, unsigned thread, unsigned queue);
/* *@cmd ended and queued for its queue's next flush (signalling @count
 * new @semaphores, which flushes now), or ended and dropped; *@cmd null
 * after. */
void granite_frames_submit(granite_frames *f, granite_cmdbuf **cmd, unsigned count, granite_semaphore *semaphores);
void granite_frames_discard(granite_frames *f, granite_cmdbuf **cmd);
/* As submit, with the queues in @sync_to_queues waiting on it. */
void granite_frames_submit_and_sync(granite_frames *f, granite_cmdbuf **cmd, uint32_t sync_to_queues);
/* Until no command buffer is outstanding. */
void granite_frames_wait_drained(granite_frames *f);

/* Everything submitted waited for, the upload pools emptied, the frames
 * begun again and trimmed, memory collected. */
void granite_frames_wait_idle(granite_frames *f);
/* The frame closed and the next one begun. */
void granite_frames_next(granite_frames *f);

/* Semaphores: a new one (@type's; a timeline one needs timelines) or
 * @handle given (owned with @owned); one let go never waited on; one
 * value of a timeline; a wait on a timeline's value. */
granite_semaphore granite_frames_request_semaphore(granite_frames *f, VkSemaphoreType type, VkSemaphore handle,
	int owned);
void granite_frames_release_semaphore(granite_frames *f, granite_semaphore *semaphore);
granite_semaphore granite_frames_timeline_value(const granite_semaphore *timeline, uint64_t value);
void granite_frames_wait_timeline(granite_frames *f, const granite_semaphore *timeline, uint64_t value);
/* @queue's next submission waits on @semaphore at @stages (@flush: what
 * it has so far submitted first). */
void granite_frames_add_wait(granite_frames *f, unsigned queue, const granite_semaphore *semaphore,
	VkPipelineStageFlags2 stages, int flush);

#ifdef __cplusplus
}
#endif

#endif
