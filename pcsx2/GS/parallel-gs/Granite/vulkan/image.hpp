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

#pragma once

#include "vulkan_common.hpp"
#include "image_format.h"
#include "image_make.h"
#include "object_cache.h"
#include "memory_allocator.hpp"
#include "vulkan_headers.h"
#include <algorithm>

namespace Vulkan
{
class Device;

class Image;
typedef ::granite_cached_render_pass RenderPass; /* (object_cache.h) */

class Image;

struct ImageDeleter
{
	void operator()(Image *image);
};

class Image : public Util::IntrusivePtrEnabled<Image, ImageDeleter, HandleCounter>,
              public Cookie
{
public:
	friend struct ImageDeleter;

	~Image();

	Image(Image &&) = delete;

	Image &operator=(Image &&) = delete;

	/* Every level and layer: what attachments and plain sampling use. */
	VkImageView get_view() const
	{
		VK_ASSERT(views.view != VK_NULL_HANDLE);
		return views.view;
	}

	/* A level's own view, when the image has one per level (held in the
	 * image itself, no list made for each image); else the whole. */
	VkImageView get_mip_view(unsigned level) const
	{
		VK_ASSERT(views.view != VK_NULL_HANDLE);
		if (!views.mip_view_count)
			return views.view;
		VK_ASSERT(level < views.mip_view_count);
		return views.mip_views[level];
	}

	VkFormat get_format() const
	{
		return state.info.format;
	}

	/* A colour attachment image of one level and layer is also a
	 * framebuffer, made with its view, for its compatible pass. */
	VkFramebuffer get_framebuffer() const
	{
		return framebuffer;
	}

	const RenderPass *get_compatible_render_pass() const
	{
		return compatible_render_pass;
	}

	VkImage get_image() const
	{
		return state.image;
	}

	uint32_t get_width(uint32_t lod = 0) const
	{
		return std::max<uint32_t>(1u, state.info.width >> lod);
	}

	uint32_t get_height(uint32_t lod = 0) const
	{
		return std::max<uint32_t>(1u, state.info.height >> lod);
	}

	const granite_image_info &get_create_info() const
	{
		return state.info;
	}

private:
	friend class Util::ThreadSafeObjectPool<Image>;

	Image(Device *device, const granite_image &state, const granite_image_views &views);

	Device *device;
	granite_image state;       /* (image_make.h) */
	granite_image_views views; /* (all null for an image made without) */
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	const RenderPass *compatible_render_pass = nullptr;
};

using ImageHandle = Util::IntrusivePtr<Image>;

}
