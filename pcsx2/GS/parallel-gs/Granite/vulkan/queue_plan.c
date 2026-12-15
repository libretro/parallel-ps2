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

/* The device's queues (queue_plan.h). */

#include <string.h>

#include "queue_plan.h"

/* The first family not @ignore, with all of @required and a queue left
 * (and, for graphics with a surface, presenting to it): its next queue
 * taken, at priority 0.5. */
static int granite_queue_take(const VkQueueFamilyProperties2 *props, uint32_t count, const VkBool32 *present,
	uint32_t *offsets, float *priorities, VkQueueFlags required, VkQueueFlags ignore, uint32_t *family,
	uint32_t *index)
{
	uint32_t f;
	for (f = 0; f < count; f++)
	{
		const VkQueueFamilyProperties *p = &props[f].queueFamilyProperties;
		if ((p->queueFlags & ignore) != 0)
			continue;
		if ((required & VK_QUEUE_GRAPHICS_BIT) != 0 && present && !present[f])
			continue;
		if (p->queueCount > offsets[f] && (p->queueFlags & required) == required)
		{
			*family = f;
			*index = offsets[f];
			priorities[f * GRANITE_QUEUE_COUNT + offsets[f]] = 0.5f;
			offsets[f]++;
			return 1;
		}
	}
	return 0;
}

int granite_queue_plan_make(granite_queue_plan *plan, const VkQueueFamilyProperties2 *props, uint32_t count,
	const VkBool32 *present, uint32_t *offsets, float *priorities, VkDeviceQueueCreateInfo *infos)
{
	uint32_t f;
	memset(plan, 0, sizeof(*plan));
	memset(offsets, 0, count * sizeof(*offsets));

	if (!granite_queue_take(props, count, present, offsets, priorities, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT,
	                        0, &plan->family[GRANITE_QUEUE_GRAPHICS], &plan->index[GRANITE_QUEUE_GRAPHICS]))
		return 0;

	if (!granite_queue_take(props, count, present, offsets, priorities, VK_QUEUE_TRANSFER_BIT,
	                        VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, &plan->family[GRANITE_QUEUE_TRANSFER],
	                        &plan->index[GRANITE_QUEUE_TRANSFER]) &&
	    !granite_queue_take(props, count, present, offsets, priorities, VK_QUEUE_COMPUTE_BIT, VK_QUEUE_GRAPHICS_BIT,
	                        &plan->family[GRANITE_QUEUE_TRANSFER], &plan->index[GRANITE_QUEUE_TRANSFER]) &&
	    !granite_queue_take(props, count, present, offsets, priorities, VK_QUEUE_TRANSFER_BIT, 0,
	                        &plan->family[GRANITE_QUEUE_TRANSFER], &plan->index[GRANITE_QUEUE_TRANSFER]))
	{
		plan->family[GRANITE_QUEUE_TRANSFER] = plan->family[GRANITE_QUEUE_GRAPHICS];
		plan->index[GRANITE_QUEUE_TRANSFER] = plan->index[GRANITE_QUEUE_GRAPHICS];
	}

	for (f = 0; f < count; f++)
	{
		VkDeviceQueueCreateInfo *info;
		if (!offsets[f])
			continue;
		info = &infos[plan->num_infos++];
		memset(info, 0, sizeof(*info));
		info->sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		info->queueFamilyIndex = f;
		info->queueCount = offsets[f];
		info->pQueuePriorities = &priorities[f * GRANITE_QUEUE_COUNT];
	}
	return 1;
}
