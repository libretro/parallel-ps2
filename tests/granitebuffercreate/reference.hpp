// Device::create_buffer's creation, from git (before buffer_create.c),
// cut down to the part buffer_create.c took over: made, its memory taken
// and bound, its address read.
#pragma once
#include "image_create.h"
#include "memory_select.h"
#include "memory_allocator.h"

namespace Old
{
static int create_buffer(VkDevice device, const VulkanDeviceTable *table, granite_device_allocator *memory,
                         const VkPhysicalDeviceMemoryProperties &mem_props, VkPhysicalDeviceType device_type,
                         VkDeviceSize non_coherent_atom, int bda_feature, const uint32_t *family_indices,
                         unsigned family_count, VkDeviceSize size, VkBufferUsageFlags usage, int domain,
                         VkBuffer &buffer, gs_vk_alloc_t &alloc, uint32_t &out_type, VkDeviceAddress &out_bda)
{
	VkBufferCreateInfo info;
	uint32_t sharing_indices[2];
	granite_buffer_create_info(&info, size, usage, bda_feature, family_indices, family_count, sharing_indices);

	if (table->vkCreateBuffer(device, &info, nullptr, &buffer) != VK_SUCCESS)
		return 0;

	VkMemoryRequirements2 reqs = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
	VkBufferMemoryRequirementsInfo2 req_info = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2 };
	req_info.buffer = buffer;
	table->vkGetBufferMemoryRequirements2(device, &req_info, &reqs);

	reqs.memoryRequirements.alignment = granite_buffer_alignment(reqs.memoryRequirements.alignment, non_coherent_atom);

	uint32_t memory_type = granite_find_memory_type_for_domain(&mem_props, device_type, domain,
	                                                           reqs.memoryRequirements.memoryTypeBits);
	if (memory_type == UINT32_MAX)
	{
		table->vkDestroyBuffer(device, buffer, nullptr);
		return 0;
	}

	const unsigned mode = unsigned(granite_buffer_allocation_mode(domain, usage));

	if (!granite_device_allocator_allocate_buffer(memory, reqs.memoryRequirements.size,
	                                              reqs.memoryRequirements.alignment, mode, memory_type, &alloc))
	{
		const int fallback_domain = granite_buffer_fallback_domain(domain);
		memory_type = granite_find_memory_type_for_domain(&mem_props, device_type, fallback_domain,
		                                                  reqs.memoryRequirements.memoryTypeBits);
		if (memory_type == UINT32_MAX || fallback_domain == domain ||
		    !granite_device_allocator_allocate_buffer(memory, reqs.memoryRequirements.size,
		                                              reqs.memoryRequirements.alignment, mode, memory_type, &alloc))
		{
			table->vkDestroyBuffer(device, buffer, nullptr);
			return 0;
		}
	}

	if (table->vkBindBufferMemory(device, buffer, alloc.memory, alloc.offset) != VK_SUCCESS)
	{
		granite_device_allocator_free(memory, &alloc);
		table->vkDestroyBuffer(device, buffer, nullptr);
		return 0;
	}

	VkDeviceAddress bda = 0;
	if (bda_feature)
	{
		VkBufferDeviceAddressInfo bda_info = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
		bda_info.buffer = buffer;
		bda = table->vkGetBufferDeviceAddress(device, &bda_info);
	}
	out_type = memory_type;
	out_bda = bda;
	return 1;
}

// Device::create_buffer_view's making of the view, from git.
static int create_buffer_view(VkDevice device, const VulkanDeviceTable *table, VkBuffer buffer, VkFormat format,
                              VkDeviceSize offset, VkDeviceSize range, VkBufferView &out)
{
	VkBufferViewCreateInfo vk_info = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
	VkBufferView view = VK_NULL_HANDLE;
	vk_info.buffer = buffer;
	vk_info.format = format;
	vk_info.offset = offset;
	vk_info.range = range;
	if (table->vkCreateBufferView(device, &vk_info, nullptr, &view) != VK_SUCCESS)
		return 0;
	out = view;
	return 1;
}
}
