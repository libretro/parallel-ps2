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
#include "command_buffer.hpp"
#include "pipeline_hash.h"
#include "pipeline_build.h"
#include "descriptor_binder.h"
#include "command_record.h"

static_assert(GRANITE_NUM_BINDINGS == Vulkan::VULKAN_NUM_BINDINGS &&
              GRANITE_PUSH_CONSTANT_SIZE == Vulkan::VULKAN_PUSH_CONSTANT_SIZE &&
              GRANITE_NUM_DESCRIPTOR_SETS == Vulkan::VULKAN_NUM_DESCRIPTOR_SETS,
              "descriptor_binder.h's limits are Granite's");

static_assert(GRANITE_DYNAMIC_VIEWPORT_BIT == Vulkan::COMMAND_BUFFER_DIRTY_VIEWPORT_BIT &&
              GRANITE_DYNAMIC_SCISSOR_BIT == Vulkan::COMMAND_BUFFER_DIRTY_SCISSOR_BIT &&
              GRANITE_DYNAMIC_BLEND_CONSTANTS_BIT == Vulkan::COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT,
              "pipeline_build.h's dynamic state bits are the command buffer's");
static_assert(GRANITE_NUM_SHADER_STAGES == unsigned(Vulkan::ShaderStage::Count) &&
              GRANITE_NUM_COLOR_ATTACHMENTS == Vulkan::VULKAN_NUM_ATTACHMENTS &&
              GRANITE_NUM_USER_SPEC_CONSTANTS == Vulkan::VULKAN_NUM_USER_SPEC_CONSTANTS,
              "pipeline_build.h's limits are Granite's");
#include "device.hpp"
#include "image_format.h"
#include "thread_id.hpp"
#include <features/features_cpu.h>
#include <string.h>

using namespace Util;

