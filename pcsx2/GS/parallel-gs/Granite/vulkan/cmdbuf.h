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


#ifndef GRANITE_CMDBUF_H
#define GRANITE_CMDBUF_H

#include <string.h>
#include <retro_inline.h>

#include "vulkan_headers.h"
#include "granite_limits.h"
#include "object_cache.h"
#include "descriptor_binder.h"
#include "draw_state.h"
#include "pipeline_compile.h"
#include "buffer_block.h"

struct granite_buffer_handle;

/* Constant data out of a command buffer's uniform blocks: where to write
 * it, and where it is (for another command buffer of the frame, submitted
 * after this one, to bind as it is instead of a copy of its own). */
typedef granite_block_allocation granite_constant_range;

/* What a command buffer needs from its device beyond the C state: the
 * pipelines built ahead to collect on a miss, the device's lists of the
 * pipelines it used (for the next device to build them ahead), and new
 * uniform and staging blocks (buffer_block.c, the old one given back). */
typedef struct granite_cmdbuf_hooks
{
	void *device;
	void (*collect_built_pipelines)(void *device);
	void (*record_compute)(void *device, const granite_pipeline_compile *compile);
	void (*record_graphics)(void *device, const granite_pipeline_compile *compile);
	void (*request_block)(void *device, granite_buffer_block *block, VkDeviceSize size, int staging);
} granite_cmdbuf_hooks;

/* A command buffer's recording state: what is bound, the pipeline state
 * set and its pipeline, the render pass it is in. */
typedef struct granite_cmdbuf
{
	const struct VulkanDeviceTable *table;
	VkCommandBuffer cmd;
	int type; /* the queue's (QUEUE_INDEX_*) */

	VkFramebuffer framebuffer;
	const granite_cached_render_pass *actual_render_pass;

	granite_descriptor_binder binder;
	/* the pipeline, what is dirty, the dynamic state, and what the flush
	 * before a draw or dispatch needs (draw_state.c) */
	granite_draw_state draw_state;
	granite_pipeline_compile pipeline_state;

	int is_compute;
	int is_ended;
	int debug_markers; /* a tool reads labels and regions */

	const granite_pipeline_builder *builder;
	const granite_cmdbuf_hooks *hooks;
	const VkSampler *stock_samplers;
	const unsigned *frame_index; /* the device's frame context */
	/* the blocks its constant data and staging are carved from */
	granite_buffer_block ubo_block;
	granite_buffer_block staging_block;
} granite_cmdbuf;

