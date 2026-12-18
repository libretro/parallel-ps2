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

// Device::create_image's making of the image and its memory
// (allocate_image_memory), from git; the one change, marked, is the fix
// for memory leaked when the bind failed.
static int create_image(VkDevice device, const VulkanDeviceTable *table, granite_device_allocator *memory,
                        const VkPhysicalDeviceMemoryProperties &mem_props, const VkImageCreateInfo &info,
                        VkImage &out_image, gs_vk_alloc_t &out_alloc)
{
	VkImage image = VK_NULL_HANDLE;
	gs_vk_alloc_t allocation = {};
	if (table->vkCreateImage(device, &info, nullptr, &image) != VK_SUCCESS)
		return 0;

	VkMemoryRequirements reqs;
	table->vkGetImageMemoryRequirements(device, image, &reqs);
	const uint32_t memory_type = granite_image_memory_type(&mem_props, reqs.memoryTypeBits);
	bool ok = false, bound_failed = false;
	if (memory_type != UINT32_MAX)
	{
		const unsigned mode = unsigned(granite_image_allocation_mode(info.usage));
		if (granite_device_allocator_allocate_image(memory, reqs.size, reqs.alignment, mode, memory_type, image,
		                                            &allocation))
		{
			if (table->vkBindImageMemory(device, image, allocation.memory, allocation.offset) == VK_SUCCESS)
				ok = true;
			else
				bound_failed = true;
		}
	}
	if (!ok)
	{
		/* (the holder's cleanup) */
		table->vkDestroyImage(device, image, nullptr);
		if (bound_failed) /* FIX: the allocation was leaked */
			granite_device_allocator_free(memory, &allocation);
		return 0;
	}
	out_image = image;
	out_alloc = allocation;
	return 1;
}

// ImageResourceHolder::create_default_views and its cleanup of the views,
// from git.
static int create_views(VkDevice device, const VulkanDeviceTable *table, VkImage image, VkFormat format,
                        uint32_t levels, uint32_t layers, bool force_array, VkImageUsageFlags view_usage,
                        bool create_mip_level_views, VkImageView &out_view, VkImageViewType &out_type,
                        VkImageView *out_mips, unsigned &out_mip_count)
{
	VkImageView image_view = VK_NULL_HANDLE;
	VkImageView mip_views[16] = {};
	unsigned mip_view_count = 0;
	VkImageViewCreateInfo view_info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	view_info.image = image;
	view_info.format = format;
	view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_info.viewType = granite_image_view_type(layers, force_array);
	view_info.subresourceRange.levelCount = levels;
	view_info.subresourceRange.layerCount = layers;
	const VkImageViewType default_view_type = view_info.viewType;

	bool ok = granite_image_view_create(device, table, &view_info, view_usage, &image_view) != 0;
	if (ok && create_mip_level_views)
	{
		if (view_info.subresourceRange.levelCount > 1)
		{
			if (view_info.subresourceRange.levelCount > 16)
				ok = false;
			else
			{
				VkImageUsageFlags usage = view_usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);
				auto info = view_info;
				for (unsigned level = 0; ok && level < view_info.subresourceRange.levelCount; level++)
				{
					info.subresourceRange.baseMipLevel = level;
					info.subresourceRange.levelCount = 1;
					VkImageView mip_view = VK_NULL_HANDLE;
					if (!granite_image_view_create(device, table, &info, usage, &mip_view))
						ok = false;
					else
						mip_views[mip_view_count++] = mip_view;
				}
			}
		}
	}
	if (!ok)
	{
		if (image_view)
			table->vkDestroyImageView(device, image_view, nullptr);
		for (unsigned i = 0; i < mip_view_count; i++)
			if (mip_views[i])
				table->vkDestroyImageView(device, mip_views[i], nullptr);
		return 0;
	}
	out_view = image_view;
	out_type = default_view_type;
	out_mip_count = mip_view_count;
	for (unsigned i = 0; i < mip_view_count; i++)
		out_mips[i] = mip_views[i];
	return 1;
}

// ImageCreateInfo and its two factories, from git (image.hpp).
struct ImageCreateInfo
{
	unsigned width = 0;
	unsigned height = 0;
	unsigned depth = 1;
	unsigned levels = 1;
	VkFormat format = VK_FORMAT_UNDEFINED;
	VkImageType type = VK_IMAGE_TYPE_2D;
	unsigned layers = 1;
	VkImageUsageFlags usage = 0;
	VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
	VkImageCreateFlags flags = 0;
	uint32_t misc = 0;
	VkImageLayout initial_layout = VK_IMAGE_LAYOUT_GENERAL;

	static ImageCreateInfo immutable_2d_image(unsigned width, unsigned height, VkFormat format)
	{
		ImageCreateInfo info;
		info.width = width;
		info.height = height;
		info.depth = 1;
		info.levels = 1;
		info.format = format;
		info.type = VK_IMAGE_TYPE_2D;
		info.layers = 1;
		info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
		info.samples = VK_SAMPLE_COUNT_1_BIT;
		info.flags = 0;
		info.initial_layout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
		return info;
	}

	static ImageCreateInfo render_target(unsigned width, unsigned height, VkFormat format)
	{
		ImageCreateInfo info;
		info.width = width;
		info.height = height;
		info.depth = 1;
		info.levels = 1;
		info.format = format;
		info.type = VK_IMAGE_TYPE_2D;
		info.layers = 1;
		info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
		             VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

		info.samples = VK_SAMPLE_COUNT_1_BIT;
		info.flags = 0;
		info.misc = 0;
		info.initial_layout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
		return info;
	}
};
}
