// What the device worked out before making an image or a buffer, as it was
// before image_create.c: vulkan/image.hpp's image_num_miplevels and
// image_usage_to_features, and from vulkan/device.cpp get_image_view_type,
// the view usage (ImageResourceHolder::setup_view_usage_info), the queue
// family sharing (add_unique_family, fill_buffer_sharing_indices and the
// image's), create_buffer's create info and alignment, and create_image_staging_buffer's layout, in their own
// namespace with the device's state as arguments: the reference
// tests/graniteimagecreate checks the C against.
#pragma once
#include <stdint.h>
#include <algorithm>
#include <vector>
#include <vulkan/vulkan_core.h>
#include "image_format.h"
#define VK_ASSERT(x) ((void)0)
namespace Old
{
static inline uint32_t leading_zeroes(uint32_t x) { return x == 0 ? 32 : uint32_t(__builtin_clz(x)); }
static inline uint32_t floor_log2(uint32_t v) { return 31 - leading_zeroes(v); }
namespace Util { using ::Old::floor_log2; }
static inline uint32_t image_num_miplevels(const VkExtent3D &extent)
{
	uint32_t size = std::max<uint32_t>(std::max<uint32_t>(extent.width, extent.height), extent.depth);
	return Util::floor_log2(size) + 1;
}
static inline VkFormatFeatureFlags image_usage_to_features(VkImageUsageFlags usage)
{
	VkFormatFeatureFlags flags = 0;
	if (usage & VK_IMAGE_USAGE_SAMPLED_BIT)
		flags |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	if (usage & VK_IMAGE_USAGE_STORAGE_BIT)
		flags |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
		flags |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
	if (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
		flags |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;

	return flags;
}
enum { IMAGE_MISC_FORCE_ARRAY_BIT = 1 << 1 };
struct ImageCreateInfo { unsigned width, height, depth, levels; VkFormat format; VkImageType type; unsigned layers;
                         VkImageUsageFlags usage; uint32_t misc; };
static inline VkImageViewType get_image_view_type(const ImageCreateInfo &create_info)
{
	VK_ASSERT(create_info.type == VK_IMAGE_TYPE_2D && create_info.depth == 1);
	if (create_info.layers > 1 || (create_info.misc & IMAGE_MISC_FORCE_ARRAY_BIT))
		return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	return VK_IMAGE_VIEW_TYPE_2D;
}
/* setup_view_usage_info, the format's optimal features an argument */
static VkImageUsageFlags view_usage(VkImageUsageFlags usage, VkFormatFeatureFlags2 optimal)
{
	VkImageUsageFlags view_usage = usage;
	view_usage &= VK_IMAGE_USAGE_SAMPLED_BIT |
			VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT |
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
			VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;

	if (view_usage & VK_IMAGE_USAGE_STORAGE_BIT)
	{
		if ((optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) == 0)
			view_usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
	}
	return view_usage;
}
static void add_unique_family(uint32_t *sharing_indices, uint32_t &count, uint32_t family)
{
	if (family == VK_QUEUE_FAMILY_IGNORED)
		return;

	for (uint32_t i = 0; i < count; i++)
		if (sharing_indices[i] == family)
			return;
	sharing_indices[count++] = family;
}
/* fill_buffer_sharing_indices, the families an argument */
static void fill_buffer_sharing_indices(const uint32_t (&family_indices)[3], VkBufferCreateInfo &info, uint32_t *sharing_indices)
{
	for (auto &i : family_indices)
		add_unique_family(sharing_indices, info.queueFamilyIndexCount, i);

	if (info.queueFamilyIndexCount > 1)
	{
		info.sharingMode = VK_SHARING_MODE_CONCURRENT;
		info.pQueueFamilyIndices = sharing_indices;
	}
	else
	{
		info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		info.queueFamilyIndexCount = 0;
		info.pQueueFamilyIndices = nullptr;
	}
}

/* create_buffer's create info (bufferDeviceAddress and the families as
 * arguments) and memory alignment */
static void buffer_create_info(VkBufferCreateInfo &info, VkDeviceSize size, VkBufferUsageFlags usage, bool bda,
                               const uint32_t (&family_indices)[3], uint32_t *sharing_indices)
{
	info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	info.size = size;
	info.usage = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (bda)
		info.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	fill_buffer_sharing_indices(family_indices, info, sharing_indices);
}
static VkDeviceSize buffer_alignment(VkDeviceSize alignment, VkDeviceSize nonCoherentAtomSize)
{
	alignment = std::max<uint32_t>(alignment, nonCoherentAtomSize);
	// For BDA purposes
	alignment = std::max<uint32_t>(alignment, 16u);
	return alignment;
}

/* create_image_staging_buffer's layout: its size (0 refused) and copies */
/* (format.hpp's texel size, which tests/granitememselect checks the C
 * against) */
static VkDeviceSize staging_layout(const ImageCreateInfo &info, std::vector<VkBufferImageCopy> &blits)
{
	const uint32_t texel = granite_format_texel_size(info.format);
	VkDeviceSize size = 0;

	if (!texel || info.type != VK_IMAGE_TYPE_2D || info.layers != 1 || info.levels == 0)
		return 0;

	for (unsigned level = 0; level < info.levels; level++)
		size += VkDeviceSize(texel) * std::max(info.width >> level, 1u) * std::max(info.height >> level, 1u);

	VkDeviceSize offset = 0;
	for (unsigned level = 0; level < info.levels; level++)
	{
		const uint32_t width = std::max(info.width >> level, 1u);
		const uint32_t height = std::max(info.height >> level, 1u);
		VkBufferImageCopy blit = {};
		blit.bufferOffset = offset;
		blit.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.imageSubresource.mipLevel = level;
		blit.imageSubresource.layerCount = 1;
		blit.imageExtent = { width, height, 1 };
		blits.push_back(blit);
		offset += VkDeviceSize(texel) * width * height;
	}
	return size;
}
}
