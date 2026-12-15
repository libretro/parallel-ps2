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

/* A queue submission's batches (batch_composer.h). */

#include <stdlib.h>
#include <string.h>

#include "batch_composer.h"

void pgs_log(int level, const char *fmt, ...);

#define GRANITE_BATCH_INITIAL 64

static int granite_batch_list_init(granite_batch_list *list, size_t size)
{
	memset(list, 0, sizeof(*list));
	list->items = malloc(GRANITE_BATCH_INITIAL * size);
	if (!list->items)
		return 0;
	list->capacity = GRANITE_BATCH_INITIAL;
	return 1;
}

/* Room for one more; the arrays only grow, so this allocates only past
 * the largest submission yet. */
static void *granite_batch_list_push(granite_batch_list *list, size_t size)
{
	if (list->count == list->capacity)
	{
		void *items;
		if (list->capacity > UINT32_MAX / 2 / size)
			return NULL;
		items = realloc(list->items, list->capacity * 2 * size);
		if (!items)
			return NULL;
		list->items = items;
		list->capacity *= 2;
	}
	return (unsigned char *)list->items + size * list->count++;
}

static unsigned granite_batch_list_size(const granite_batch_list *list, unsigned index, unsigned last)
{
	return (index == last ? list->count : list->start[index + 1]) - list->start[index];
}

int granite_batch_init(granite_batch *batch)
{
	memset(batch, 0, sizeof(*batch));
	if (!granite_batch_list_init(&batch->waits, sizeof(VkSemaphoreSubmitInfo)) ||
	    !granite_batch_list_init(&batch->signals, sizeof(VkSemaphoreSubmitInfo)) ||
	    !granite_batch_list_init(&batch->cmds, sizeof(VkCommandBufferSubmitInfo)))
	{
		granite_batch_free(batch);
		return 0;
	}
	return 1;
}

void granite_batch_free(granite_batch *batch)
{
	free(batch->waits.items);
	free(batch->signals.items);
	free(batch->cmds.items);
	memset(batch, 0, sizeof(*batch));
}

void granite_batch_reset(granite_batch *batch)
{
	batch->index = 0;
	batch->waits.count = batch->signals.count = batch->cmds.count = 0;
	batch->waits.start[0] = batch->signals.start[0] = batch->cmds.start[0] = 0;
}

void granite_batch_begin(granite_batch *batch)
{
	const unsigned i = batch->index;
	if (batch->waits.count == batch->waits.start[i] &&
	    batch->cmds.count == batch->cmds.start[i] &&
	    batch->signals.count == batch->signals.start[i])
		return;
	if (i + 1 == GRANITE_BATCH_MAX_SUBMITS)
	{
		/* (never reached: a submission makes at most two) */
		pgs_log(3, "Too many batches in one submission.\n");
		return;
	}
	batch->index = i + 1;
	batch->waits.start[i + 1] = batch->waits.count;
	batch->signals.start[i + 1] = batch->signals.count;
	batch->cmds.start[i + 1] = batch->cmds.count;
}

int granite_batch_add_wait(granite_batch *batch, VkSemaphore semaphore,
	VkPipelineStageFlags2 stages, uint64_t value, int timeline)
{
	VkSemaphoreSubmitInfo *info;
	if (timeline)
	{
		/* (a binary semaphore is never a timeline one: matching every
		 * wait of the batch is matching its timeline waits) */
		VkSemaphoreSubmitInfo *w = (VkSemaphoreSubmitInfo *)batch->waits.items;
		unsigned k;
		for (k = batch->waits.start[batch->index]; k < batch->waits.count; k++)
			if (w[k].semaphore == semaphore && w[k].stageMask == stages)
			{
				if (value > w[k].value)
					w[k].value = value;
				return 1;
			}
	}
	info = (VkSemaphoreSubmitInfo *)granite_batch_list_push(&batch->waits, sizeof(*info));
	if (!info)
		return 0;
	info->sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
	info->pNext = NULL;
	info->semaphore = semaphore;
	info->value = timeline ? value : 0;
	info->stageMask = stages;
	info->deviceIndex = 0;
	return 1;
}

int granite_batch_add_command_buffer(granite_batch *batch, VkCommandBuffer cmd)
{
	VkCommandBufferSubmitInfo *info;
	if (batch->signals.count != batch->signals.start[batch->index])
		granite_batch_begin(batch);
	info = (VkCommandBufferSubmitInfo *)granite_batch_list_push(&batch->cmds, sizeof(*info));
	if (!info)
		return 0;
	info->sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
	info->pNext = NULL;
	info->commandBuffer = cmd;
	info->deviceMask = 0;
	return 1;
}

