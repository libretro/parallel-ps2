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
#include "granite_handles.h"
#include <retro_atomic.h>
#include <retro_inline.h>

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

/* granite_image_info's misc */
#define GRANITE_IMAGE_MISC_FORCE_ARRAY_BIT (1u << 1)           /* a 2D array view even of one layer */
#define GRANITE_IMAGE_MISC_PER_LEVEL_VIEWS_BIT (1u << 14)      /* a view of each level as well */

/* What an image is asked for as (granite_image_info_sampled /
 * _render_target fill one in). */
struct granite_image_info
{
	uint32_t width;
	uint32_t height;
	uint32_t depth;
	uint32_t levels; /* (0: the full chain) */
	uint32_t layers;
	VkFormat format;
	VkImageType type;
	VkImageUsageFlags usage;
	VkSampleCountFlagBits samples;
	VkImageCreateFlags flags;
	unsigned misc; /* GRANITE_IMAGE_MISC_* */
	VkImageLayout initial_layout;
};

/* A made image: its info as made (usage and levels as they came out). */
struct granite_image
{
	VkImage image;
	gs_vk_alloc_t alloc;
	struct granite_image_info info;
};

struct granite_cached_render_pass;
struct granite_object_caches;

/* An image as a handle: refcounted, with its descriptor cookie and its
 * owner, its own views, and, for a colour attachment of one level and
 * layer, the framebuffer of its view for its compatible pass. */
typedef struct granite_image_handle
{
	retro_atomic_int_t refs;
	uint64_t cookie;
	const granite_handle_owner *owner;
	struct granite_image state;
	struct granite_image_views views; /* (all null for an image made without) */
	VkFramebuffer framebuffer;
	const struct granite_cached_render_pass *compatible_render_pass;
} granite_image_handle;

#ifdef __cplusplus
extern "C" {
#endif

/* A 2D image of one level and layer: sampled, read-only once made. */
void granite_image_info_sampled(struct granite_image_info *info, uint32_t width, uint32_t height, VkFormat format);
/* A 2D colour attachment of one level and layer, copied to and from. */
void granite_image_info_render_target(struct granite_image_info *info, uint32_t width, uint32_t height,
	VkFormat format);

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

/* @handle holding @state and @views, one reference, for @owner; the
 * framebuffer made when it is a colour attachment of one level and layer
 * (its compatible pass from @caches). */
void granite_image_handle_init(granite_image_handle *handle, const granite_handle_owner *owner, uint64_t cookie,
	const struct granite_image *state, const struct granite_image_views *views,
	struct granite_object_caches *caches);

#ifdef __cplusplus
}
#endif

static INLINE void granite_image_retain(granite_image_handle *handle)
{
	retro_atomic_fetch_add_int(&handle->refs, 1);
}

/* The last one: to the owner (granite_handles.h). */
static INLINE void granite_image_release(granite_image_handle *handle)
{
	if (retro_atomic_fetch_sub_int(&handle->refs, 1) == 1)
		handle->owner->retire_image(handle->owner->device, handle);
}

/* A level's size: never below 1. */
static INLINE uint32_t granite_image_width(const granite_image_handle *handle, uint32_t lod)
{
	const uint32_t w = handle->state.info.width >> lod;
	return w ? w : 1u;
}

static INLINE uint32_t granite_image_height(const granite_image_handle *handle, uint32_t lod)
{
	const uint32_t h = handle->state.info.height >> lod;
	return h ? h : 1u;
}

/* A level's own view, when the image has one per level; else the whole. */
static INLINE VkImageView granite_image_mip_view(const granite_image_handle *handle, unsigned level)
{
	return handle->views.mip_view_count ? handle->views.mip_views[level] : handle->views.view;
}

#endif
