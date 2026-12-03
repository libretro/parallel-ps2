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

#define NOMINMAX
#include "thread_prims.hpp"
#include "render_pass.hpp"
#include "device.hpp"
#include "quirks.hpp"
#include <utility>
#include <cstring>

using namespace Util;

namespace Vulkan
{
RenderPass::RenderPass(Hash hash, Device *device_, const RenderPassInfo &info)
	: IntrusiveHashMapEnabled<RenderPass>(hash)
	, device(device_)
{
	VkAttachmentDescription2 attachments[VULKAN_NUM_ATTACHMENTS];
	VkAttachmentReference2 colors[VULKAN_NUM_ATTACHMENTS];
	VkAttachmentReference2 depth = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2 };
	VkSubpassDescription2 subpass = { VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2 };
	VkRenderPassCreateInfo2 rp_info = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2 };

	VK_ASSERT(info.num_color_attachments);
	VK_ASSERT(!(info.clear_attachments & info.load_attachments));

	memset(&signature, 0, sizeof(signature));
	signature.num_color = info.num_color_attachments;

	/* Each attachment stays in the layout its image keeps, start to end,
	 * so the pass needs no external dependency. */
	for (unsigned i = 0; i < info.num_color_attachments; i++)
	{
		VK_ASSERT(info.color_attachments[i]);
		auto &image = info.color_attachments[i]->get_image();
		const VkImageLayout layout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
		auto &att = attachments[i];

		signature.formats[i] = info.color_attachments[i]->get_format();
		signature.samples[i] = image.get_create_info().samples;

		att = { VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2 };
		att.format = info.color_attachments[i]->get_format();
		att.samples = image.get_create_info().samples;
		if (info.clear_attachments & (1u << i))
			att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		else if (info.load_attachments & (1u << i))
			att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		else
			att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		att.storeOp = (info.store_attachments & (1u << i)) ? VK_ATTACHMENT_STORE_OP_STORE :
		              VK_ATTACHMENT_STORE_OP_DONT_CARE;
		att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		att.initialLayout = layout;
		att.finalLayout = layout;

		colors[i] = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2 };
		colors[i].attachment = i;
		colors[i].layout = layout;
	}
	samples = signature.samples[0];

	depth.attachment = VK_ATTACHMENT_UNUSED;
	depth.layout = VK_IMAGE_LAYOUT_UNDEFINED;

	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = info.num_color_attachments;
	subpass.pColorAttachments = colors;
	subpass.pDepthStencilAttachment = &depth;

	rp_info.attachmentCount = info.num_color_attachments;
	rp_info.pAttachments = attachments;
	rp_info.subpassCount = 1;
	rp_info.pSubpasses = &subpass;

	auto &table = device->get_device_table();
	if (table.vkCreateRenderPass2(device->get_device(), &rp_info, nullptr, &render_pass) != VK_SUCCESS)
		LOGE("Failed to create render pass.");
}

RenderPass::~RenderPass()
{
	auto &table = device->get_device_table();
	if (render_pass != VK_NULL_HANDLE)
		table.vkDestroyRenderPass(device->get_device(), render_pass, nullptr);
}

}
