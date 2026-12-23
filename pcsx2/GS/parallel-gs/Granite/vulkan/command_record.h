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

#ifndef GRANITE_COMMAND_RECORD_H
#define GRANITE_COMMAND_RECORD_H

#include "vulkan_headers.h"

/* Commands a command buffer records as they come (command_record.c):
 * barriers, copies and fills, the render pass, and debug labels. */

#ifdef __cplusplus
extern "C" {
#endif

void granite_cmd_memory_barrier(const struct VulkanDeviceTable *table, VkCommandBuffer cmd,
	VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stages,
	VkAccessFlags2 dst_access);

/* every level and layer of a colour image */
void granite_cmd_image_barrier(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkImage image,
	uint32_t levels, uint32_t layers, VkImageLayout old_layout, VkImageLayout new_layout,
	VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stages,
	VkAccessFlags2 dst_access);

void granite_cmd_image_barriers(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, uint32_t count,
	const VkImageMemoryBarrier2 *barriers);

void granite_cmd_copy_buffer(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkBuffer dst,
	VkDeviceSize dst_offset, VkBuffer src, VkDeviceSize src_offset, VkDeviceSize size);

/* Copies from one buffer to another (or within one: no part copied from
 * is copied to) gathered into one command: up to so many regions, then
 * another. To be flushed before what waits for them is recorded. */
#define GRANITE_COPY_BATCH_REGIONS 64

typedef struct granite_copy_batch
{
	VkBuffer dst, src;
	uint32_t count;
	VkBufferCopy regions[GRANITE_COPY_BATCH_REGIONS];
} granite_copy_batch;

void granite_copy_batch_init(granite_copy_batch *batch, VkBuffer dst, VkBuffer src);
void granite_cmd_copy_batch_push(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, granite_copy_batch *batch,
	VkDeviceSize dst_offset, VkDeviceSize src_offset, VkDeviceSize size);
void granite_cmd_copy_batch_flush(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, granite_copy_batch *batch);

void granite_cmd_fill_buffer(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkBuffer dst,
	VkDeviceSize offset, VkDeviceSize size, uint32_t value);

/* @src in TRANSFER_SRC_OPTIMAL to @dst in TRANSFER_DST_OPTIMAL */
void granite_cmd_copy_image(const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkImage dst, VkImage src,
	const VkOffset3D *dst_offset, const VkOffset3D *src_offset, const VkExtent3D *extent,
	const VkImageSubresourceLayers *dst_subresource, const VkImageSubresourceLayers *src_subresource);

/* A render pass over all of a @width x @height framebuffer, clearing the
 * colour attachments in @clear_mask (of @num_attachments) to their
 * @clear_colors, recorded inline (there are no secondary command buffers).
 * The whole framebuffer is the viewport and scissor;
 * they are returned for the draws to start from. */
void granite_cmd_begin_render_pass(const struct VulkanDeviceTable *table, VkCommandBuffer cmd,
	VkRenderPass render_pass, VkFramebuffer framebuffer, uint32_t width, uint32_t height, uint32_t num_attachments,
	uint32_t clear_mask, const VkClearColorValue *clear_colors, VkViewport *viewport,
	VkRect2D *scissor);

/* A debug label, white without @color, through @insert (insert or begin:
 * both take the same arguments). */
void granite_cmd_label(PFN_vkCmdInsertDebugUtilsLabelEXT insert, VkCommandBuffer cmd, const char *name,
	const float *color);

#ifdef __cplusplus
}
#endif

#endif
