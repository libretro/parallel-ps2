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


#include <string.h>

#include "buffer_create.h"
#include "image_create.h"
#include "memory_select.h"
#include "../util/logging.h"

/* (vulkan_common.hpp's QUEUE_INDEX_COUNT: the most families a buffer is
 * shared by) */
#define GRANITE_BUFFER_MAX_FAMILIES 2

int granite_buffer_make(VkDevice device, const struct VulkanDeviceTable *table, granite_device_allocator *allocator,
	const VkPhysicalDeviceMemoryProperties *mem_props, VkPhysicalDeviceType device_type,
	VkDeviceSize non_coherent_atom, int device_address, const uint32_t *families, unsigned family_count,
	VkDeviceSize size, VkBufferUsageFlags usage, int domain, VkBuffer *buffer, gs_vk_alloc_t *alloc,
	uint32_t *memory_type, VkDeviceAddress *bda)
{
	VkBufferCreateInfo info;
	uint32_t sharing[GRANITE_BUFFER_MAX_FAMILIES];
	VkMemoryRequirements2 reqs;
	VkBufferMemoryRequirementsInfo2 req_info;
	VkDeviceSize alignment;
	unsigned mode;
	uint32_t type;

	*buffer = VK_NULL_HANDLE;
	memset(alloc, 0, sizeof(*alloc));
	*memory_type = UINT32_MAX;
	*bda = 0;
	if (family_count > GRANITE_BUFFER_MAX_FAMILIES)
		return 0;

	granite_buffer_create_info(&info, size, usage, device_address, families, family_count, sharing);
	if (table->vkCreateBuffer(device, &info, NULL, buffer) != VK_SUCCESS)
	{
		*buffer = VK_NULL_HANDLE;
		return 0;
	}

	memset(&reqs, 0, sizeof(reqs));
	reqs.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
	memset(&req_info, 0, sizeof(req_info));
	req_info.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
	req_info.buffer = *buffer;
	table->vkGetBufferMemoryRequirements2(device, &req_info, &reqs);
	alignment = granite_buffer_alignment(reqs.memoryRequirements.alignment, non_coherent_atom);

	type = granite_find_memory_type_for_domain(mem_props, device_type, domain, reqs.memoryRequirements.memoryTypeBits);
	if (type == UINT32_MAX)
	{
		pgs_log(3, "Failed to find memory type.\n");
		goto fail_buffer;
	}

	mode = (unsigned)granite_buffer_allocation_mode(domain, usage);
	if (!granite_device_allocator_allocate_buffer(allocator, reqs.memoryRequirements.size, alignment, mode, type,
	                                              alloc))
	{
		/* the linked domains are scarce: on to host or device memory */
		const int fallback = granite_buffer_fallback_domain(domain);
		if (fallback != domain)
			pgs_log(2, "Exhausted %s memory, falling back to %s.\n",
			        domain == GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST ? "LinkedDeviceHost" :
			                                                            "LinkedDeviceHostPreferDevice",
			        fallback == GRANITE_BUFFER_DOMAIN_HOST ? "host" : "device");

		type = granite_find_memory_type_for_domain(mem_props, device_type, fallback,
		                                           reqs.memoryRequirements.memoryTypeBits);
		if (type == UINT32_MAX || fallback == domain ||
		    !granite_device_allocator_allocate_buffer(allocator, reqs.memoryRequirements.size, alignment, mode, type,
		                                              alloc))
		{
			pgs_log(3, "Failed to allocate fallback memory.\n");
			goto fail_buffer;
		}
	}

	if (table->vkBindBufferMemory(device, *buffer, alloc->memory, alloc->offset) != VK_SUCCESS)
	{
		granite_device_allocator_free(allocator, alloc);
		goto fail_buffer;
	}

	if (device_address)
	{
		VkBufferDeviceAddressInfo bda_info;
		memset(&bda_info, 0, sizeof(bda_info));
		bda_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
		bda_info.buffer = *buffer;
		*bda = table->vkGetBufferDeviceAddress(device, &bda_info);
	}
	*memory_type = type;
	return 1;

fail_buffer:
	table->vkDestroyBuffer(device, *buffer, NULL);
	*buffer = VK_NULL_HANDLE;
	memset(alloc, 0, sizeof(*alloc));
	return 0;
}
