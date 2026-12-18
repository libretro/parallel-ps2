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

#ifndef GRANITE_IMAGE_CREATE_H
#define GRANITE_IMAGE_CREATE_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* What making an image or a buffer works out before the driver is asked
 * (image_create.c): an upload's layout, the queue families sharing it, its
 * levels, the format features its usage needs, and its views. */

/* (a 2D image's levels, past 2^31 texels on a side) */
#define GRANITE_IMAGE_MAX_LEVELS 32

#ifdef __cplusplus
extern "C" {
#endif

/* An upload's levels tightly packed, one copy each into @blits (up to
 * GRANITE_IMAGE_MAX_LEVELS): its size in bytes, 0 for an image the upload
 * does not take (not 2D of one layer and known levels, or a format whose
 * texel size is not known). */
VkDeviceSize granite_image_upload_layout(VkFormat format, VkImageType type,
	uint32_t width, uint32_t height, uint32_t layers, uint32_t levels,
	VkBufferImageCopy *blits);

/* The distinct queue families of @families (VK_QUEUE_FAMILY_IGNORED left
 * out) into @sharing, in order: how many. */
uint32_t granite_queue_sharing(const uint32_t *families, unsigned count, uint32_t *sharing);

/* A buffer's create info: transfers both ways added, and device addresses
 * (@device_address); shared by the distinct families of @families,
 * concurrently when more than one (@sharing holds them, QUEUE_INDEX_COUNT
 * of room). */
void granite_buffer_create_info(VkBufferCreateInfo *info, VkDeviceSize size, VkBufferUsageFlags usage,
	int device_address, const uint32_t *families, unsigned count, uint32_t *sharing);

/* A buffer's memory alignment: at least the non-coherent atom (a mapped
 * range is flushed in whole atoms) and 16 (device addresses). */
VkDeviceSize granite_buffer_alignment(VkDeviceSize required, VkDeviceSize non_coherent_atom);

/* A full mip chain's levels. */
uint32_t granite_image_num_levels(uint32_t width, uint32_t height, uint32_t depth);

/* The format features an image's usage needs. */
VkFormatFeatureFlags granite_image_usage_features(VkImageUsageFlags usage);

/* A 2D image's view: an array for more than one layer or when forced. */
VkImageViewType granite_image_view_type(uint32_t layers, int force_array);

/* The usage a view takes from its image's: the view usages, storage only
 * where the format's optimal tiling has it (@storage_supported). */
VkImageUsageFlags granite_image_view_usage(VkImageUsageFlags usage, int storage_supported);

/* The view @info describes, made for @usage of its image (the usage
 * chained in front of whatever @info chains), into *@view; 0 (and
 * *@view VK_NULL_HANDLE) when the driver refuses it. */
int granite_image_view_create(VkDevice device, const struct VulkanDeviceTable *table,
	const VkImageViewCreateInfo *info, VkImageUsageFlags usage, VkImageView *view);

#ifdef __cplusplus
}
#endif

#endif
