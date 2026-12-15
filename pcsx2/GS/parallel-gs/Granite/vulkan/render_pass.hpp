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

#include "pipeline_records.h"
#include "thread_prims.hpp"
#include "cookie.hpp"
#include "hash.hpp"
#include "image.hpp"
#include "limits.hpp"
#include "vulkan_headers.hpp"

namespace Vulkan
{
class ImageView;
/* One subpass drawing to colour attachments: all paraLLEl-GS asks of a
 * render pass. */
struct RenderPassInfo
{
	const ImageView *color_attachments[VULKAN_NUM_ATTACHMENTS];
	unsigned num_color_attachments = 0;
	uint32_t clear_attachments = 0;
	uint32_t load_attachments = 0;
	uint32_t store_attachments = 0;
	VkClearColorValue clear_color[VULKAN_NUM_ATTACHMENTS] = {};
};

/* What a compatible render pass is made from, without its images: the
 * attachment formats and sample counts. Compatibility goes by these
 * alone, so 1x1 stand-ins for the attachments make the same pass again. */
/* (pipeline_records.h: the pipeline list on disk holds it) */
typedef granite_render_pass_signature RenderPassSignature;

class RenderPass : public HashedObject<RenderPass>, public NoCopyNoMove
{
public:
	RenderPass(Util::Hash hash, Device *device, const RenderPassInfo &info);
	~RenderPass();

	VkRenderPass get_render_pass() const
	{
		return render_pass;
	}

	const RenderPassSignature &get_signature() const
	{
		return signature;
	}

	uint32_t get_sample_count() const
	{
		return samples;
	}

	unsigned get_num_color_attachments() const
	{
		return signature.num_color;
	}

private:
	Device *device;
	VkRenderPass render_pass = VK_NULL_HANDLE;
	RenderPassSignature signature;
	uint32_t samples = 1;
};

}