namespace Vulkan
{

static inline uint32_t get_combined_spec_constant_mask(const DeferredPipelineCompile &compile)
{
	return compile.potential_static_state.spec_constant_mask;
}

CommandBuffer::CommandBuffer(Device *device_, VkCommandBuffer cmd_, VkPipelineCache cache, Type type_, bool secondary)
    : device(device_)
    , table(device_->get_device_table())
    , cmd(cmd_)
    , type(type_)
	, is_secondary(secondary)
{
	pipeline_state.cache = cache;
	draw_state.table = &table;
	draw_state.cmd = cmd;
	draw_state.device = device->get_device();
	draw_state.binder = &binder;
	draw_state.resolve = resolve_pipeline;
	draw_state.resolve_ctx = this;
	begin_compute();
	memset(&pipeline_state.static_state, 0, sizeof(pipeline_state.static_state));
	granite_binder_init(&binder);

	// Set up extra state which PSO creation depends on implicitly.
	// This needs to affect hashing to make Fossilize path behave as expected.
	auto &features = device->get_device_features();
	pipeline_state.subgroup_size_tag =
			(features.vk13_props.minSubgroupSize << 0) |
			(features.vk13_props.maxSubgroupSize << 8);

}

CommandBuffer::~CommandBuffer()
{
	VK_ASSERT(!ubo_block.is_mapped());
	VK_ASSERT(!staging_block.is_mapped());
}

void CommandBuffer::fill_buffer(const Buffer &dst, uint32_t value)
{
	fill_buffer(dst, value, 0, VK_WHOLE_SIZE);
}

void CommandBuffer::fill_buffer(const Buffer &dst, uint32_t value, VkDeviceSize offset, VkDeviceSize size)
{
	table.vkCmdFillBuffer(cmd, dst.get_buffer(), offset, size, value);
}

void CommandBuffer::copy_buffer(const Buffer &dst, VkDeviceSize dst_offset, const Buffer &src, VkDeviceSize src_offset,
                                VkDeviceSize size)
{
	granite_cmd_copy_buffer(&table, cmd, dst.get_buffer(), dst_offset, src.get_buffer(), src_offset, size);
}

void CommandBuffer::copy_buffer(const Buffer &dst, const Buffer &src)
{
	VK_ASSERT(dst.get_create_info().size == src.get_create_info().size);
	copy_buffer(dst, 0, src, 0, dst.get_create_info().size);
}

void CommandBuffer::copy_image(const Vulkan::Image &dst, const Vulkan::Image &src, const VkOffset3D &dst_offset,
                               const VkOffset3D &src_offset, const VkExtent3D &extent,
                               const VkImageSubresourceLayers &dst_subresource,
                               const VkImageSubresourceLayers &src_subresource)
{
	granite_cmd_copy_image(&table, cmd, dst.get_image(), src.get_image(), &dst_offset, &src_offset, &extent,
	                       &dst_subresource, &src_subresource);
}

void CommandBuffer::copy_buffer_to_image(const Image &image, const Buffer &buffer, unsigned num_blits,
                                         const VkBufferImageCopy *blits)
{
	table.vkCmdCopyBufferToImage(cmd, buffer.get_buffer(),
	                             image.get_image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_blits, blits);
}

void CommandBuffer::barrier(VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
                            VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access)
{
	VK_ASSERT(!actual_render_pass);
	VK_ASSERT(!framebuffer);
	granite_cmd_memory_barrier(&table, cmd, src_stages, src_access, dst_stages, dst_access);
}

void CommandBuffer::barrier(const VkDependencyInfo &dep)
{
	VK_ASSERT(!actual_render_pass);
	VK_ASSERT(!framebuffer);
	table.vkCmdPipelineBarrier2(cmd, &dep);
}

void CommandBuffer::image_barrier(const Image &image,
                                  VkImageLayout old_layout, VkImageLayout new_layout,
                                  VkPipelineStageFlags2 src_stages, VkAccessFlags2 src_access,
                                  VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access)
{
	VK_ASSERT(!actual_render_pass);
	VK_ASSERT(!framebuffer);
	granite_cmd_image_barrier(&table, cmd, image.get_image(), image.get_create_info().levels,
	                          image.get_create_info().layers, old_layout, new_layout, src_stages, src_access,
	                          dst_stages, dst_access);
}

void CommandBuffer::image_barriers(uint32_t image_barriers, const VkImageMemoryBarrier2 *images)
{
	VK_ASSERT(!actual_render_pass);
	VK_ASSERT(!framebuffer);
	granite_cmd_image_barriers(&table, cmd, image_barriers, images);
}

void CommandBuffer::begin_context()
{
	draw_state.dirty = ~0u;
	granite_binder_begin(&binder);
	draw_state.pipeline = {};
	draw_state.layout = VK_NULL_HANDLE;
	pipeline_state.layout = nullptr;
	pipeline_state.program = nullptr;
	pipeline_state.potential_static_state.spec_constant_mask = 0;
}

void CommandBuffer::begin_compute()
{
	is_compute = true;
	begin_context();
}

void CommandBuffer::begin_graphics()
{
	is_compute = false;
	begin_context();
}

void CommandBuffer::begin_render_pass(const RenderPassInfo &info, VkSubpassContents contents)
{
	VK_ASSERT(!framebuffer);
	VK_ASSERT(!pipeline_state.compatible_render_pass);
	VK_ASSERT(!actual_render_pass);

	/* One colour attachment, whose view is its framebuffer */
	VK_ASSERT(info.num_color_attachments == 1 && info.color_attachments[0]->get_framebuffer());
	framebuffer = info.color_attachments[0]->get_framebuffer();
	pipeline_state.compatible_render_pass = info.color_attachments[0]->get_compatible_render_pass();
	actual_render_pass = &device->request_render_pass(info, false);

	granite_cmd_begin_render_pass(&table, cmd, actual_render_pass->get_render_pass(), framebuffer,
	                              info.color_attachments[0]->get_view_width(),
	                              info.color_attachments[0]->get_view_height(), info.num_color_attachments,
	                              info.clear_attachments, info.clear_color, contents, &draw_state.viewport, &draw_state.scissor);

	current_contents = contents;
	begin_graphics();
}

void CommandBuffer::end_render_pass()
{
	VK_ASSERT(framebuffer);
	VK_ASSERT(actual_render_pass);
	VK_ASSERT(pipeline_state.compatible_render_pass);

	table.vkCmdEndRenderPass(cmd);

	framebuffer = VK_NULL_HANDLE;
	actual_render_pass = nullptr;
	pipeline_state.compatible_render_pass = nullptr;
	begin_compute();
}

static void log_compile_time(const char *tag, Hash hash,
                             int64_t time_ns, VkResult result,
                             CommandBuffer::CompileMode mode)
{
	bool stall = time_ns >= 5 * 1000 * 1000 && mode != CommandBuffer::CompileMode::AsyncThread;
	// If a compile takes more than 5 ms and it's not happening on an async thread,
	// we consider it a stall.
	if (stall)
	{
		double time_us = 1e-3 * double(time_ns);
		const char *mode_str;

		switch (mode)
		{
		case CommandBuffer::CompileMode::Sync:
			mode_str = "sync";
			break;

		case CommandBuffer::CompileMode::FailOnCompileRequired:
			mode_str = "fail-on-compile-required";
			break;

		default:
			mode_str = "async-thread";
			break;
		}

		{
			LOGW("Stalled compile (%s, %016llx): thread %u - %.3f us (mode: %s, success: %s).\n",
			     tag, static_cast<unsigned long long>(hash),
			     get_current_thread_index(),
			     time_us, mode_str, result == VK_SUCCESS ? "yes" : "no");
		}
	}
}

Pipeline CommandBuffer::build_compute_pipeline(Device *device, const DeferredPipelineCompile &compile,
                                               CompileMode mode)
{
	// If we don't have pipeline creation cache control feature,
	// we must assume compilation can be synchronous.
	if (mode == CompileMode::FailOnCompileRequired &&
	    (device->get_workarounds().broken_pipeline_cache_control ||
	     !device->get_device_features().vk13_features.pipelineCreationCacheControl))
	{
		return {};
	}

	const auto &state = compile.static_state.state;
	granite_subgroup_caps caps;
	device->get_subgroup_caps(&caps);
	granite_compute_pipeline_desc desc;
	if (!granite_compute_pipeline_desc_init(&desc, compile.layout->get_layout(),
	                                        compile.program->get_shader(ShaderStage::Compute)->get_module(),
	                                        compile.layout->get_resource_layout().combined_spec_constant_mask &
	                                        get_combined_spec_constant_mask(compile),
	                                        compile.potential_static_state.spec_constants, &caps,
	                                        state.subgroup_control_size, state.subgroup_full_group,
	                                        state.subgroup_minimum_size_log2, state.subgroup_maximum_size_log2,
	                                        mode == CompileMode::FailOnCompileRequired))
	{
		LOGE("Subgroup size configuration not supported.\n");
		return {};
	}

	VkPipeline compute_pipeline = VK_NULL_HANDLE;
	auto &table = device->get_device_table();

	auto start_ts = (int64_t(cpu_features_get_time_usec()) * 1000);
	VkResult vr = table.vkCreateComputePipelines(device->get_device(), compile.cache, 1, &desc.info, nullptr,
	                                             &compute_pipeline);
	auto end_ts = (int64_t(cpu_features_get_time_usec()) * 1000);
	log_compile_time("compute", compile.hash, end_ts - start_ts, vr, mode);

	if (vr != VK_SUCCESS || compute_pipeline == VK_NULL_HANDLE)
	{
		if (vr < 0)
			LOGE("Failed to create compute pipeline!\n");
		return {};
	}

	/* Built ahead: the caller's to hand over, nothing holds it yet. */
	if (mode == CompileMode::AsyncThread)
		return { compute_pipeline, 0 };
	auto returned_pipeline = compile.program->add_pipeline(compile.hash, { compute_pipeline, 0 });
	if (returned_pipeline.pipeline != compute_pipeline)
		table.vkDestroyPipeline(device->get_device(), compute_pipeline, nullptr);
	return returned_pipeline;
}

void CommandBuffer::extract_pipeline_state(DeferredPipelineCompile &compile) const
{
	compile = pipeline_state;

	if (!compile.program)
	{
		LOGE("Attempting to extract pipeline state when no program is bound.\n");
		return;
	}

	if (is_compute)
		update_hash_compute_pipeline(compile);
	else
		update_hash_graphics_pipeline(compile);
}

Pipeline CommandBuffer::build_graphics_pipeline(Device *device, const DeferredPipelineCompile &compile,
                                                CompileMode mode)
{
	// If we don't have pipeline creation cache control feature,
	// we must assume compilation can be synchronous.
	if (mode == CompileMode::FailOnCompileRequired &&
	    (device->get_workarounds().broken_pipeline_cache_control ||
	     !device->get_device_features().vk13_features.pipelineCreationCacheControl))
	{
		return {};
	}

	const auto &st = compile.static_state.state;
	const auto &resource_layout = compile.layout->get_resource_layout();
	granite_graphics_pipeline_state state;
	state.layout = compile.layout->get_layout();
	state.render_pass = compile.compatible_render_pass->get_render_pass();
	state.num_color_attachments = compile.compatible_render_pass->get_num_color_attachments();
	state.sample_count = compile.compatible_render_pass->get_sample_count();
	state.render_target_mask = resource_layout.render_target_mask;
	for (unsigned i = 0; i < GRANITE_NUM_SHADER_STAGES; i++)
	{
		auto *shader = compile.program->get_shader(static_cast<ShaderStage>(i));
		state.modules[i] = shader ? shader->get_module() : VK_NULL_HANDLE;
		state.stage_spec_masks[i] = resource_layout.spec_constant_mask[i];
	}
	state.spec_mask = get_combined_spec_constant_mask(compile);
	state.spec_constants = compile.potential_static_state.spec_constants;
	state.write_mask = st.write_mask;
	state.blend_enable = st.blend_enable;
	state.dynamic_blend_constants = st.dynamic_blend_constants;
	state.src_color_blend = st.src_color_blend;
	state.dst_color_blend = st.dst_color_blend;
	state.color_blend_op = st.color_blend_op;
	state.src_alpha_blend = st.src_alpha_blend;
	state.dst_alpha_blend = st.dst_alpha_blend;
	state.alpha_blend_op = st.alpha_blend_op;
	state.blend_constants = compile.potential_static_state.blend_constants;
	state.fail_on_compile_required = mode == CompileMode::FailOnCompileRequired;

	granite_graphics_pipeline_desc desc;
	granite_graphics_pipeline_desc_init(&desc, &state);
	const uint32_t dynamic_mask = desc.dynamic_mask;

	VkPipeline pipeline = VK_NULL_HANDLE;
	auto &table = device->get_device_table();

	auto start_ts = (int64_t(cpu_features_get_time_usec()) * 1000);
	VkResult res = table.vkCreateGraphicsPipelines(device->get_device(), compile.cache, 1, &desc.info, nullptr, &pipeline);
	auto end_ts = (int64_t(cpu_features_get_time_usec()) * 1000);
	log_compile_time("graphics", compile.hash, end_ts - start_ts, res, mode);

	if (res != VK_SUCCESS || pipeline == VK_NULL_HANDLE)
	{
		if (res < 0)
			LOGE("Failed to create graphics pipeline!\n");
		return {};
	}

	/* Built ahead: the caller's to hand over, nothing holds it yet. */
	if (mode == CompileMode::AsyncThread)
		return { pipeline, dynamic_mask };
	auto returned_pipeline = compile.program->add_pipeline(compile.hash, { pipeline, dynamic_mask });
	if (returned_pipeline.pipeline != pipeline)
		table.vkDestroyPipeline(device->get_device(), pipeline, nullptr);
	return returned_pipeline;
}

bool CommandBuffer::flush_compute_pipeline(bool synchronous)
{
	update_hash_compute_pipeline(pipeline_state);
	draw_state.pipeline = pipeline_state.program->get_pipeline(pipeline_state.hash);
	if (draw_state.pipeline.pipeline == VK_NULL_HANDLE)
		return flush_compute_pipeline_miss(synchronous);
	return true;
}

/* Not in the table: one built ahead is taken from the staged ones -
 * after collecting what the threads building ahead have handed over
 * since the last miss - else it is built here. Either way the device
 * records it, so the next device builds it ahead first. */
static Pipeline take_built_pipeline(Device *device, Program *program, Util::Hash hash)
{
	Pipeline staged = program->take_staged_pipeline(hash);
	if (staged.pipeline == VK_NULL_HANDLE)
	{
		device->collect_built_pipelines();
		staged = program->take_staged_pipeline(hash);
	}
	return staged;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
bool CommandBuffer::flush_compute_pipeline_miss(bool synchronous)
{
	Pipeline staged = take_built_pipeline(device, pipeline_state.program, pipeline_state.hash);

	if (staged.pipeline != VK_NULL_HANDLE)
		draw_state.pipeline = pipeline_state.program->add_pipeline(pipeline_state.hash, staged);
	else
		draw_state.pipeline = build_compute_pipeline(
			device, pipeline_state,
			synchronous ? CompileMode::Sync : CompileMode::FailOnCompileRequired);
	if (draw_state.pipeline.pipeline == VK_NULL_HANDLE)
		return false;
	device->record_compute_pipeline(pipeline_state);
	return true;
}

/* The pipeline keys: pipeline_hash.c. */
void CommandBuffer::update_hash_compute_pipeline(DeferredPipelineCompile &compile)
{
	const auto &state = compile.static_state.state;
	compile.hash = granite_compute_pipeline_hash(
			compile.program->get_hash(), compile.layout->get_hash(),
			compile.layout->get_resource_layout().combined_spec_constant_mask & get_combined_spec_constant_mask(compile),
			compile.potential_static_state.spec_constants, state.subgroup_control_size,
			state.subgroup_minimum_size_log2, state.subgroup_maximum_size_log2, state.subgroup_full_group,
			compile.subgroup_size_tag);
}

void CommandBuffer::update_hash_graphics_pipeline(DeferredPipelineCompile &compile)
{
	const auto &state = compile.static_state.state;
	compile.hash = granite_graphics_pipeline_hash(
			compile.compatible_render_pass->get_hash(), compile.program->get_hash(), compile.layout->get_hash(),
			compile.static_state.words, sizeof(compile.static_state.words), state.blend_enable,
			state.dynamic_blend_constants, state.src_color_blend, state.src_alpha_blend, state.dst_color_blend,
			state.dst_alpha_blend, compile.potential_static_state.blend_constants,
			compile.layout->get_resource_layout().combined_spec_constant_mask & get_combined_spec_constant_mask(compile),
			compile.potential_static_state.spec_constants);
}

bool CommandBuffer::flush_graphics_pipeline(bool synchronous)
{
	update_hash_graphics_pipeline(pipeline_state);
	draw_state.pipeline = pipeline_state.program->get_pipeline(pipeline_state.hash);
	if (draw_state.pipeline.pipeline == VK_NULL_HANDLE)
		return flush_graphics_pipeline_miss(synchronous);
	return true;
}

/* As flush_compute_pipeline_miss. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
bool CommandBuffer::flush_graphics_pipeline_miss(bool synchronous)
{
	Pipeline staged = take_built_pipeline(device, pipeline_state.program, pipeline_state.hash);

	if (staged.pipeline != VK_NULL_HANDLE)
		draw_state.pipeline = pipeline_state.program->add_pipeline(pipeline_state.hash, staged);
	else
		draw_state.pipeline = build_graphics_pipeline(
			device, pipeline_state,
			synchronous ? CompileMode::Sync : CompileMode::FailOnCompileRequired);
	if (draw_state.pipeline.pipeline == VK_NULL_HANDLE)
		return false;
	device->record_graphics_pipeline(pipeline_state);
	return true;
}

void CommandBuffer::extract_graphics_pipeline_state(DeferredPipelineCompile &compile,
                                                    const RenderPass &pass) const
{
	compile = pipeline_state;
	compile.compatible_render_pass = &pass;
	if (compile.program)
		update_hash_graphics_pipeline(compile);
}

/* (granite_draw_flush's: the pipeline for the state set) */
int CommandBuffer::resolve_pipeline(void *self, int synchronous)
{
	CommandBuffer *cmd = static_cast<CommandBuffer *>(self);
	return cmd->is_compute ? cmd->flush_compute_pipeline(synchronous != 0) : cmd->flush_graphics_pipeline(synchronous != 0);
}

/* (draw_state.c) */
VkPipeline CommandBuffer::flush_compute_state(bool synchronous)
{
	if (!pipeline_state.program)
		return VK_NULL_HANDLE;
	VK_ASSERT(pipeline_state.layout);
	return granite_draw_flush(&draw_state, VK_PIPELINE_BIND_POINT_COMPUTE, synchronous, device->frame_context_index);
}

VkPipeline CommandBuffer::flush_render_state(bool synchronous)
{
	if (!pipeline_state.program)
		return VK_NULL_HANDLE;
	VK_ASSERT(pipeline_state.layout);
	return granite_draw_flush(&draw_state, VK_PIPELINE_BIND_POINT_GRAPHICS, synchronous, device->frame_context_index);
}

void CommandBuffer::set_viewport(const VkViewport &viewport_)
{
	VK_ASSERT(framebuffer);
	draw_state.viewport = viewport_;
	set_dirty(COMMAND_BUFFER_DIRTY_VIEWPORT_BIT);
}

void CommandBuffer::set_scissor(const VkRect2D &rect)
{
	VK_ASSERT(framebuffer);
	VK_ASSERT(rect.offset.x >= 0);
	VK_ASSERT(rect.offset.y >= 0);
	draw_state.scissor = rect;
	set_dirty(COMMAND_BUFFER_DIRTY_SCISSOR_BIT);
}

void CommandBuffer::push_constants(const void *data, VkDeviceSize offset, VkDeviceSize range)
{
	VK_ASSERT(offset + range <= VULKAN_PUSH_CONSTANT_SIZE);
	memcpy(binder.push_constant_data + offset, data, range);
	set_dirty(COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT);
}

void CommandBuffer::set_program(Program *program)
{
	if (pipeline_state.program == program)
		return;

	pipeline_state.program = program;
	draw_state.pipeline = {};

	set_dirty(COMMAND_BUFFER_DIRTY_PIPELINE_BIT);
	if (!program)
		return;

	set_program_layout(program->get_pipeline_layout());
}

void CommandBuffer::set_program_layout(const PipelineLayout *layout)
{
	VK_ASSERT(layout);
	if (granite_binder_change_layout(&binder,
	                                 pipeline_state.layout ? &pipeline_state.layout->get_binder_layout() : nullptr,
	                                 &layout->get_binder_layout()))
		set_dirty(COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT);

	pipeline_state.layout = layout;
	draw_state.layout = layout->get_layout();
	draw_state.binder_layout = &layout->get_binder_layout();
	draw_state.push_range = layout->get_resource_layout().push_constant_range;
	VK_ASSERT(draw_state.push_range.offset == 0);
}

void *CommandBuffer::allocate_constant_data(unsigned set, unsigned binding, VkDeviceSize size)
{
	VK_ASSERT(size <= VULKAN_MAX_UBO_SIZE);
	auto data = ubo_block.allocate(size);
	if (!data.host)
	{
		device->request_uniform_block(ubo_block, size);
		data = ubo_block.allocate(size);
	}
	set_uniform_buffer(set, binding, *data.buffer, data.offset, data.padded_size);
	return data.host;
}

BufferBlockAllocation CommandBuffer::request_scratch_buffer_memory(VkDeviceSize size)
{
	if (size == 0)
		return {};

	auto data = staging_block.allocate(size);
	if (!data.host)
	{
		device->request_staging_block(staging_block, size);
		data = staging_block.allocate(size);
	}

	return data;
}

void *CommandBuffer::update_buffer(const Buffer &buffer, VkDeviceSize offset, VkDeviceSize size)
{
	auto data = request_scratch_buffer_memory(size);
	if (data.host)
		copy_buffer(buffer, offset, *data.buffer, data.offset, size);
	return data.host;
}

void CommandBuffer::set_uniform_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset,
                                       VkDeviceSize range)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	VK_ASSERT(buffer.get_create_info().usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	granite_binder_set_buffer(&binder, set, binding, buffer.get_buffer(), buffer.get_cookie(), offset, range);
}

void CommandBuffer::set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset,
                                       VkDeviceSize range)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	VK_ASSERT(buffer.get_create_info().usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	granite_binder_set_buffer(&binder, set, binding, buffer.get_buffer(), buffer.get_cookie(), offset, range);
}

