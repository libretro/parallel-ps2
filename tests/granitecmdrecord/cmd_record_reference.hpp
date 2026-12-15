/* Generated from git (command_buffer.cpp before its commands moved to C):
 * copies, barriers, the render pass begin and debug labels as they were,
 * in a stand-in command buffer over stand-in images, buffers, attachments
 * and a device, with the barrier batch they had (which nothing opened).
 * Regenerate rather than edit. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "vulkan_headers.hpp"

namespace Old
{
#undef VK_ASSERT
#define VK_ASSERT(x) ((void)0)
enum { VULKAN_NUM_ATTACHMENTS = 8 };
struct ImageCreateInfo { uint32_t levels, layers; };
struct Image
{
	VkImage image; ImageCreateInfo info;
	VkImage get_image() const { return image; }
	const ImageCreateInfo &get_create_info() const { return info; }
};
struct Buffer { VkBuffer buffer; VkBuffer get_buffer() const { return buffer; } };
struct RenderPass { VkRenderPass rp; VkRenderPass get_render_pass() const { return rp; } };
struct Attachment
{
	VkFramebuffer fb; uint32_t w, h; const RenderPass *compatible;
	VkFramebuffer get_framebuffer() const { return fb; }
	const RenderPass *get_compatible_render_pass() const { return compatible; }
	uint32_t get_view_width() const { return w; }
	uint32_t get_view_height() const { return h; }
};
struct RenderPassInfo
{
	const Attachment *color_attachments[VULKAN_NUM_ATTACHMENTS];
	unsigned num_color_attachments;
	uint32_t clear_attachments;
	VkClearColorValue clear_color[VULKAN_NUM_ATTACHMENTS];
};
struct Device
{
	RenderPass pass; bool markers;
	const RenderPass &request_render_pass(const RenderPassInfo &, bool) const { return pass; }
	bool consumes_debug_markers() const { return markers; }
};
template <typename T> using SmallVector = std::vector<T>;
namespace Util { template <typename T> using SmallVector = std::vector<T>; }
struct PipelineState { const RenderPass *compatible_render_pass; };

struct OldCB
{
	Device *device;
	const VulkanDeviceTable &table;
	VkCommandBuffer cmd;
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	const RenderPass *actual_render_pass = nullptr;
	VkViewport viewport = {};
	VkRect2D scissor = {};
	VkSubpassContents current_contents = VK_SUBPASS_CONTENTS_INLINE;
	PipelineState pipeline_state = {};
	PFN_vkCmdInsertDebugUtilsLabelEXT vkCmdInsertDebugUtilsLabelEXT;
	PFN_vkCmdBeginDebugUtilsLabelEXT vkCmdBeginDebugUtilsLabelEXT;
	struct
	{
		Util::SmallVector<VkMemoryBarrier2> memory_barriers;
		Util::SmallVector<VkBufferMemoryBarrier2> buffer_barriers;
		Util::SmallVector<VkImageMemoryBarrier2> image_barriers;
		bool active = false;
	} barrier_batch;

	OldCB(Device *d, const VulkanDeviceTable &t, VkCommandBuffer c) : device(d), table(t), cmd(c) {}
	void copy_buffer(const Buffer &dst, VkDeviceSize dst_offset, const Buffer &src, VkDeviceSize src_offset,
	                 VkDeviceSize size);
	void copy_image(const Image &dst, const Image &src, const VkOffset3D &dst_offset, const VkOffset3D &src_offset,
	                const VkExtent3D &extent, const VkImageSubresourceLayers &dst_subresource,
	                const VkImageSubresourceLayers &src_subresource);
	void barrier(VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stages,
	             VkAccessFlags2 dst_access);
	void barrier(const VkDependencyInfo &dep);
	void image_barrier(const Image &image, VkImageLayout old_layout, VkImageLayout new_layout,
	                   VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stages,
	                   VkAccessFlags2 dst_access);
	void image_barriers(uint32_t image_barriers, const VkImageMemoryBarrier2 *images);
	void init_viewport_scissor(uint32_t width, uint32_t height);
	void begin_render_pass(const RenderPassInfo &info, VkSubpassContents contents);
	void insert_label(const char *name, const float *color);
	void begin_region(const char *name, const float *color);
};

void OldCB::copy_buffer(const Buffer &dst, VkDeviceSize dst_offset, const Buffer &src, VkDeviceSize src_offset,
                                VkDeviceSize size)
{
	const VkBufferCopy region = {
		src_offset, dst_offset, size,
	};
	table.vkCmdCopyBuffer(cmd, src.get_buffer(), dst.get_buffer(), 1, &region);
}

void OldCB::copy_image(const Image &dst, const Image &src, const VkOffset3D &dst_offset,
                               const VkOffset3D &src_offset, const VkExtent3D &extent,
                               const VkImageSubresourceLayers &dst_subresource,
                               const VkImageSubresourceLayers &src_subresource)
{
	VkImageCopy region = {};
	region.dstOffset = dst_offset;
	region.srcOffset = src_offset;
	region.extent = extent;
	region.srcSubresource = src_subresource;
	region.dstSubresource = dst_subresource;

	table.vkCmdCopyImage(cmd, src.get_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	               dst.get_image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	               1, &region);
}

void OldCB::barrier(VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
                            VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access)
{
	VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	VkMemoryBarrier2 b = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
	dep.memoryBarrierCount = 1;
	dep.pMemoryBarriers = &b;
	b.srcStageMask = src_stages;
	b.dstStageMask = dst_stages;
	b.srcAccessMask = src_access;
	b.dstAccessMask = dst_access;
	barrier(dep);
}

void OldCB::barrier(const VkDependencyInfo &dep)
{
	VK_ASSERT(!actual_render_pass);
	VK_ASSERT(!framebuffer);

	if (barrier_batch.active)
	{
		if (dep.memoryBarrierCount)
		{
			barrier_batch.memory_barriers.insert(
					barrier_batch.memory_barriers.end(),
					dep.pMemoryBarriers,
					dep.pMemoryBarriers + dep.memoryBarrierCount);
		}

		if (dep.bufferMemoryBarrierCount)
		{
			barrier_batch.buffer_barriers.insert(
					barrier_batch.buffer_barriers.end(),
					dep.pBufferMemoryBarriers,
					dep.pBufferMemoryBarriers + dep.bufferMemoryBarrierCount);
		}

		if (dep.imageMemoryBarrierCount)
		{
			barrier_batch.image_barriers.insert(
					barrier_batch.image_barriers.end(),
					dep.pImageMemoryBarriers,
					dep.pImageMemoryBarriers + dep.imageMemoryBarrierCount);
		}

		return;
	}


	table.vkCmdPipelineBarrier2(cmd, &dep);
}

void OldCB::image_barrier(const Image &image,
                                  VkImageLayout old_layout, VkImageLayout new_layout,
                                  VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
                                  VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access)
{
	VK_ASSERT(!actual_render_pass);
	VK_ASSERT(!framebuffer);

	VkImageMemoryBarrier2 b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
	b.srcAccessMask = src_access;
	b.dstAccessMask = dst_access;
	b.oldLayout = old_layout;
	b.newLayout = new_layout;
	b.image = image.get_image();
	b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	b.subresourceRange.levelCount = image.get_create_info().levels;
	b.subresourceRange.layerCount = image.get_create_info().layers;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.srcStageMask = src_stages;
	b.dstStageMask = dst_stages;

	image_barriers(1, &b);
}

void OldCB::image_barriers(uint32_t image_barriers, const VkImageMemoryBarrier2 *images)
{
	VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	dep.imageMemoryBarrierCount = image_barriers;
	dep.pImageMemoryBarriers = images;
	barrier(dep);
}

void OldCB::init_viewport_scissor(uint32_t width, uint32_t height)
{
	VkRect2D rect = { { 0, 0 }, { width, height } };

	viewport = {
		float(rect.offset.x), float(rect.offset.y),
		float(rect.extent.width), float(rect.extent.height),
		0.0f, 1.0f
	};
	scissor = rect;
}

void OldCB::begin_render_pass(const RenderPassInfo &info, VkSubpassContents contents)
{
	VK_ASSERT(!framebuffer);
	VK_ASSERT(!pipeline_state.compatible_render_pass);
	VK_ASSERT(!actual_render_pass);

	/* One colour attachment, whose view is its framebuffer */
	VK_ASSERT(info.num_color_attachments == 1 && info.color_attachments[0]->get_framebuffer());
	framebuffer = info.color_attachments[0]->get_framebuffer();
	pipeline_state.compatible_render_pass = info.color_attachments[0]->get_compatible_render_pass();
	actual_render_pass = &device->request_render_pass(info, false);

	init_viewport_scissor(info.color_attachments[0]->get_view_width(), info.color_attachments[0]->get_view_height());

	VkClearValue clear_values[VULKAN_NUM_ATTACHMENTS];
	unsigned num_clear_values = 0;

	for (unsigned i = 0; i < info.num_color_attachments; i++)
	{
		VK_ASSERT(info.color_attachments[i]);
		if (info.clear_attachments & (1u << i))
		{
			clear_values[i].color = info.clear_color[i];
			num_clear_values = i + 1;
		}
	}

	VkRenderPassBeginInfo begin_info = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
	begin_info.renderPass = actual_render_pass->get_render_pass();
	begin_info.framebuffer = framebuffer;
	begin_info.renderArea = scissor;
	begin_info.clearValueCount = num_clear_values;
	begin_info.pClearValues = clear_values;

	table.vkCmdBeginRenderPass(cmd, &begin_info, contents);

	current_contents = contents;
}

void OldCB::insert_label(const char *name, const float *color)
{
	if (!device->consumes_debug_markers() || !vkCmdInsertDebugUtilsLabelEXT)
		return;

	VkDebugUtilsLabelEXT info = { VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT };
	if (color)
	{
		for (unsigned i = 0; i < 4; i++)
			info.color[i] = color[i];
	}
	else
	{
		for (unsigned i = 0; i < 4; i++)
			info.color[i] = 1.0f;
	}

	info.pLabelName = name;
	vkCmdInsertDebugUtilsLabelEXT(cmd, &info);
}

void OldCB::begin_region(const char *name, const float *color)
{
	if (!device->consumes_debug_markers() || !vkCmdBeginDebugUtilsLabelEXT)
		return;

	VkDebugUtilsLabelEXT info = { VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT };
	if (color)
	{
		for (unsigned i = 0; i < 4; i++)
			info.color[i] = color[i];
	}
	else
	{
		for (unsigned i = 0; i < 4; i++)
			info.color[i] = 1.0f;
	}

	info.pLabelName = name;
	vkCmdBeginDebugUtilsLabelEXT(cmd, &info);
}

#undef VK_ASSERT
}
