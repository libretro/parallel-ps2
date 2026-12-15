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

#ifndef GRANITE_BATCH_COMPOSER_H
#define GRANITE_BATCH_COMPOSER_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* A queue submission's batches (batch_composer.c): waits, command buffers
 * and signals, a new batch begun where a signal must come before what
 * follows. Everything is only ever added to the last batch, so each kind
 * sits in one array, a batch's entries one run of it. The device keeps
 * one and resets it per submission: its arrays are made at init and grow
 * only past what any earlier submission took, so a submission allocates
 * nothing. */

#define GRANITE_BATCH_MAX_SUBMITS 8

typedef struct granite_batch_list
{
	void *items;
	unsigned count, capacity;
	unsigned start[GRANITE_BATCH_MAX_SUBMITS]; /* each batch's first */
} granite_batch_list;

typedef struct granite_batch
{
	VkSubmitInfo2 submits[GRANITE_BATCH_MAX_SUBMITS];
	unsigned index; /* the batch added to */
	granite_batch_list waits;   /* VkSemaphoreSubmitInfo */
	granite_batch_list signals; /* VkSemaphoreSubmitInfo */
	granite_batch_list cmds;    /* VkCommandBufferSubmitInfo */
} granite_batch;

#ifdef __cplusplus
extern "C" {
#endif

/* 0 when the arrays cannot be had. */
int granite_batch_init(granite_batch *batch);
void granite_batch_free(granite_batch *batch);

/* Empty, one batch begun. */
void granite_batch_reset(granite_batch *batch);

/* A new batch, unless the last is still empty. */
void granite_batch_begin(granite_batch *batch);

/* A wait on a binary semaphore, or on a timeline one (@timeline): a
 * timeline wait on a semaphore and stages the batch already waits on
 * raises that wait's value instead. 0 when out of memory. */
int granite_batch_add_wait(granite_batch *batch, VkSemaphore semaphore,
	VkPipelineStageFlags2 stages, uint64_t value, int timeline);

/* A command buffer, in a new batch if this one signals already. */
int granite_batch_add_command_buffer(granite_batch *batch, VkCommandBuffer cmd);

int granite_batch_add_signal(granite_batch *batch, VkSemaphore semaphore,
	VkPipelineStageFlags2 stages, uint64_t value);

/* The batches with anything in them, as submit infos pointing into
 * the batch; valid until the next add or reset. */
uint32_t granite_batch_bake(granite_batch *batch, const VkSubmitInfo2 **submits);

#ifdef __cplusplus
}
#endif

#endif
