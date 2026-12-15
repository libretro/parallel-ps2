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

/* paraLLEl-GS's render passes (render_pass.h). */

#include <string.h>

#include "render_pass.h"

void pgs_log(int level, const char *fmt, ...);

/* (Vulkan::VULKAN_NUM_ATTACHMENTS) */
#define GRANITE_RENDER_PASS_MAX_ATTACHMENTS 8

VkRenderPass granite_render_pass_create(VkDevice device, const struct VulkanDeviceTable *table, uint32_t num_color,
	const uint32_t *formats, const uint32_t *samples, uint32_t clear_mask, uint32_t load_mask, uint32_t store_mask)
{
	VkAttachmentDescription2 attachments[GRANITE_RENDER_PASS_MAX_ATTACHMENTS];
	VkAttachmentReference2 colors[GRANITE_RENDER_PASS_MAX_ATTACHMENTS];
	VkAttachmentReference2 depth;
	VkSubpassDescription2 subpass;
	VkRenderPassCreateInfo2 rp_info;
	VkRenderPass render_pass = VK_NULL_HANDLE;
	uint32_t i;

	for (i = 0; i < num_color; i++)
	{
		VkAttachmentDescription2 *const att = &attachments[i];
		memset(att, 0, sizeof(*att));
		att->sType   = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
		att->format  = (VkFormat)formats[i];
		att->samples = (VkSampleCountFlagBits)samples[i];
		if (clear_mask & (1u << i))
			att->loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		else if (load_mask & (1u << i))
			att->loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		else
			att->loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		att->storeOp        = (store_mask & (1u << i)) ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
		att->stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		att->stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		att->initialLayout  = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
		att->finalLayout    = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;

		memset(&colors[i], 0, sizeof(colors[i]));
		colors[i].sType      = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2;
		colors[i].attachment = i;
		colors[i].layout     = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
	}

	memset(&depth, 0, sizeof(depth));
	depth.sType      = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2;
	depth.attachment = VK_ATTACHMENT_UNUSED;
	depth.layout     = VK_IMAGE_LAYOUT_UNDEFINED;

	memset(&subpass, 0, sizeof(subpass));
	subpass.sType                   = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
	subpass.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount    = num_color;
	subpass.pColorAttachments       = colors;
	subpass.pDepthStencilAttachment = &depth;

	memset(&rp_info, 0, sizeof(rp_info));
	rp_info.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2;
	rp_info.attachmentCount = num_color;
	rp_info.pAttachments    = attachments;
	rp_info.subpassCount    = 1;
	rp_info.pSubpasses      = &subpass;

	if (table->vkCreateRenderPass2(device, &rp_info, NULL, &render_pass) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return render_pass;
}

void granite_render_pass_destroy(VkDevice device, const struct VulkanDeviceTable *table, VkRenderPass render_pass)
{
	if (render_pass != VK_NULL_HANDLE)
		table->vkDestroyRenderPass(device, render_pass, NULL);
}

VkFramebuffer granite_framebuffer_create(VkDevice device, const struct VulkanDeviceTable *table,
	VkRenderPass render_pass, VkImageView view, uint32_t width, uint32_t height)
{
	VkFramebufferCreateInfo info;
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	info.renderPass = render_pass;
	info.attachmentCount = 1;
	info.pAttachments = &view;
	info.width = width;
	info.height = height;
	info.layers = 1;
	if (table->vkCreateFramebuffer(device, &info, NULL, &framebuffer) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to create framebuffer.\n");
		return VK_NULL_HANDLE;
	}
	return framebuffer;
}