#ifdef __cplusplus
extern "C" {
#endif

/* @cmd made ready to record into @vk_cmd, in compute state. */
void granite_cmdbuf_init(granite_cmdbuf *cmd, const struct VulkanDeviceTable *table, VkDevice device,
	VkCommandBuffer vk_cmd, int type, VkPipelineCache cache, uint32_t subgroup_size_tag,
	const granite_pipeline_builder *builder, const granite_cmdbuf_hooks *hooks, const VkSampler *stock_samplers,
	const unsigned *frame_index, int debug_markers);

void granite_cmdbuf_barrier(granite_cmdbuf *cmd, VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
	VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access);
void granite_cmdbuf_barrier_dep(granite_cmdbuf *cmd, const VkDependencyInfo *dep);
void granite_cmdbuf_image_barrier(granite_cmdbuf *cmd, VkImage image, uint32_t levels, uint32_t layers,
	VkImageLayout old_layout, VkImageLayout new_layout, VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
	VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access);

/* Into @framebuffer (one colour attachment of @width x @height, its view
 * the framebuffer) with @actual_pass, @compatible_pass what pipelines are
 * made for; graphics state from here to the end. */
void granite_cmdbuf_begin_render_pass(granite_cmdbuf *cmd, VkFramebuffer framebuffer,
	const granite_cached_render_pass *compatible_pass, const granite_cached_render_pass *actual_pass,
	uint32_t width, uint32_t height, uint32_t num_color, uint32_t clear_mask, const VkClearColorValue *clear_color);
void granite_cmdbuf_end_render_pass(granite_cmdbuf *cmd);

void granite_cmdbuf_set_program(granite_cmdbuf *cmd, granite_program *program);
void granite_cmdbuf_set_viewport(granite_cmdbuf *cmd, const VkViewport *viewport);
void granite_cmdbuf_set_scissor(granite_cmdbuf *cmd, const VkRect2D *rect);
void granite_cmdbuf_push_constants(granite_cmdbuf *cmd, const void *data, VkDeviceSize offset, VkDeviceSize range);
/* @size bytes of constant data, bound as the uniform buffer at @set,
 * @binding, written by the caller before the next draw or dispatch;
 * *@range where they are. */
void granite_cmdbuf_allocate_constant_range(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkDeviceSize size,
	granite_constant_range *range);
/* @size bytes of staging, for the caller to write and copy from (all
 * zero for none). */
void granite_cmdbuf_request_staging(granite_cmdbuf *cmd, VkDeviceSize size, granite_block_allocation *out);
/* @size bytes of staging for the caller to write, copied into @buffer at
 * @offset: where to write them, NULL for none. */
void *granite_cmdbuf_update_buffer(granite_cmdbuf *cmd, const struct granite_buffer_handle *buffer,
	VkDeviceSize offset, VkDeviceSize size);
/* Recording ended: the blocks given back to the device. */
void granite_cmdbuf_end(granite_cmdbuf *cmd);

void granite_cmdbuf_set_buffer(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkBuffer buffer, uint64_t cookie,
	VkDeviceSize offset, VkDeviceSize range);
void granite_cmdbuf_set_buffer_view(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkBufferView view,
	uint64_t cookie);
void granite_cmdbuf_set_image(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkImageView view,
	VkImageLayout layout, uint64_t cookie);
void granite_cmdbuf_set_sampler(granite_cmdbuf *cmd, unsigned set, unsigned binding, unsigned stock);
void granite_cmdbuf_set_bindless(granite_cmdbuf *cmd, unsigned set, VkDescriptorSet descriptor_set);

/* The state flushed (the pipeline found, else taken from those built
 * ahead, else built) and the draw or dispatch recorded; dropped, with an
 * error, when there is no pipeline. */
void granite_cmdbuf_draw(granite_cmdbuf *cmd, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
	uint32_t first_instance);
void granite_cmdbuf_dispatch(granite_cmdbuf *cmd, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);
void granite_cmdbuf_dispatch_indirect(granite_cmdbuf *cmd, VkBuffer buffer, VkDeviceSize offset);

/* The pipeline state set so far, keyed, as the current state would draw
 * or dispatch with (with @pass, as a graphics state drawing in it). */
void granite_cmdbuf_extract_pipeline_state(const granite_cmdbuf *cmd, granite_pipeline_compile *compile);
void granite_cmdbuf_extract_graphics_pipeline_state(const granite_cmdbuf *cmd, granite_pipeline_compile *compile,
	const granite_cached_render_pass *pass);

/* The static state cleared to opaque drawing (writes all of colour). */
void granite_cmdbuf_set_opaque_sprite_state(granite_cmdbuf *cmd);

void granite_cmdbuf_insert_label(granite_cmdbuf *cmd, const char *name, const float *color);
void granite_cmdbuf_begin_region(granite_cmdbuf *cmd, const char *name, const float *color);
void granite_cmdbuf_end_region(granite_cmdbuf *cmd);

/* Recording ended (once; on the thread index it began on). */
void granite_cmdbuf_end_recording(granite_cmdbuf *cmd);

#ifdef __cplusplus
}
#endif

/* The pipeline state setters: a change marks the state dirty, the same
 * value nothing. Inline: a pass sets many before each dispatch. */
#define GRANITE_CMDBUF_SET_STATIC(cmd, field, value)                                 \
	do                                                                               \
	{                                                                                \
		if ((cmd)->pipeline_state.static_state.state.field != (value))               \
		{                                                                            \
			(cmd)->pipeline_state.static_state.state.field = (value);                \
			(cmd)->draw_state.dirty |= GRANITE_DIRTY_STATIC_STATE_BIT;               \
		}                                                                            \
	} while (0)

