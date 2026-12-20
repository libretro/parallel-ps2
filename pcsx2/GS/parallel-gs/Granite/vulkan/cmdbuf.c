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


#include <string.h>

#include "cmdbuf.h"
#include "command_record.h"
#include "buffer_create.h"
#include "program_pipelines.h"
#include "../util/logging.h"

static void granite_cmdbuf_begin_context(granite_cmdbuf *cmd, int compute)
{
	cmd->is_compute = compute;
	cmd->draw_state.dirty = ~0u;
	granite_binder_begin(&cmd->binder);
	memset(&cmd->draw_state.pipeline, 0, sizeof(cmd->draw_state.pipeline));
	cmd->draw_state.layout = VK_NULL_HANDLE;
	cmd->pipeline_state.layout = NULL;
	cmd->pipeline_state.program = NULL;
	cmd->pipeline_state.potential_static_state.spec_constant_mask = 0;
}

/* --- the pipeline for the state set ---------------------------------------- */

/* Not in the table: one built ahead is taken from the staged ones (after
 * collecting what the threads building ahead have handed over since the
 * last miss), else it is built here. Either way the device records it,
 * so the next device builds it ahead first. */
static int granite_cmdbuf_pipeline_miss(granite_cmdbuf *cmd, int synchronous)
{
	granite_pipeline_compile *ps = &cmd->pipeline_state;
	granite_pipeline staged = granite_program_pipelines_take_staged(&ps->program->pipelines, ps->hash);
	if (staged.pipeline == VK_NULL_HANDLE)
	{
		cmd->hooks->collect_built_pipelines(cmd->hooks->device);
		staged = granite_program_pipelines_take_staged(&ps->program->pipelines, ps->hash);
	}

	if (staged.pipeline != VK_NULL_HANDLE)
		cmd->draw_state.pipeline = granite_program_pipelines_add(&ps->program->pipelines, ps->hash, staged);
	else if (cmd->is_compute)
		cmd->draw_state.pipeline = granite_pipeline_compile_build_compute(
			cmd->builder, ps, synchronous ? GRANITE_COMPILE_SYNC : GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED);
	else
		cmd->draw_state.pipeline = granite_pipeline_compile_build_graphics(
			cmd->builder, ps, synchronous ? GRANITE_COMPILE_SYNC : GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED);
	if (cmd->draw_state.pipeline.pipeline == VK_NULL_HANDLE)
		return 0;
	if (cmd->is_compute)
		cmd->hooks->record_compute(cmd->hooks->device, ps);
	else
		cmd->hooks->record_graphics(cmd->hooks->device, ps);
	return 1;
}

/* (granite_draw_flush's: the pipeline for the state set) */
static int granite_cmdbuf_resolve_pipeline(void *self, int synchronous)
{
	granite_cmdbuf *cmd = (granite_cmdbuf *)self;
	granite_pipeline_compile *ps = &cmd->pipeline_state;
	if (cmd->is_compute)
		granite_pipeline_compile_hash_compute(ps);
	else
		granite_pipeline_compile_hash_graphics(ps);
	cmd->draw_state.pipeline = granite_program_pipelines_get(&ps->program->pipelines, ps->hash);
	if (cmd->draw_state.pipeline.pipeline == VK_NULL_HANDLE)
		return granite_cmdbuf_pipeline_miss(cmd, synchronous);
	return 1;
}

static VkPipeline granite_cmdbuf_flush(granite_cmdbuf *cmd, VkPipelineBindPoint bind_point)
{
	if (!cmd->pipeline_state.program)
		return VK_NULL_HANDLE;
	return granite_draw_flush(&cmd->draw_state, bind_point, 1, *cmd->frame_index);
}

/* --- setting up ------------------------------------------------------------- */