int granite_batch_add_signal(granite_batch *batch, VkSemaphore semaphore,
	VkPipelineStageFlags2 stages, uint64_t value)
{
	VkSemaphoreSubmitInfo *info = (VkSemaphoreSubmitInfo *)granite_batch_list_push(&batch->signals, sizeof(*info));
	if (!info)
		return 0;
	info->sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
	info->pNext = NULL;
	info->semaphore = semaphore;
	info->value = value;
	info->stageMask = stages;
	info->deviceIndex = 0;
	return 1;
}

uint32_t granite_batch_bake(granite_batch *batch, const VkSubmitInfo2 **submits)
{
	const VkSemaphoreSubmitInfo *waits = (const VkSemaphoreSubmitInfo *)batch->waits.items;
	const VkSemaphoreSubmitInfo *signals = (const VkSemaphoreSubmitInfo *)batch->signals.items;
	const VkCommandBufferSubmitInfo *cmds = (const VkCommandBufferSubmitInfo *)batch->cmds.items;
	const unsigned last = batch->index;
	uint32_t count = 0;
	unsigned i;

	/* the empty batches left out */
	for (i = 0; i <= last; i++)
	{
		VkSubmitInfo2 *submit = &batch->submits[count];
		const unsigned nw = granite_batch_list_size(&batch->waits, i, last);
		const unsigned ns = granite_batch_list_size(&batch->signals, i, last);
		const unsigned nc = granite_batch_list_size(&batch->cmds, i, last);
		if (!nw && !ns && !nc)
			continue;
		memset(submit, 0, sizeof(*submit));
		submit->sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
		submit->waitSemaphoreInfoCount = nw;
		submit->pWaitSemaphoreInfos = nw ? waits + batch->waits.start[i] : NULL;
		submit->commandBufferInfoCount = nc;
		submit->pCommandBufferInfos = nc ? cmds + batch->cmds.start[i] : NULL;
		submit->signalSemaphoreInfoCount = ns;
		submit->pSignalSemaphoreInfos = ns ? signals + batch->signals.start[i] : NULL;
		count++;
	}
	*submits = batch->submits;
	return count;
}

int granite_queue_waits_init(granite_queue_waits *waits)
{
	waits->count = 0;
	waits->capacity = 16;
	waits->items = (granite_queue_wait *)malloc(waits->capacity * sizeof(*waits->items));
	if (!waits->items)
		waits->capacity = 0;
	return waits->items != NULL;
}

void granite_queue_waits_free(granite_queue_waits *waits)
{
	free(waits->items);
	waits->items = NULL;
	waits->count = waits->capacity = 0;
}

int granite_queue_waits_push(granite_queue_waits *waits, VkSemaphore semaphore, uint64_t value,
	VkPipelineStageFlags2 stages, int timeline, int owned)
{
	granite_queue_wait *w;
	if (waits->count == waits->capacity)
	{
		const unsigned capacity = waits->capacity ? waits->capacity * 2 : 16;
		granite_queue_wait *items;
		if (capacity > UINT32_MAX / 2 / sizeof(*items))
			return 0;
		items = (granite_queue_wait *)realloc(waits->items, capacity * sizeof(*items));
		if (!items)
			return 0;
		waits->items = items;
		waits->capacity = capacity;
	}
	w = &waits->items[waits->count++];
	w->semaphore = semaphore;
	w->value = value;
	w->stages = stages;
	w->timeline = timeline;
	w->owned = owned;
	return 1;
}

int granite_queue_waits_flush(granite_queue_waits *waits, granite_batch *batch,
	void (*recycle)(void *ctx, VkSemaphore semaphore), void *ctx)
{
	const granite_queue_wait *w = waits->items;
	int ok = 1;
	unsigned i;
	for (i = 0; i < waits->count; i++)
	{
		if (w[i].timeline)
			continue;
		if (w[i].owned)
			recycle(ctx, w[i].semaphore);
		ok &= granite_batch_add_wait(batch, w[i].semaphore, w[i].stages, 0, 0);
	}
	for (i = 0; i < waits->count; i++)
		if (w[i].timeline)
			ok &= granite_batch_add_wait(batch, w[i].semaphore, w[i].stages, w[i].value, 1);
	waits->count = 0;
	return ok;
}
