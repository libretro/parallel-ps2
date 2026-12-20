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


#ifndef GRANITE_QUEUE_SUBMIT_H
#define GRANITE_QUEUE_SUBMIT_H

/* The device's submissions (queue_submit.c, was Device::submit_queue and
 * its helpers): each queue's pending waits, timeline and dependencies on
 * the other queue; a queue's ended command buffers submitted as one
 * batch with its waits and signals, the queues it was asked to sync to
 * made to wait on it, a fence or binary semaphores signalled where asked.
 * MSVC C89. */

#include <stdint.h>
#include "vulkan_headers.h"
#include "queue_plan.h"
#include "batch_composer.h"
#include "sync_pool.h"
#include "frame.h"

struct VulkanDeviceTable;

#ifdef __cplusplus
extern "C" {
#endif

/* A semaphore as the device hands it out (Device's Semaphore). */
typedef struct granite_semaphore
{
	VkSemaphore semaphore;
	uint64_t value;   /* a timeline's value */
	uint8_t timeline; /* a timeline semaphore */
	uint8_t signalled;
	uint8_t owned;    /* the device's to recycle or destroy */
} granite_semaphore;

/* A fence a submission signals: a fence, or with timeline semaphores the
 * timeline and value it reaches. */
typedef struct granite_fence_signal
{
	VkFence fence;
	VkSemaphore timeline;
	uint64_t value;
} granite_fence_signal;

typedef struct granite_queue_state
{
	granite_queue_waits waits;
	uint8_t need_fence;
	VkSemaphore timeline_semaphore;
	uint64_t current_timeline;
	uint32_t implicit_sync_to_queues;
	uint32_t has_incoming_queue_dependencies;
} granite_queue_state;

typedef struct granite_submitter
{
	const struct VulkanDeviceTable *table;
	VkQueue queues[GRANITE_QUEUE_COUNT];
	granite_queue_state queue[GRANITE_QUEUE_COUNT];
	granite_batch batch;
	granite_sync_pool *sync;
	int timeline; /* timeline semaphores */
	/* the frontend's queue lock, around each vkQueueSubmit2 */
	void (*lock)(void *user);
	void (*unlock)(void *user);
	void *lock_user;
} granite_submitter;

/* Room for the batches and waits made. 0 if some could not be had. */
int granite_submitter_init(granite_submitter *s);
void granite_submitter_free(granite_submitter *s);

/* @queue waits on @semaphore at @stages in its next submission. */
void granite_submitter_add_wait(granite_submitter *s, unsigned queue, const granite_semaphore *semaphore,
	VkPipelineStageFlags2 stages);

/* @queue's ended command buffers in @frame submitted (an empty
 * submission where something must still be signalled or waited on),
 * the queues it depends on first: signalling @fence, @external and
 * @count new @semaphores where given. */
void granite_submitter_submit(granite_submitter *s, granite_frame *frame, unsigned queue, granite_fence_signal *fence,
	granite_semaphore *external, unsigned count, granite_semaphore *semaphores);

/* @queue flushed (if the device has it); all queues, transfer first. */
void granite_submitter_flush(granite_submitter *s, granite_frame *frame, unsigned queue);
void granite_submitter_flush_all(granite_submitter *s, granite_frame *frame);

/* The frame's end: everything flushed, and a fence covering what was
 * submitted on each queue that needs one kept by @frame. */
void granite_submitter_end_frame(granite_submitter *s, granite_frame *frame);

/* Before a submission on @queue that the queues in @sync_to_queues will
 * wait on: the queues that depend on @queue among them flushed (a cycle
 * otherwise). After it: those queues marked to wait on @queue's next
 * submission. */
void granite_submitter_resolve_cycles(granite_submitter *s, granite_frame *frame, unsigned queue,
	uint32_t sync_to_queues);
void granite_submitter_mark_sync(granite_submitter *s, unsigned queue, uint32_t sync_to_queues);

#ifdef __cplusplus
}
#endif

#endif
