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

#include "image.hpp"
#include "device.hpp"
#include "buffer.hpp"
#include "render_pass.hpp"

namespace Vulkan
{
ImageView::ImageView(Device *device_, const CachedImageView &view_, const ImageViewCreateInfo &info_)
	: Cookie(device_)
	, device(device_)
	, view(view_)
	, info(info_)
{
	const ImageCreateInfo &image_info = info.image->get_create_info();
	if ((image_info.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && info.levels == 1 && info.layers == 1)
	{
		VkFramebufferCreateInfo fb_info = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
		RenderPassInfo rp;
		rp.num_color_attachments = 1;
		rp.color_attachments[0] = this;
		compatible_render_pass = &device->request_render_pass(rp, true);

		fb_info.renderPass = compatible_render_pass->get_render_pass();
		fb_info.attachmentCount = 1;
		fb_info.pAttachments = &view.view;
		fb_info.width = image_info.width;
		fb_info.height = image_info.height;
		fb_info.layers = 1;
		if (device->get_device_table().vkCreateFramebuffer(device->get_device(), &fb_info, nullptr,
		                                                   &framebuffer) != VK_SUCCESS)
		{
			LOGE("Failed to create framebuffer.\n");
			framebuffer = VK_NULL_HANDLE;
		}
	}
}

const CachedImageView &ImageView::get_mip_view(unsigned level) const
{
	VK_ASSERT(level < get_create_info().levels);

	if (!mip_view_count)
		return view;
	else
	{
		VK_ASSERT(level < mip_view_count);
		return mip_views[level];
	}
}

void ImageView::free_cached_view(CachedImageView &cached)
{
	device->destroy_image_view(cached);
}

ImageView::~ImageView()
{
	if (framebuffer != VK_NULL_HANDLE)
		device->destroy_framebuffer(framebuffer);
	free_cached_view(view);
	for (unsigned i = 0; i < mip_view_count; i++)
		free_cached_view(mip_views[i]);
}

unsigned ImageView::get_view_width() const
{
	return info.image->get_width();
}

unsigned ImageView::get_view_height() const
{
	return info.image->get_height();
}

Image::Image(Device *device_, VkImage image_, const CachedImageView &default_view, const DeviceAllocation &alloc_,
             const ImageCreateInfo &create_info_, VkImageViewType view_type)
    : Cookie(device_)
    , device(device_)
    , image(image_)
    , alloc(alloc_)
    , create_info(create_info_)
{
	if (view_type != VK_IMAGE_VIEW_TYPE_MAX_ENUM)
	{
		ImageViewCreateInfo info;
		info.image = this;
		info.view_type = view_type;
		info.format = create_info.format;
		info.levels = create_info.levels;
		info.layers = create_info.layers;
		view = ImageViewHandle(device->handle_pool.image_views.allocate(device, default_view, info));
	}
}

Image::~Image()
{
	device->destroy_image(image);
	if (alloc.get_memory())
		device->free_memory(alloc);
}

void ImageViewDeleter::operator()(ImageView *view)
{
	view->device->handle_pool.image_views.free(view);
}

void ImageDeleter::operator()(Image *image)
{
	image->device->handle_pool.images.free(image);
}
}