void granite_cmdbuf_init(granite_cmdbuf *cmd, const struct VulkanDeviceTable *table, VkDevice device,
	VkCommandBuffer vk_cmd, int type, VkPipelineCache cache, uint32_t subgroup_size_tag,
	const granite_pipeline_builder *builder, const granite_cmdbuf_hooks *hooks, const VkSampler *stock_samplers,
	const unsigned *frame_index, int debug_markers)
{
	memset(cmd, 0, sizeof(*cmd));
	cmd->table = table;
	cmd->cmd = vk_cmd;
	cmd->type = type;
	cmd->builder = builder;
	cmd->hooks = hooks;
	cmd->stock_samplers = stock_samplers;
	cmd->frame_index = frame_index;
	cmd->debug_markers = debug_markers;

	cmd->pipeline_state.cache = cache;
	/* extra state pipeline creation depends on implicitly: in the key */
	cmd->pipeline_state.subgroup_size_tag = subgroup_size_tag;

	cmd->draw_state.table = table;
	cmd->draw_state.cmd = vk_cmd;
	cmd->draw_state.device = device;
	cmd->draw_state.binder = &cmd->binder;
	cmd->draw_state.resolve = granite_cmdbuf_resolve_pipeline;
	cmd->draw_state.resolve_ctx = cmd;
	granite_cmdbuf_begin_context(cmd, 1);
	granite_binder_init(&cmd->binder);
}

/* --- barriers ----------------------------------------------------------------- */

void granite_cmdbuf_barrier(granite_cmdbuf *cmd, VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
	VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access)
{
	granite_cmd_memory_barrier(cmd->table, cmd->cmd, src_stages, src_access, dst_stages, dst_access);
}

void granite_cmdbuf_barrier_dep(granite_cmdbuf *cmd, const VkDependencyInfo *dep)
{
	cmd->table->vkCmdPipelineBarrier2(cmd->cmd, dep);
}

void granite_cmdbuf_image_barrier(granite_cmdbuf *cmd, VkImage image, uint32_t levels, uint32_t layers,
	VkImageLayout old_layout, VkImageLayout new_layout, VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
	VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access)
{
	granite_cmd_image_barrier(cmd->table, cmd->cmd, image, levels, layers, old_layout, new_layout, src_stages,
	                          src_access, dst_stages, dst_access);
}

/* --- render passes ------------------------------------------------------------ */

void granite_cmdbuf_begin_render_pass(granite_cmdbuf *cmd, VkFramebuffer framebuffer,
	const granite_cached_render_pass *compatible_pass, const granite_cached_render_pass *actual_pass,
	uint32_t width, uint32_t height, uint32_t num_color, uint32_t clear_mask, const VkClearColorValue *clear_color)
{
	cmd->framebuffer = framebuffer;
	cmd->pipeline_state.compatible_render_pass = compatible_pass;
	cmd->actual_render_pass = actual_pass;
	granite_cmd_begin_render_pass(cmd->table, cmd->cmd, actual_pass->render_pass, framebuffer, width, height,
	                              num_color, clear_mask, clear_color, &cmd->draw_state.viewport,
	                              &cmd->draw_state.scissor);
	granite_cmdbuf_begin_context(cmd, 0);
}

void granite_cmdbuf_end_render_pass(granite_cmdbuf *cmd)
{
	cmd->table->vkCmdEndRenderPass(cmd->cmd);
	cmd->framebuffer = VK_NULL_HANDLE;
	cmd->actual_render_pass = NULL;
	cmd->pipeline_state.compatible_render_pass = NULL;
	granite_cmdbuf_begin_context(cmd, 1);
}

/* --- program and state ----------------------------------------------------- */

static void granite_cmdbuf_set_program_layout(granite_cmdbuf *cmd, const granite_layout *layout)
{
	if (granite_binder_change_layout(&cmd->binder,
	                                 cmd->pipeline_state.layout ? &cmd->pipeline_state.layout->binder_layout : NULL,
	                                 &layout->binder_layout))
		cmd->draw_state.dirty |= GRANITE_DIRTY_PUSH_CONSTANTS_BIT;

	cmd->pipeline_state.layout = layout;
	cmd->draw_state.layout = layout->pipeline_layout.layout;
	cmd->draw_state.binder_layout = &layout->binder_layout;
	cmd->draw_state.push_range = layout->layout.push_constant_range;
}

void granite_cmdbuf_set_program(granite_cmdbuf *cmd, granite_program *program)
{
	if (cmd->pipeline_state.program == program)
		return;
	cmd->pipeline_state.program = program;
	memset(&cmd->draw_state.pipeline, 0, sizeof(cmd->draw_state.pipeline));
	cmd->draw_state.dirty |= GRANITE_DIRTY_PIPELINE_BIT;
	if (program)
		granite_cmdbuf_set_program_layout(cmd, program->layout);
}