static INLINE void granite_cmdbuf_set_blend_enable(granite_cmdbuf *cmd, unsigned enable)
{
	GRANITE_CMDBUF_SET_STATIC(cmd, blend_enable, enable);
}

static INLINE void granite_cmdbuf_set_blend_factors(granite_cmdbuf *cmd, unsigned src_color, unsigned src_alpha,
	unsigned dst_color, unsigned dst_alpha)
{
	GRANITE_CMDBUF_SET_STATIC(cmd, src_color_blend, src_color);
	GRANITE_CMDBUF_SET_STATIC(cmd, dst_color_blend, dst_color);
	GRANITE_CMDBUF_SET_STATIC(cmd, src_alpha_blend, src_alpha);
	GRANITE_CMDBUF_SET_STATIC(cmd, dst_alpha_blend, dst_alpha);
}

static INLINE void granite_cmdbuf_set_blend_op(granite_cmdbuf *cmd, unsigned color_op, unsigned alpha_op)
{
	GRANITE_CMDBUF_SET_STATIC(cmd, color_blend_op, color_op);
	GRANITE_CMDBUF_SET_STATIC(cmd, alpha_blend_op, alpha_op);
}

static INLINE void granite_cmdbuf_enable_subgroup_size_control(granite_cmdbuf *cmd, unsigned enable)
{
	GRANITE_CMDBUF_SET_STATIC(cmd, subgroup_control_size, enable);
}

static INLINE void granite_cmdbuf_set_subgroup_size_log2(granite_cmdbuf *cmd, unsigned full_group, unsigned min_log2,
	unsigned max_log2)
{
	GRANITE_CMDBUF_SET_STATIC(cmd, subgroup_full_group, full_group);
	GRANITE_CMDBUF_SET_STATIC(cmd, subgroup_minimum_size_log2, min_log2);
	GRANITE_CMDBUF_SET_STATIC(cmd, subgroup_maximum_size_log2, max_log2);
}

static INLINE void granite_cmdbuf_set_spec_constant_mask(granite_cmdbuf *cmd, unsigned mask)
{
	if (cmd->pipeline_state.potential_static_state.spec_constant_mask != mask)
	{
		cmd->pipeline_state.potential_static_state.spec_constant_mask = (uint8_t)mask;
		cmd->draw_state.dirty |= GRANITE_DIRTY_STATIC_STATE_BIT;
	}
}

/* (a 32-bit value: its bits, whatever its type) */
static INLINE void granite_cmdbuf_set_spec_constant(granite_cmdbuf *cmd, unsigned index, uint32_t value)
{
	if (cmd->pipeline_state.potential_static_state.spec_constants[index] != value)
	{
		cmd->pipeline_state.potential_static_state.spec_constants[index] = value;
		if (cmd->pipeline_state.potential_static_state.spec_constant_mask & (1u << index))
			cmd->draw_state.dirty |= GRANITE_DIRTY_STATIC_STATE_BIT;
	}
}

/* Blend constants the pipeline takes as dynamic state: one pipeline for
 * every value, set with vkCmdSetBlendConstants when it changes. Static
 * state again after the next clear of the state. */
static INLINE void granite_cmdbuf_set_dynamic_blend_constants(granite_cmdbuf *cmd, const float *constants)
{
	unsigned i;
	if (!cmd->pipeline_state.static_state.state.dynamic_blend_constants)
	{
		cmd->pipeline_state.static_state.state.dynamic_blend_constants = 1;
		cmd->draw_state.dirty |= GRANITE_DIRTY_STATIC_STATE_BIT;
	}
	for (i = 0; i < 4; i++)
		if (cmd->draw_state.blend_constants[i] != constants[i])
		{
			cmd->draw_state.blend_constants[i] = constants[i];
			cmd->draw_state.dirty |= GRANITE_DIRTY_BLEND_CONSTANTS_BIT;
		}
}

/* (the same, only where to write it) */
static INLINE void *granite_cmdbuf_allocate_constant_data(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	VkDeviceSize size)
{
	granite_constant_range range;
	granite_cmdbuf_allocate_constant_range(cmd, set, binding, size, &range);
	return range.host;
}

#endif
