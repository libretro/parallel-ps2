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


#ifndef GRANITE_CMDBUF_HANDLES_H
#define GRANITE_CMDBUF_HANDLES_H

/* The command buffer's calls (cmdbuf.h) for Granite's buffer and image
 * handles: what the C++ CommandBuffer's methods taking a Buffer or an
 * Image did, for C callers. MSVC C89. */

#include <retro_inline.h>
#include "cmdbuf.h"
#include "command_record.h"
#include "buffer_create.h"
#include "image_make.h"

#ifdef __cplusplus
extern "C" {
#endif

static INLINE void granite_cmdbuf_set_storage_buffer_range(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const granite_buffer_handle *buffer, VkDeviceSize offset, VkDeviceSize range)
{
	VK_ASSERT(buffer->state.info.usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	granite_cmdbuf_set_buffer(cmd, set, binding, buffer->state.buffer, buffer->cookie, offset, range);
}

static INLINE void granite_cmdbuf_set_storage_buffer(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const granite_buffer_handle *buffer)
{
	granite_cmdbuf_set_storage_buffer_range(cmd, set, binding, buffer, 0, buffer->state.info.size);
}

static INLINE void granite_cmdbuf_set_uniform_buffer(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const granite_buffer_handle *buffer, VkDeviceSize offset, VkDeviceSize range)
{
	VK_ASSERT(buffer->state.info.usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	granite_cmdbuf_set_buffer(cmd, set, binding, buffer->state.buffer, buffer->cookie, offset, range);
}

static INLINE void granite_cmdbuf_set_texture(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const granite_image_handle *image)
{
	VK_ASSERT(image->state.info.usage & VK_IMAGE_USAGE_SAMPLED_BIT);
	granite_cmdbuf_set_image(cmd, set, binding, image->views.view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, image->cookie);
}

static INLINE void granite_cmdbuf_set_texture_sampler(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const granite_image_handle *image, unsigned stock_sampler)
{
	granite_cmdbuf_set_sampler(cmd, set, binding, stock_sampler);
	granite_cmdbuf_set_texture(cmd, set, binding, image);
}

/* (a level's own view: its cookie the image's, marked per level) */
static INLINE void granite_cmdbuf_set_storage_texture_level(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const granite_image_handle *image, unsigned level)
{
	VK_ASSERT(image->state.info.usage & VK_IMAGE_USAGE_STORAGE_BIT);
	granite_cmdbuf_set_image(cmd, set, binding, granite_image_mip_view(image, level), VK_IMAGE_LAYOUT_GENERAL,
	                         image->cookie | (1u << 4) | level);
}

/* (a uniform texel buffer's cookie: the view's, plus one) */
static INLINE void granite_cmdbuf_set_buffer_view_handle(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const struct granite_buffer_view *view)
{
	granite_cmdbuf_set_buffer_view(cmd, set, binding, view->view, view->cookie + 1);
}

static INLINE void granite_cmdbuf_image_barrier_handle(granite_cmdbuf *cmd, const granite_image_handle *image,
	VkImageLayout old_layout, VkImageLayout new_layout, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
	VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
	granite_cmdbuf_image_barrier(cmd, image->state.image, image->state.info.levels, image->state.info.layers,
	                             old_layout, new_layout, src_stage, src_access, dst_stage, dst_access);
}

static INLINE void granite_cmdbuf_copy_buffer(granite_cmdbuf *cmd, const granite_buffer_handle *dst,
	VkDeviceSize dst_offset, const granite_buffer_handle *src, VkDeviceSize src_offset, VkDeviceSize size)
{
	granite_cmd_copy_buffer(cmd->table, cmd->cmd, dst->state.buffer, dst_offset, src->state.buffer, src_offset, size);
}

static INLINE void granite_cmdbuf_fill_buffer(granite_cmdbuf *cmd, const granite_buffer_handle *dst, uint32_t value,
	VkDeviceSize offset, VkDeviceSize size)
{
	granite_cmd_fill_buffer(cmd->table, cmd->cmd, dst->state.buffer, offset, size, value);
}

static INLINE void granite_cmdbuf_copy_image(granite_cmdbuf *cmd, const granite_image_handle *dst,
	const granite_image_handle *src, const VkOffset3D *dst_offset, const VkOffset3D *src_offset,
	const VkExtent3D *extent, const VkImageSubresourceLayers *dst_subresource,
	const VkImageSubresourceLayers *src_subresource)
{
	granite_cmd_copy_image(cmd->table, cmd->cmd, dst->state.image, src->state.image, dst_offset, src_offset, extent,
	                       dst_subresource, src_subresource);
}

/* @buffer's @num_blits regions into @image, in TRANSFER_DST_OPTIMAL */
static INLINE void granite_cmdbuf_copy_buffer_to_image(granite_cmdbuf *cmd, const granite_image_handle *image,
	const granite_buffer_handle *buffer, unsigned num_blits, const VkBufferImageCopy *blits)
{
	cmd->table->vkCmdCopyBufferToImage(cmd->cmd, buffer->state.buffer, image->state.image,
	                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_blits, blits);
}

static INLINE void granite_cmdbuf_dispatch_indirect_handle(granite_cmdbuf *cmd, const granite_buffer_handle *buffer,
	VkDeviceSize offset)
{
	granite_cmdbuf_dispatch_indirect(cmd, buffer->state.buffer, offset);
}

/* A render pass into @image, its only colour attachment (its
 * framebuffer's), the pass asked of @caches: cleared with @clear_mask (to
 * @clear_color), loaded with @load_mask, stored with @store_mask. */
static INLINE void granite_cmdbuf_begin_image_pass(granite_cmdbuf *cmd, granite_object_caches *caches,
	const granite_image_handle *image, uint32_t clear_mask, uint32_t load_mask, uint32_t store_mask,
	const VkClearColorValue *clear_color)
{
	const uint32_t format = (uint32_t)image->state.info.format;
	const uint32_t samples = (uint32_t)image->state.info.samples;
	VK_ASSERT(image->framebuffer && !(clear_mask & load_mask));
	granite_cmdbuf_begin_render_pass(cmd, image->framebuffer, image->compatible_render_pass,
	                                 granite_caches_request_render_pass(caches, 1, &format, &samples, clear_mask,
	                                                                    load_mask, store_mask, 0),
	                                 granite_image_width(image, 0), granite_image_height(image, 0), 1, clear_mask,
	                                 clear_color);
}

#ifdef __cplusplus
}
#endif

#endif