void granite_cmdbuf_set_viewport(granite_cmdbuf *cmd, const VkViewport *viewport)
{
	cmd->draw_state.viewport = *viewport;
	cmd->draw_state.dirty |= GRANITE_DIRTY_VIEWPORT_BIT;
}

void granite_cmdbuf_set_scissor(granite_cmdbuf *cmd, const VkRect2D *rect)
{
	cmd->draw_state.scissor = *rect;
	cmd->draw_state.dirty |= GRANITE_DIRTY_SCISSOR_BIT;
}

void granite_cmdbuf_push_constants(granite_cmdbuf *cmd, const void *data, VkDeviceSize offset, VkDeviceSize range)
{
	memcpy(cmd->binder.push_constant_data + offset, data, (size_t)range);
	cmd->draw_state.dirty |= GRANITE_DIRTY_PUSH_CONSTANTS_BIT;
}

void granite_cmdbuf_allocate_constant_range(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkDeviceSize size,
	granite_constant_range *range)
{
	VK_ASSERT(size <= GRANITE_MAX_UBO_SIZE);
	if (!granite_buffer_block_allocate(&cmd->ubo_block, size, range))
	{
		cmd->hooks->request_block(cmd->hooks->device, &cmd->ubo_block, size, 0);
		granite_buffer_block_allocate(&cmd->ubo_block, size, range);
	}
	granite_cmdbuf_set_buffer(cmd, set, binding, range->buffer->state.buffer, range->buffer->cookie, range->offset,
	                          range->padded_size);
}

void granite_cmdbuf_request_staging(granite_cmdbuf *cmd, VkDeviceSize size, granite_block_allocation *out)
{
	memset(out, 0, sizeof(*out));
	if (size == 0)
		return;
	if (!granite_buffer_block_allocate(&cmd->staging_block, size, out))
	{
		cmd->hooks->request_block(cmd->hooks->device, &cmd->staging_block, size, 1);
		granite_buffer_block_allocate(&cmd->staging_block, size, out);
	}
}

void *granite_cmdbuf_update_buffer(granite_cmdbuf *cmd, const struct granite_buffer_handle *buffer,
	VkDeviceSize offset, VkDeviceSize size)
{
	granite_block_allocation data;
	granite_cmdbuf_request_staging(cmd, size, &data);
	if (data.host)
		granite_cmd_copy_buffer(cmd->table, cmd->cmd, buffer->state.buffer, offset, data.buffer->state.buffer,
		                        data.offset, size);
	return data.host;
}

void granite_cmdbuf_end(granite_cmdbuf *cmd)
{
	/* (the caller holds the device's submission lock) */
	granite_cmdbuf_end_recording(cmd);
	if (cmd->ubo_block.mapped)
		cmd->hooks->request_block(cmd->hooks->device, &cmd->ubo_block, 0, 0);
	if (cmd->staging_block.mapped)
		cmd->hooks->request_block(cmd->hooks->device, &cmd->staging_block, 0, 1);
}


void granite_cmdbuf_set_opaque_sprite_state(granite_cmdbuf *cmd)
{
	/* (the spec constant mask is not in the static state: kept) */
	memset(&cmd->pipeline_state.static_state.state, 0, sizeof(cmd->pipeline_state.static_state.state));
	cmd->pipeline_state.static_state.state.write_mask = ~0u;
	cmd->draw_state.dirty |= GRANITE_DIRTY_STATIC_STATE_BIT;
}

/* --- what is bound ------------------------------------------------------------ */

void granite_cmdbuf_set_buffer(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkBuffer buffer, uint64_t cookie,
	VkDeviceSize offset, VkDeviceSize range)
{
	granite_binder_set_buffer(&cmd->binder, set, binding, buffer, cookie, offset, range);
}

void granite_cmdbuf_set_buffer_view(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkBufferView view,
	uint64_t cookie)
{
	granite_binder_set_buffer_view(&cmd->binder, set, binding, view, cookie);
}

void granite_cmdbuf_set_image(granite_cmdbuf *cmd, unsigned set, unsigned binding, VkImageView view,
	VkImageLayout layout, uint64_t cookie)
{
	granite_binder_set_image(&cmd->binder, set, binding, view, layout, cookie);
}

