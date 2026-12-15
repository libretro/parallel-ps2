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

#ifndef GRANITE_QUEUE_PLAN_H
#define GRANITE_QUEUE_PLAN_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* Which queues the device is made with (queue_plan.c): every pass on one
 * graphics-and-compute queue, which can present to the surface if there
 * is one; uploads on a second queue: a transfer-only (DMA) family, else a
 * compute family without graphics, else another graphics queue, else the
 * graphics queue itself. */

#define GRANITE_QUEUE_GRAPHICS 0
#define GRANITE_QUEUE_TRANSFER 1
#define GRANITE_QUEUE_COUNT 2

typedef struct granite_queue_plan
{
	/* each queue's family and index in it */
	uint32_t family[GRANITE_QUEUE_COUNT];
	uint32_t index[GRANITE_QUEUE_COUNT];
	/* the device's queue create infos, one per family used, in family
	 * order, pointing into priorities */
	uint32_t num_infos;
} granite_queue_plan;

#ifdef __cplusplus
extern "C" {
#endif

/* The plan for @count families with @props; @present says which can
 * present to the surface (NULL: there is none). @infos and @priorities
 * hold @count entries each (each priority row GRANITE_QUEUE_COUNT long),
 * @offsets @count words of scratch. 0 when there is no graphics queue. */
int granite_queue_plan_make(granite_queue_plan *plan, const VkQueueFamilyProperties2 *props, uint32_t count,
	const VkBool32 *present, uint32_t *offsets, float *priorities, VkDeviceQueueCreateInfo *infos);

#ifdef __cplusplus
}
#endif

#endif
