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

#include "image_make.h"
#include "pipeline_records.h"
#include "vulkan_common.hpp"
#include "hash.h"
#include "image.hpp"
#include "granite_limits.h"
#include "vulkan_headers.h"
#include "object_cache.h"

namespace Vulkan
{
typedef ::granite_image_handle Image; /* (image_make.h) */
/* One subpass drawing to colour attachments: all paraLLEl-GS asks of a
 * render pass. */
struct RenderPassInfo
{
	const Image *color_attachments[VULKAN_NUM_ATTACHMENTS];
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

/* A cached render pass (object_cache.h). */
typedef granite_cached_render_pass RenderPass;
}