void granite_cmdbuf_set_sampler(granite_cmdbuf *cmd, unsigned set, unsigned binding, unsigned stock)
{
	granite_binder_set_sampler(&cmd->binder, set, binding, cmd->stock_samplers, stock);
}

void granite_cmdbuf_set_bindless(granite_cmdbuf *cmd, unsigned set, VkDescriptorSet descriptor_set)
{
	granite_binder_set_bindless(&cmd->binder, set, descriptor_set);
}

/* --- draws and dispatches ----------------------------------------------------- */

void granite_cmdbuf_draw(granite_cmdbuf *cmd, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
	uint32_t first_instance)
{
	if (granite_cmdbuf_flush(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS) != VK_NULL_HANDLE)
		cmd->table->vkCmdDraw(cmd->cmd, vertex_count, instance_count, first_vertex, first_instance);
	else
		pgs_log(3, "Failed to flush render state, draw call will be dropped.\n");
}

void granite_cmdbuf_dispatch(granite_cmdbuf *cmd, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z)
{
	if (granite_cmdbuf_flush(cmd, VK_PIPELINE_BIND_POINT_COMPUTE) != VK_NULL_HANDLE)
		cmd->table->vkCmdDispatch(cmd->cmd, groups_x, groups_y, groups_z);
	else
		pgs_log(3, "Failed to flush render state, dispatch will be dropped.\n");
}

void granite_cmdbuf_dispatch_indirect(granite_cmdbuf *cmd, VkBuffer buffer, VkDeviceSize offset)
{
	if (granite_cmdbuf_flush(cmd, VK_PIPELINE_BIND_POINT_COMPUTE) != VK_NULL_HANDLE)
		cmd->table->vkCmdDispatchIndirect(cmd->cmd, buffer, offset);
	else
		pgs_log(3, "Failed to flush render state, dispatch will be dropped.\n");
}

/* --- the state for building ahead ---------------------------------------------- */

void granite_cmdbuf_extract_pipeline_state(const granite_cmdbuf *cmd, granite_pipeline_compile *compile)
{
	*compile = cmd->pipeline_state;
	if (!compile->program)
	{
		pgs_log(3, "Attempting to extract pipeline state when no program is bound.\n");
		return;
	}
	if (cmd->is_compute)
		granite_pipeline_compile_hash_compute(compile);
	else
		granite_pipeline_compile_hash_graphics(compile);
}

void granite_cmdbuf_extract_graphics_pipeline_state(const granite_cmdbuf *cmd, granite_pipeline_compile *compile,
	const granite_cached_render_pass *pass)
{
	*compile = cmd->pipeline_state;
	compile->compatible_render_pass = pass;
	if (compile->program)
		granite_pipeline_compile_hash_graphics(compile);
}

/* --- labels and the end ------------------------------------------------------- */

/* Labels and regions are recorded only for a tool that reads them: with
 * none attached each is a driver call on the draw path nothing sees. */
void granite_cmdbuf_insert_label(granite_cmdbuf *cmd, const char *name, const float *color)
{
	if (cmd->debug_markers && vkCmdInsertDebugUtilsLabelEXT)
		granite_cmd_label(vkCmdInsertDebugUtilsLabelEXT, cmd->cmd, name, color);
}

void granite_cmdbuf_begin_region(granite_cmdbuf *cmd, const char *name, const float *color)
{
	if (cmd->debug_markers && vkCmdBeginDebugUtilsLabelEXT)
		granite_cmd_label(vkCmdBeginDebugUtilsLabelEXT, cmd->cmd, name, color);
}

void granite_cmdbuf_end_region(granite_cmdbuf *cmd)
{
	if (cmd->debug_markers && vkCmdEndDebugUtilsLabelEXT)
		vkCmdEndDebugUtilsLabelEXT(cmd->cmd);
}

void granite_cmdbuf_end_recording(granite_cmdbuf *cmd)
{
	if (cmd->is_ended)
		return;
	cmd->is_ended = 1;
	if (cmd->table->vkEndCommandBuffer(cmd->cmd) != VK_SUCCESS)
		pgs_log(3, "Failed to end command buffer.\n");
}
