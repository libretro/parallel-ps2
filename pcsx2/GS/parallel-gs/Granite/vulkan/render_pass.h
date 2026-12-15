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

#ifndef GRANITE_RENDER_PASS_H
#define GRANITE_RENDER_PASS_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* paraLLEl-GS's render passes (render_pass.c): one subpass drawing to
 * colour attachments, no depth. Each attachment stays in
 * VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, the layout its image keeps, start
 * to end, so the pass needs no external dependency. */

#ifdef __cplusplus
extern "C" {
#endif

/* A render pass of num_color attachments, formats[i] and samples[i]
 * each (VkFormat, VkSampleCountFlagBits values); bit i of clear_mask
 * clears attachment i, of load_mask loads it (neither: don't care), of
 * store_mask stores it (else don't care). VK_NULL_HANDLE when the
 * driver makes none. */
VkRenderPass granite_render_pass_create(VkDevice device, const struct VulkanDeviceTable *table, uint32_t num_color,
	const uint32_t *formats, const uint32_t *samples, uint32_t clear_mask, uint32_t load_mask, uint32_t store_mask);
/* Nothing for VK_NULL_HANDLE. */
void granite_render_pass_destroy(VkDevice device, const struct VulkanDeviceTable *table, VkRenderPass render_pass);

/* The framebuffer of one colour attachment, @view, @width x @height, for
 * passes compatible with @render_pass. VK_NULL_HANDLE when the driver
 * makes none. */
VkFramebuffer granite_framebuffer_create(VkDevice device, const struct VulkanDeviceTable *table,
	VkRenderPass render_pass, VkImageView view, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif
