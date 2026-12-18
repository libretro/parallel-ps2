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
#include "memory_allocator.hpp"
#include "vulkan_headers.h"
#include <algorithm>

namespace Vulkan
{
class Device;

class Image;
class RenderPass;

struct ImageViewCreateInfo
{
	const Image *image = nullptr;
	VkFormat format = VK_FORMAT_UNDEFINED;
	unsigned levels = 1;
	unsigned layers = 1;
	VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
};

class ImageView;

struct ImageViewDeleter
{
	void operator()(ImageView *view);
};

class ImageView : public Util::IntrusivePtrEnabled<ImageView, ImageViewDeleter, HandleCounter>,
                  public Cookie
{
public:
	friend struct ImageViewDeleter;

	ImageView(Device *device, const granite_image_views &views, const ImageViewCreateInfo &info);

	~ImageView();

	/* Every level and layer: what attachments and plain sampling use. */
	VkImageView get_view() const
	{
		return views.view;
	}

	/* A level's own view, when the image has one per level (held in the
	 * view itself, no list made for each image); else the whole. */
	VkImageView get_mip_view(unsigned level) const
	{
		VK_ASSERT(level < get_create_info().levels);
		if (!views.mip_view_count)
			return views.view;
		VK_ASSERT(level < views.mip_view_count);
		return views.mip_views[level];
	}

	VkFormat get_format() const
	{
		return info.format;
	}

	const Image &get_image() const
	{
		return *info.image;
	}

	const ImageViewCreateInfo &get_create_info() const
	{
		return info;
	}

	inline unsigned get_view_width() const;
	inline unsigned get_view_height() const;

	/* The view of a colour attachment image of one level and layer is
	 * also a framebuffer, made with the view, for its compatible pass. */
	VkFramebuffer get_framebuffer() const
	{
		return framebuffer;
	}

	const RenderPass *get_compatible_render_pass() const
	{
		return compatible_render_pass;
	}

private:
	Device *device;
	granite_image_views views; /* (image_make.h) */
	ImageViewCreateInfo info;
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	const RenderPass *compatible_render_pass = nullptr;
};

using ImageViewHandle = Util::IntrusivePtr<ImageView>;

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

	const ImageView &get_view() const
	{
		VK_ASSERT(view);
		return *view;
	}

	ImageView &get_view()
	{
		VK_ASSERT(view);
		return *view;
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
	granite_image state; /* (image_make.h) */
	ImageViewHandle view;
};

using ImageHandle = Util::IntrusivePtr<Image>;

inline unsigned ImageView::get_view_width() const
{
	return info.image->get_width();
}

inline unsigned ImageView::get_view_height() const
{
	return info.image->get_height();
}
}
