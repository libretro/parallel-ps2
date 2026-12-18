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


#ifndef GRANITE_IMAGE_MAKE_H
#define GRANITE_IMAGE_MAKE_H

#include "vulkan_headers.h"
#include "memory_allocator.h"

#define GRANITE_IMAGE_MAX_MIP_VIEWS 16

/* An image's own views: the default one over every level and layer, and
 * one per level when asked for. */
struct granite_image_views
{
	VkImageView view;
	VkImageViewType view_type;
	unsigned mip_view_count;
	VkImageView mip_views[GRANITE_IMAGE_MAX_MIP_VIEWS];
};

#ifdef __cplusplus
extern "C" {
#endif

/* The image @info describes, its memory taken from @allocator (of the
 * type images get) and bound. 1 with *@image and *@alloc; 0 with them
 * all zero, nothing left made. */
int granite_image_make(VkDevice device, const struct VulkanDeviceTable *table, granite_device_allocator *allocator,
	const VkPhysicalDeviceMemoryProperties *mem_props, const VkImageCreateInfo *info, VkImage *image,
	gs_vk_alloc_t *alloc);

/* @image's views, of @format over @levels and @layers (2D, or a 2D array
 * for more than one layer or @force_array), for @view_usage; with
 * @per_level and more than one level, one view per level as well (for
 * sampling and storage only). 1 with *@views; 0 with it all zero, the
 * views made so far destroyed. */
int granite_image_make_views(VkDevice device, const struct VulkanDeviceTable *table, VkImage image, VkFormat format,
	uint32_t levels, uint32_t layers, int force_array, VkImageUsageFlags view_usage, int per_level,
	struct granite_image_views *views);

#ifdef __cplusplus
}
#endif

#endif
