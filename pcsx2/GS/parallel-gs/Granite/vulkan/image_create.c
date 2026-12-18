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

/* What making an image works out (image_create.h). */

#include <string.h>

#include "image_create.h"
#include "image_format.h"

VkDeviceSize granite_image_upload_layout(VkFormat format, VkImageType type,
	uint32_t width, uint32_t height, uint32_t layers, uint32_t levels,
	VkBufferImageCopy *blits)
{
	const uint32_t texel = granite_format_texel_size(format);
	VkDeviceSize offset = 0;
	uint32_t level;

	if (!texel || type != VK_IMAGE_TYPE_2D || layers != 1 || levels == 0 || levels > GRANITE_IMAGE_MAX_LEVELS)
		return 0;

	for (level = 0; level < levels; level++)
	{
		const uint32_t w = (width >> level) ? (width >> level) : 1u;
		const uint32_t h = (height >> level) ? (height >> level) : 1u;
		VkBufferImageCopy *blit = &blits[level];
		memset(blit, 0, sizeof(*blit));
		blit->bufferOffset = offset;
		blit->imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit->imageSubresource.mipLevel = level;
		blit->imageSubresource.layerCount = 1;
		blit->imageExtent.width = w;
		blit->imageExtent.height = h;
		blit->imageExtent.depth = 1;
		offset += (VkDeviceSize)texel * w * h;
	}
	return offset;
}

uint32_t granite_queue_sharing(const uint32_t *families, unsigned count, uint32_t *sharing)
{
	uint32_t n = 0, k;
	unsigned i;
	for (i = 0; i < count; i++)
	{
		if (families[i] == VK_QUEUE_FAMILY_IGNORED)
			continue;
		for (k = 0; k < n && sharing[k] != families[i]; k++)
			;
		if (k == n)
			sharing[n++] = families[i];
	}
	return n;
}

void granite_buffer_create_info(VkBufferCreateInfo *info, VkDeviceSize size, VkBufferUsageFlags usage,
	int device_address, const uint32_t *families, unsigned count, uint32_t *sharing)
{
	memset(info, 0, sizeof(*info));
	info->sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info->size = size;
	info->usage = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (device_address)
		info->usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info->queueFamilyIndexCount = granite_queue_sharing(families, count, sharing);
	if (info->queueFamilyIndexCount > 1)
	{
		info->sharingMode = VK_SHARING_MODE_CONCURRENT;
		info->pQueueFamilyIndices = sharing;
	}
	else
		info->queueFamilyIndexCount = 0;
}

VkDeviceSize granite_buffer_alignment(VkDeviceSize required, VkDeviceSize non_coherent_atom)
{
	if (required < non_coherent_atom)
		required = non_coherent_atom;
	return required < 16 ? 16 : required;
}

uint32_t granite_image_num_levels(uint32_t width, uint32_t height, uint32_t depth)
{
	uint32_t size = width > height ? width : height, levels = 0;
	if (depth > size)
		size = depth;
	/* (floor(log2(size)) + 1; a zero extent has one) */
	do
		levels++;
	while (size >>= 1);
	return levels;
}

VkFormatFeatureFlags granite_image_usage_features(VkImageUsageFlags usage)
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

VkImageViewType granite_image_view_type(uint32_t layers, int force_array)
{
	return (layers > 1 || force_array) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
}

VkImageUsageFlags granite_image_view_usage(VkImageUsageFlags usage, int storage_supported)
{
	usage &= VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT |
	         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
	         VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
	if (!storage_supported)
		usage &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;
	return usage;
}

int granite_image_view_create(VkDevice device, const struct VulkanDeviceTable *table,
	const VkImageViewCreateInfo *info, VkImageUsageFlags usage, VkImageView *view)
{
	VkImageViewUsageCreateInfo usage_info;
	VkImageViewCreateInfo chained = *info;

	memset(&usage_info, 0, sizeof(usage_info));
	usage_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
	usage_info.usage = usage;
	usage_info.pNext = info->pNext;
	chained.pNext = &usage_info;
	*view = VK_NULL_HANDLE;
	return table->vkCreateImageView(device, &chained, NULL, view) == VK_SUCCESS;
}
