// The render pass Granite's RenderPass constructor made at 2fdeb0505
// (render_pass.cpp), as a function: the attachments' formats and sample
// counts handed in where it read them from the image views, its error
// log left out. The reference tests/graniterenderpass checks
// render_pass.c against.
#pragma once
#include <stdint.h>
#include <string.h>
#include "vulkan_headers.hpp"

namespace render_pass_reference
{
static const unsigned VULKAN_NUM_ATTACHMENTS = 8;
struct RenderPassInfo
{
	VkFormat formats[VULKAN_NUM_ATTACHMENTS];
	VkSampleCountFlagBits samples[VULKAN_NUM_ATTACHMENTS];
	unsigned num_color_attachments;
	uint32_t clear_attachments;
	uint32_t load_attachments;
	uint32_t store_attachments;
};
struct RenderPassSignature
{
	uint32_t formats[VULKAN_NUM_ATTACHMENTS];
	uint32_t samples[VULKAN_NUM_ATTACHMENTS];
	uint32_t num_color;
};

static VkRenderPass make_render_pass(const VulkanDeviceTable &table_, VkDevice device_, const RenderPassInfo &info)
{
	RenderPassSignature signature;
	VkRenderPass render_pass = VK_NULL_HANDLE;
	uint32_t samples;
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
		const VkImageLayout layout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
		auto &att = attachments[i];

		signature.formats[i] = info.formats[i];
		signature.samples[i] = info.samples[i];

		att = { VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2 };
		att.format = info.formats[i];
		att.samples = info.samples[i];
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

	(void)samples;
	if (table_.vkCreateRenderPass2(device_, &rp_info, nullptr, &render_pass) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return render_pass;
}

}
