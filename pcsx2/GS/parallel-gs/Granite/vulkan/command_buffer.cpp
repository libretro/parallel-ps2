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

#define NOMINMAX
#include "command_buffer.hpp"
#include "device.hpp"

static_assert(GRANITE_NUM_BINDINGS == Vulkan::VULKAN_NUM_BINDINGS &&
              GRANITE_PUSH_CONSTANT_SIZE == Vulkan::VULKAN_PUSH_CONSTANT_SIZE &&
              GRANITE_NUM_DESCRIPTOR_SETS == Vulkan::VULKAN_NUM_DESCRIPTOR_SETS,
              "descriptor_binder.h's limits are Granite's");
static_assert(GRANITE_NUM_SHADER_STAGES == GRANITE_NUM_SHADER_STAGES_ALL &&
              GRANITE_NUM_ATTACHMENTS == Vulkan::VULKAN_NUM_ATTACHMENTS &&
              GRANITE_NUM_USER_SPEC_CONSTANTS == Vulkan::VULKAN_NUM_USER_SPEC_CONSTANTS,
              "pipeline_build.h's limits are Granite's");
static_assert(sizeof(granite_static_state) == 3 * sizeof(uint32_t),
              "the static state is three words, hashed and recorded as they are");

namespace Vulkan
{
CommandBuffer::CommandBuffer(Device *device_, VkCommandBuffer cmd_, VkPipelineCache cache, Type type_)
    : device(device_)
{
	/* (the device's subgroup size range: pipeline creation depends on
	 * it implicitly, so it is in the key) */
	const auto &features = device->get_device_features();
	granite_cmdbuf_init(&state, &device->get_device_table(), device->get_device(), cmd_, int(type_), cache,
	                    (features.vk13_props.minSubgroupSize << 0) | (features.vk13_props.maxSubgroupSize << 8),
	                    &device->get_pipeline_builder(), &device->get_cmdbuf_hooks(), device->get_stock_samplers(),
	                    &device->frame_context_index, device->consumes_debug_markers());
	state.owner = this;
}

CommandBuffer::~CommandBuffer()
{
	VK_ASSERT(!ubo_block.is_mapped());
	VK_ASSERT(!staging_block.is_mapped());
}

void CommandBuffer::begin_render_pass(const RenderPassInfo &info)
{
	VK_ASSERT(!state.framebuffer && !state.pipeline_state.compatible_render_pass && !state.actual_render_pass);
	/* One colour attachment, whose view is its framebuffer */
	VK_ASSERT(info.num_color_attachments == 1 && info.color_attachments[0]->framebuffer);
	const Image &target = *info.color_attachments[0];
	granite_cmdbuf_begin_render_pass(&state, target.framebuffer, target.compatible_render_pass,
	                                 device->request_render_pass(info, false), granite_image_width(&target, 0),
	                                 granite_image_height(&target, 0), info.num_color_attachments, info.clear_attachments,
	                                 info.clear_color);
}

Pipeline CommandBuffer::build_compute_pipeline(Device *device, const DeferredPipelineCompile &compile,
                                               CompileMode mode)
{
	return granite_pipeline_compile_build_compute(&device->get_pipeline_builder(), &compile, int(mode));
}

Pipeline CommandBuffer::build_graphics_pipeline(Device *device, const DeferredPipelineCompile &compile,
                                                CompileMode mode)
{
	return granite_pipeline_compile_build_graphics(&device->get_pipeline_builder(), &compile, int(mode));
}

BufferBlockAllocation CommandBuffer::allocate_constant_range(unsigned set, unsigned binding, VkDeviceSize size)
{
	VK_ASSERT(size <= VULKAN_MAX_UBO_SIZE);
	auto data = ubo_block.allocate(size);
	if (!data.host)
	{
		device->request_uniform_block(ubo_block, size);
		data = ubo_block.allocate(size);
	}
	set_uniform_buffer(set, binding, *data.buffer, data.offset, data.padded_size);
	return data;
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

void CommandBuffer::end()
{
	// When called, we're holding a device submission lock.
	granite_cmdbuf_end_recording(&state);

	if (ubo_block.is_mapped())
		device->request_uniform_block_nolock(ubo_block, 0);
	if (staging_block.is_mapped())
		device->request_staging_block_nolock(staging_block, 0);
}

void CommandBufferDeleter::operator()(Vulkan::CommandBuffer *cmd)
{
	cmd->device->handle_pool.command_buffers.free(cmd);
}
}