void CommandBuffer::set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer)
{
	set_storage_buffer(set, binding, buffer, 0, buffer.get_create_info().size);
}

void CommandBuffer::set_buffer_view(unsigned set, unsigned binding, const BufferView &view)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	VK_ASSERT(view.get_buffer().get_create_info().usage & VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
	/* a uniform texel buffer's cookie: the view's, plus one */
	granite_binder_set_buffer_view(&binder, set, binding, view.get_view(), view.get_cookie() + 1);
}

void CommandBuffer::set_texture(unsigned set, unsigned binding,
                                VkImageView view, VkImageLayout layout, uint64_t cookie)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	granite_binder_set_image(&binder, set, binding, view, layout, cookie);
}

void CommandBuffer::set_bindless(unsigned set, const BindlessDescriptorSet &handle)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(handle.valid);
	granite_binder_set_bindless(&binder, set, handle.handle.set);
}

void CommandBuffer::set_texture(unsigned set, unsigned binding, const ImageView &view)
{
	VK_ASSERT(view.get_image().get_create_info().usage & VK_IMAGE_USAGE_SAMPLED_BIT);
	set_texture(set, binding, view.get_view().view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
	            view.get_cookie());
}

enum CookieBits
{
	COOKIE_BIT_UNORM = 1 << 0,
	COOKIE_BIT_SRGB = 1 << 1,
	COOKIE_BIT_PER_MIP = 1 << 4
};

