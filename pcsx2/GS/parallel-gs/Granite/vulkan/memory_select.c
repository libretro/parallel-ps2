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

/* Memory type choice (memory_select.h). */

#include "memory_select.h"
#include "memory_allocator.h"

uint32_t granite_find_memory_type(const VkPhysicalDeviceMemoryProperties *props,
	uint32_t required, uint32_t mask)
{
	uint32_t valid = 0, device_local = 0, i;

	for (i = 0; i < props->memoryTypeCount; i++)
	{
		uint32_t flags;
		if (!(mask & (1u << i)))
			continue;
		flags = props->memoryTypes[i].propertyFlags;
		if ((flags & required) != required)
			continue;
		valid |= 1u << i;
		if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
			device_local |= 1u << i;
	}

	/* keep off device local memory if there is other (when asked for
	 * device local memory, every valid type is) */
	if (valid != device_local)
		valid &= ~device_local;

	if (!valid)
		return UINT32_MAX;
	for (i = 0; !(valid & 1u); i++)
		valid >>= 1;
	return i;
}

uint32_t granite_find_memory_type_for_domain(const VkPhysicalDeviceMemoryProperties *props,
	VkPhysicalDeviceType device_type, int domain, uint32_t mask)
{
	const uint32_t dl = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	const uint32_t hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
	const uint32_t hc = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	const uint32_t ca = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	uint32_t prio[3] = { 0, 0, 0 };
	unsigned n = 3, i;

	switch (domain)
	{
	case GRANITE_BUFFER_DOMAIN_DEVICE:
		/* (then "any type": a device without device local memory) */
		prio[0] = dl;
		prio[1] = 0;
		n = 2;
		break;
	case GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST:
		prio[0] = hv | dl | hc;
		prio[1] = hv | hc;
		n = 2;
		break;
	case GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST_PREFER_DEVICE:
		prio[0] = hv | dl | hc;
		prio[1] = dl;
		n = 2;
		break;
	case GRANITE_BUFFER_DOMAIN_HOST:
		prio[0] = hv | hc;
		prio[1] = hv;
		n = 2;
		break;
	case GRANITE_BUFFER_DOMAIN_CACHED_HOST:
		prio[0] = hv | ca;
		prio[1] = hv;
		n = 2;
		break;
	case GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE:
		prio[0] = dl | hv | ca | hc;
		prio[1] = dl | hv | ca;
		/* RADV can report split heaps on an iGPU: there, host visible
		 * memory is no slower than "device local" */
		prio[2] = device_type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? (hv | ca) : dl;
		break;
	default: /* (no such domain: any type, as before) */
		prio[0] = 0;
		n = 1;
		break;
	}

	for (i = 0; i < n; i++)
	{
		const uint32_t index = granite_find_memory_type(props, prio[i], mask);
		if (index != UINT32_MAX)
			return index;
	}
	return UINT32_MAX;
}

uint32_t granite_image_memory_type(const VkPhysicalDeviceMemoryProperties *props, uint32_t mask)
{
	const uint32_t index = granite_find_memory_type(props, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mask);
	return index != UINT32_MAX ? index : granite_find_memory_type(props, 0, mask);
}

int granite_memory_type_host_visible(const VkPhysicalDeviceMemoryProperties *props, uint32_t type)
{
	return (props->memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
}

int granite_buffer_allocation_mode(int domain, VkBufferUsageFlags usage)
{
	if (domain == GRANITE_BUFFER_DOMAIN_DEVICE &&
	    (usage & (VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)))
		return GRANITE_ALLOCATION_LINEAR_DEVICE_HIGH_PRIORITY;
	if (domain == GRANITE_BUFFER_DOMAIN_DEVICE || domain == GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST_PREFER_DEVICE)
		return GRANITE_ALLOCATION_LINEAR_DEVICE;
	return GRANITE_ALLOCATION_LINEAR_HOST_MAPPABLE;
}

int granite_image_allocation_mode(VkImageUsageFlags usage)
{
	return (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT)) ?
	       GRANITE_ALLOCATION_OPTIMAL_RENDER_TARGET : GRANITE_ALLOCATION_OPTIMAL_RESOURCE;
}

int granite_buffer_fallback_domain(int domain)
{
	if (domain == GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST)
		return GRANITE_BUFFER_DOMAIN_HOST;
	if (domain == GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST_PREFER_DEVICE)
		return GRANITE_BUFFER_DOMAIN_DEVICE;
	return domain;
}
