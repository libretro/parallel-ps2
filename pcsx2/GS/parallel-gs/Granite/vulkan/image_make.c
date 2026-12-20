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

#include "image_make.h"
#include "image_create.h"
#include "object_cache.h"
#include "render_pass.h"
#include "memory_select.h"
#include "../util/logging.h"

int granite_image_make(VkDevice device, const struct VulkanDeviceTable *table, granite_device_allocator *allocator,
	const VkPhysicalDeviceMemoryProperties *mem_props, const VkImageCreateInfo *info, VkImage *image,
	gs_vk_alloc_t *alloc)
{
	VkMemoryRequirements reqs;
	uint32_t memory_type;

	*image = VK_NULL_HANDLE;
	memset(alloc, 0, sizeof(*alloc));
	if (table->vkCreateImage(device, info, NULL, image) != VK_SUCCESS)
	{
		*image = VK_NULL_HANDLE;
		pgs_log(3, "Failed to create image in vkCreateImage.\n");
		return 0;
	}

	table->vkGetImageMemoryRequirements(device, *image, &reqs);
	memory_type = granite_image_memory_type(mem_props, reqs.memoryTypeBits);
	if (memory_type == UINT32_MAX)
		pgs_log(3, "Failed to find memory type.\n");
	else if (!granite_device_allocator_allocate_image(allocator, reqs.size, reqs.alignment,
	                                                  (unsigned)granite_image_allocation_mode(info->usage), memory_type,
	                                                  *image, alloc))
		pgs_log(3, "Failed to allocate image memory (type %u, size: %u).\n", (unsigned)memory_type,
		        (unsigned)reqs.size);
	else if (table->vkBindImageMemory(device, *image, alloc->memory, alloc->offset) != VK_SUCCESS)
		pgs_log(3, "Failed to bind image memory.\n");
	else
		return 1;

	pgs_log(3, "Failed to allocate memory for image.\n");
	{
		granite_retired_image made;
		made.image = *image;
		made.alloc = *alloc;
		granite_device_allocator_destroy_image(allocator, &made);
	}
	*image = VK_NULL_HANDLE;
	memset(alloc, 0, sizeof(*alloc));
	return 0;
}

void granite_image_info_sampled(struct granite_image_info *info, uint32_t width, uint32_t height, VkFormat format)
{
	memset(info, 0, sizeof(*info));
	info->width = width;
	info->height = height;
	info->depth = 1;
	info->levels = 1;
	info->layers = 1;
	info->format = format;
	info->type = VK_IMAGE_TYPE_2D;
	info->usage = VK_IMAGE_USAGE_SAMPLED_BIT;
	info->samples = VK_SAMPLE_COUNT_1_BIT;
	info->initial_layout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
}

void granite_image_info_render_target(struct granite_image_info *info, uint32_t width, uint32_t height,
	VkFormat format)
{
	granite_image_info_sampled(info, width, height, format);
	info->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
	              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	info->initial_layout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
}

static void granite_image_views_destroy(VkDevice device, const struct VulkanDeviceTable *table,
	struct granite_image_views *views)
{
	unsigned i;
	if (views->view != VK_NULL_HANDLE)
		table->vkDestroyImageView(device, views->view, NULL);
	for (i = 0; i < views->mip_view_count; i++)
		table->vkDestroyImageView(device, views->mip_views[i], NULL);
	memset(views, 0, sizeof(*views));
}

int granite_image_make_views(VkDevice device, const struct VulkanDeviceTable *table, VkImage image, VkFormat format,
	uint32_t levels, uint32_t layers, int force_array, VkImageUsageFlags view_usage, int per_level,
	struct granite_image_views *views)
{
	VkImageViewCreateInfo info;
	uint32_t level;

	memset(views, 0, sizeof(*views));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = image;
	info.format = format;
	info.viewType = granite_image_view_type(layers, force_array);
	info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	info.subresourceRange.levelCount = levels;
	info.subresourceRange.layerCount = layers;
	views->view_type = info.viewType;

	if (!granite_image_view_create(device, table, &info, view_usage, &views->view))
		goto fail;

	if (!per_level || levels <= 1)
		return 1;
	if (levels > GRANITE_IMAGE_MAX_MIP_VIEWS)
		goto fail;

	view_usage &= VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
	info.subresourceRange.levelCount = 1;
	for (level = 0; level < levels; level++)
	{
		info.subresourceRange.baseMipLevel = level;
		if (!granite_image_view_create(device, table, &info, view_usage, &views->mip_views[views->mip_view_count]))
			goto fail;
		views->mip_view_count++;
	}
	return 1;

fail:
	granite_image_views_destroy(device, table, views);
	return 0;
}

void granite_image_handle_init(granite_image_handle *handle, const granite_handle_owner *owner, uint64_t cookie,
	const struct granite_image *state, const struct granite_image_views *views,
	struct granite_object_caches *caches)
{
	const struct granite_image_info *info = &state->info;
	memset(handle, 0, sizeof(*handle));
	retro_atomic_int_init(&handle->refs, 1);
	handle->cookie = cookie;
	handle->owner = owner;
	handle->state = *state;
	handle->views = *views;

	if (views->view != VK_NULL_HANDLE && (info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && info->levels == 1 &&
	    info->layers == 1)
	{
		/* (a compatible pass: any clear, load and store) */
		const uint32_t format = (uint32_t)info->format;
		const uint32_t samples = (uint32_t)info->samples;
		handle->compatible_render_pass =
			granite_caches_request_render_pass(caches, 1, &format, &samples, 0, 0, 0, 1);
		if (handle->compatible_render_pass)
			handle->framebuffer = granite_framebuffer_create(caches->device, caches->table,
			                                                 handle->compatible_render_pass->render_pass, views->view,
			                                                 info->width, info->height);
	}
}