void CommandBuffer::set_texture(unsigned set, unsigned binding, const ImageView &view, StockSampler stock)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	VK_ASSERT(view.get_image().get_create_info().usage & VK_IMAGE_USAGE_SAMPLED_BIT);
	set_sampler(set, binding, stock);
	set_texture(set, binding, view);
}

void CommandBuffer::set_sampler(unsigned set, unsigned binding, StockSampler stock)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	granite_binder_set_sampler(&binder, set, binding, device->get_stock_samplers(), unsigned(stock));
}

void CommandBuffer::set_storage_texture_level(unsigned set, unsigned binding,
                                              const Vulkan::ImageView &view, unsigned level)
{
	VK_ASSERT(view.get_image().get_create_info().usage & VK_IMAGE_USAGE_STORAGE_BIT);
	auto &mip_view = view.get_mip_view(level);
	set_texture(set, binding, mip_view.view,
	            VK_IMAGE_LAYOUT_GENERAL,
	            view.get_cookie() | COOKIE_BIT_PER_MIP | level);
}


void CommandBuffer::draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance)
{
	VK_ASSERT(!is_compute);
	if (flush_render_state(true) != VK_NULL_HANDLE)
	{
		VK_ASSERT(pipeline_state.program->get_shader(ShaderStage::Vertex) != nullptr);
		table.vkCmdDraw(cmd, vertex_count, instance_count, first_vertex, first_instance);
	}
	else
		LOGE("Failed to flush render state, draw call will be dropped.\n");
}

