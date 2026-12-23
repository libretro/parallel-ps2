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

/* Recorded commands (command_record.h). */

#include <string.h>

#include "command_record.h"

void granite_cmd_memory_barrier(const struct VulkanDeviceTable *table, VkCommandBuffer cmd,
	VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stages,
	VkAccessFlags2 dst_access)
{
	VkDependencyInfo dep;
	VkMemoryBarrier2 b;
	memset(&dep, 0, sizeof(dep));
	memset(&b, 0, sizeof(b));
	dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
	b.srcStageMask = src_stages;
	b.dstStageMask = dst_stages;
	b.srcAccessMask = src_access;
	b.dstAccessMask = dst_access;
	dep.memoryBarrierCount = 1;
	dep.pMemoryBarriers = &b;
	table->vkCmdPipelineBarrier2(cmd, &dep);
}

void granite_cmd_image_barriers(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, uint32_t count,
	const VkImageMemoryBarrier2 *barriers)
{
	VkDependencyInfo dep;
	memset(&dep, 0, sizeof(dep));
	dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	dep.imageMemoryBarrierCount = count;
	dep.pImageMemoryBarriers = barriers;
	table->vkCmdPipelineBarrier2(cmd, &dep);
}

void granite_cmd_image_barrier(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkImage image,
	uint32_t levels, uint32_t layers, VkImageLayout old_layout, VkImageLayout new_layout,
	VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stages,
	VkAccessFlags2 dst_access)
{
	VkImageMemoryBarrier2 b;
	memset(&b, 0, sizeof(b));
	b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
	b.srcAccessMask = src_access;
	b.dstAccessMask = dst_access;
	b.oldLayout = old_layout;
	b.newLayout = new_layout;
	b.image = image;
	b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	b.subresourceRange.levelCount = levels;
	b.subresourceRange.layerCount = layers;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.srcStageMask = src_stages;
	b.dstStageMask = dst_stages;
	granite_cmd_image_barriers(table, cmd, 1, &b);
}

void granite_cmd_fill_buffer(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkBuffer dst,
	VkDeviceSize offset, VkDeviceSize size, uint32_t value)
{
	table->vkCmdFillBuffer(cmd, dst, offset, size, value);
}

void granite_cmd_copy_buffer(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkBuffer dst,
	VkDeviceSize dst_offset, VkBuffer src, VkDeviceSize src_offset, VkDeviceSize size)
{
	VkBufferCopy region;
	region.srcOffset = src_offset;
	region.dstOffset = dst_offset;
	region.size = size;
	table->vkCmdCopyBuffer(cmd, src, dst, 1, &region);
}

void granite_copy_batch_init(granite_copy_batch *batch, VkBuffer dst, VkBuffer src)
{
	batch->dst = dst;
	batch->src = src;
	batch->count = 0;
}

void granite_cmd_copy_batch_flush(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, granite_copy_batch *batch)
{
	if (batch->count)
		table->vkCmdCopyBuffer(cmd, batch->src, batch->dst, batch->count, batch->regions);
	batch->count = 0;
}

void granite_cmd_copy_batch_push(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, granite_copy_batch *batch,
	VkDeviceSize dst_offset, VkDeviceSize src_offset, VkDeviceSize size)
{
	VkBufferCopy *region;
	if (batch->count == GRANITE_COPY_BATCH_REGIONS)
		granite_cmd_copy_batch_flush(table, cmd, batch);
	region = &batch->regions[batch->count++];
	region->srcOffset = src_offset;
	region->dstOffset = dst_offset;
	region->size = size;
}

void granite_cmd_copy_image(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkImage dst, VkImage src,
	const VkOffset3D *dst_offset, const VkOffset3D *src_offset, const VkExtent3D *extent,
	const VkImageSubresourceLayers *dst_subresource, const VkImageSubresourceLayers *src_subresource)
{
	VkImageCopy region;
	region.srcSubresource = *src_subresource;
	region.srcOffset = *src_offset;
	region.dstSubresource = *dst_subresource;
	region.dstOffset = *dst_offset;
	region.extent = *extent;
	table->vkCmdCopyImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
		&region);
}

void granite_cmd_begin_render_pass(const struct VulkanDeviceTable *table, VkCommandBuffer cmd,
	VkRenderPass render_pass, VkFramebuffer framebuffer, uint32_t width, uint32_t height, uint32_t num_attachments,
	uint32_t clear_mask, const VkClearColorValue *clear_colors, VkViewport *viewport,
	VkRect2D *scissor)
{
	VkClearValue clear_values[8];
	VkRenderPassBeginInfo info;
	uint32_t num_clear_values = 0;
	uint32_t i;

	scissor->offset.x = 0;
	scissor->offset.y = 0;
	scissor->extent.width = width;
	scissor->extent.height = height;
	viewport->x = 0.0f;
	viewport->y = 0.0f;
	viewport->width = (float)width;
	viewport->height = (float)height;
	viewport->minDepth = 0.0f;
	viewport->maxDepth = 1.0f;

	/* clear values up to the last attachment cleared; the ones before it
	 * that are not cleared are not read */
	for (i = 0; i < num_attachments; i++)
		if (clear_mask & (1u << i))
		{
			clear_values[i].color = clear_colors[i];
			num_clear_values = i + 1;
		}

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	info.renderPass = render_pass;
	info.framebuffer = framebuffer;
	info.renderArea = *scissor;
	info.clearValueCount = num_clear_values;
	info.pClearValues = clear_values;
	table->vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
}

void granite_cmd_label(PFN_vkCmdInsertDebugUtilsLabelEXT insert, VkCommandBuffer cmd, const char *name,
	const float *color)
{
	VkDebugUtilsLabelEXT info;
	unsigned i;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
	for (i = 0; i < 4; i++)
		info.color[i] = color ? color[i] : 1.0f;
	info.pLabelName = name;
	insert(cmd, &info);
}