void CommandBuffer::dispatch_indirect(const Buffer &buffer, VkDeviceSize offset)
{
	VK_ASSERT(is_compute);
	if (flush_compute_state(true) != VK_NULL_HANDLE)
	{
		table.vkCmdDispatchIndirect(cmd, buffer.get_buffer(), offset);
	}
	else
		LOGE("Failed to flush render state, dispatch will be dropped.\n");
}

void CommandBuffer::dispatch(uint32_t groups_x, uint32_t groups_y, uint32_t groups_z)
{
	VK_ASSERT(is_compute);
	if (flush_compute_state(true) != VK_NULL_HANDLE)
	{
		table.vkCmdDispatch(cmd, groups_x, groups_y, groups_z);
	}
	else
		LOGE("Failed to flush render state, dispatch will be dropped.\n");
}

void CommandBuffer::clear_render_state()
{
	// Preserve spec constant mask.
	auto &state = pipeline_state.static_state.state;
	memset(&state, 0, sizeof(state));
}

void CommandBuffer::set_opaque_sprite_state()
{
	clear_render_state();
	pipeline_state.static_state.state.write_mask = ~0u;
	set_dirty(COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
}

void CommandBuffer::end_threaded_recording()
{
	if (is_ended)
		return;

	is_ended = true;

	// We must end a command buffer on the same thread index we started it on.
	VK_ASSERT(get_current_thread_index() == draw_state.thread_index);

	if (table.vkEndCommandBuffer(cmd) != VK_SUCCESS)
		LOGE("Failed to end command buffer.\n");
}

void CommandBuffer::end()
{
	// When called, we're holding a device submission lock.
	end_threaded_recording();

	if (ubo_block.is_mapped())
		device->request_uniform_block_nolock(ubo_block, 0);
	if (staging_block.is_mapped())
		device->request_staging_block_nolock(staging_block, 0);
}

/* Labels and regions are recorded only for a tool that reads them
 * (Device::consumes_debug_markers): with none attached each is a driver
 * call on the draw path that nothing ever sees. */
void CommandBuffer::insert_label(const char *name, const float *color)
{
	if (device->consumes_debug_markers() && vkCmdInsertDebugUtilsLabelEXT)
		granite_cmd_label(vkCmdInsertDebugUtilsLabelEXT, cmd, name, color);
}

void CommandBuffer::begin_region(const char *name, const float *color)
{
	if (device->consumes_debug_markers() && vkCmdBeginDebugUtilsLabelEXT)
		granite_cmd_label(vkCmdBeginDebugUtilsLabelEXT, cmd, name, color);
}

void CommandBuffer::end_region()
{
	if (device->consumes_debug_markers() && vkCmdEndDebugUtilsLabelEXT)
		vkCmdEndDebugUtilsLabelEXT(cmd);
}

void CommandBufferDeleter::operator()(Vulkan::CommandBuffer *cmd)
{
	cmd->device->handle_pool.command_buffers.free(cmd);
}
}
