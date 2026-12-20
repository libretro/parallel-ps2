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

#pragma once


#include "buffer.hpp"
#include "buffer_pool.hpp"
#include "vulkan_headers.h"
#include "image.hpp"
#include "render_pass.hpp"
#include "shader.hpp"
#include "vulkan_common.hpp"
#include "cmdbuf.h"
#include "command_record.h"
#include "descriptor_set.hpp"
#include <string.h>

namespace Vulkan
{
/* What a pipeline is built from (pipeline_compile.h). */
typedef granite_pipeline_compile DeferredPipelineCompile;

class CommandBuffer;
struct CommandBufferDeleter
{
	void operator()(CommandBuffer *cmd);
};

class Device;

/* A command buffer: its recording state and every command it records
 * are C (cmdbuf.c); this holds the handle, the device and the
 * blocks constant data and scratch memory come from. */
class CommandBuffer : public Util::IntrusivePtrEnabled<CommandBuffer, CommandBufferDeleter, HandleCounter>
{
public:
	friend struct CommandBufferDeleter;
	enum class Type
	{
		Generic = QUEUE_INDEX_GRAPHICS,
		AsyncTransfer = QUEUE_INDEX_TRANSFER,
		Count
	};

	~CommandBuffer();
	VkCommandBuffer get_command_buffer() const
	{
		return state.cmd;
	}

	void begin_region(const char *name, const float *color = nullptr)
	{
		granite_cmdbuf_begin_region(&state, name, color);
	}
	void insert_label(const char *name, const float *color = nullptr)
	{
		granite_cmdbuf_insert_label(&state, name, color);
	}
	void end_region()
	{
		granite_cmdbuf_end_region(&state);
	}

	Device &get_device()
	{
		return *device;
	}

	/* the recording state, for the C that records into it (cmdbuf.h) */
	granite_cmdbuf *get_state()
	{
		return &state;
	}

	void set_thread_index(unsigned index_)
	{
		state.draw_state.thread_index = index_;
	}

	void fill_buffer(const Buffer &dst, uint32_t value)
	{
		fill_buffer(dst, value, 0, VK_WHOLE_SIZE);
	}
	void fill_buffer(const Buffer &dst, uint32_t value, VkDeviceSize offset, VkDeviceSize size)
	{
		granite_cmd_fill_buffer(state.table, state.cmd, dst.state.buffer, offset, size, value);
	}
	void copy_buffer(const Buffer &dst, VkDeviceSize dst_offset, const Buffer &src, VkDeviceSize src_offset,
	                 VkDeviceSize size)
	{
		granite_cmd_copy_buffer(state.table, state.cmd, dst.state.buffer, dst_offset, src.state.buffer, src_offset,
		                        size);
	}
	void copy_buffer(const Buffer &dst, const Buffer &src)
	{
		VK_ASSERT(dst.state.info.size == src.state.info.size);
		copy_buffer(dst, 0, src, 0, dst.state.info.size);
	}
	void copy_image(const Image &dst, const Image &src, const VkOffset3D &dst_offset, const VkOffset3D &src_offset,
	                const VkExtent3D &extent, const VkImageSubresourceLayers &dst_subresource,
	                const VkImageSubresourceLayers &src_subresource)
	{
		granite_cmd_copy_image(state.table, state.cmd, dst.state.image, src.state.image, &dst_offset, &src_offset,
		                       &extent, &dst_subresource, &src_subresource);
	}
	void copy_buffer_to_image(const Image &image, const Buffer &buffer, unsigned num_blits,
	                          const VkBufferImageCopy *blits)
	{
		state.table->vkCmdCopyBufferToImage(state.cmd, buffer.state.buffer, image.state.image,
		                                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_blits, blits);
	}

	// Simplified global memory barrier.
	void barrier(VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage,
	             VkAccessFlags2 dst_access)
	{
		VK_ASSERT(!state.framebuffer);
		granite_cmdbuf_barrier(&state, src_stage, src_access, dst_stage, dst_access);
	}
	// Full expressive barrier.
	void barrier(const VkDependencyInfo &dep)
	{
		VK_ASSERT(!state.framebuffer);
		granite_cmdbuf_barrier_dep(&state, &dep);
	}
	void image_barrier(const Image &image, VkImageLayout old_layout, VkImageLayout new_layout,
	                   VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage,
	                   VkAccessFlags2 dst_access)
	{
		VK_ASSERT(!state.framebuffer);
		granite_cmdbuf_image_barrier(&state, image.state.image, image.state.info.levels,
		                             image.state.info.layers, old_layout, new_layout, src_stage, src_access,
		                             dst_stage, dst_access);
	}

	void begin_render_pass(const RenderPassInfo &info);
	void end_render_pass()
	{
		VK_ASSERT(state.framebuffer && state.actual_render_pass && state.pipeline_state.compatible_render_pass);
		granite_cmdbuf_end_render_pass(&state);
	}

	void set_program(Program *program)
	{
		granite_cmdbuf_set_program(&state, program);
	}

	void set_buffer_view(unsigned set, unsigned binding, const granite_buffer_view &view)
	{
		VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS && binding < VULKAN_NUM_BINDINGS && view.view != VK_NULL_HANDLE);
		/* a uniform texel buffer's cookie: the view's, plus one */
		granite_cmdbuf_set_buffer_view(&state, set, binding, view.view, view.cookie + 1);
	}
	void set_texture(unsigned set, unsigned binding, const Image &image)
	{
		VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS && binding < VULKAN_NUM_BINDINGS);
		VK_ASSERT(image.state.info.usage & VK_IMAGE_USAGE_SAMPLED_BIT);
		granite_cmdbuf_set_image(&state, set, binding, image.views.view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
		                         image.cookie);
	}
	void set_texture(unsigned set, unsigned binding, const Image &image, granite_stock_sampler sampler)
	{
		set_sampler(set, binding, sampler);
		set_texture(set, binding, image);
	}
	/* (a level's own view: its cookie the image's, marked per level) */
	void set_storage_texture_level(unsigned set, unsigned binding, const Image &image, unsigned level)
	{
		VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS && binding < VULKAN_NUM_BINDINGS);
		VK_ASSERT(image.state.info.usage & VK_IMAGE_USAGE_STORAGE_BIT);
		granite_cmdbuf_set_image(&state, set, binding, granite_image_mip_view(&image, level), VK_IMAGE_LAYOUT_GENERAL,
		                         image.cookie | (1u << 4) | level);
	}
	void set_sampler(unsigned set, unsigned binding, granite_stock_sampler sampler)
	{
		VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS && binding < VULKAN_NUM_BINDINGS);
		granite_cmdbuf_set_sampler(&state, set, binding, unsigned(sampler));
	}
	void set_uniform_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset,
	                        VkDeviceSize range)
	{
		VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS && binding < VULKAN_NUM_BINDINGS);
		VK_ASSERT(buffer.state.info.usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
		granite_cmdbuf_set_buffer(&state, set, binding, buffer.state.buffer, buffer.cookie, offset, range);
	}
	void set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer)
	{
		set_storage_buffer(set, binding, buffer, 0, buffer.state.info.size);
	}
	void set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset,
	                        VkDeviceSize range)
	{
		VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS && binding < VULKAN_NUM_BINDINGS);
		VK_ASSERT(buffer.state.info.usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
		granite_cmdbuf_set_buffer(&state, set, binding, buffer.state.buffer, buffer.cookie, offset, range);
	}

	void set_bindless(unsigned set, const BindlessDescriptorSet &handle)
	{
		VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS && handle.valid);
		granite_cmdbuf_set_bindless(&state, set, handle.handle.set);
	}

	void push_constants(const void *data, VkDeviceSize offset, VkDeviceSize range)
	{
		VK_ASSERT(offset + range <= VULKAN_PUSH_CONSTANT_SIZE);
		granite_cmdbuf_push_constants(&state, data, offset, range);
	}

	void *allocate_constant_data(unsigned set, unsigned binding, VkDeviceSize size)
	{
		return granite_cmdbuf_allocate_constant_data(&state, set, binding, size);
	}
	// The same, with where it went: another command buffer of this frame,
	// submitted after this one, can bind the range as it is instead of
	// copying the data into its own (this one's end flushes it).
	granite_constant_range allocate_constant_range(unsigned set, unsigned binding, VkDeviceSize size)
	{
		granite_constant_range range;
		granite_cmdbuf_allocate_constant_range(&state, set, binding, size, &range);
		return range;
	}

	template <typename T>
	T *allocate_typed_constant_data(unsigned set, unsigned binding, unsigned count)
	{
		return static_cast<T *>(allocate_constant_data(set, binding, count * sizeof(T)));
	}

	void *update_buffer(const Buffer &buffer, VkDeviceSize offset, VkDeviceSize size)
	{
		return granite_cmdbuf_update_buffer(&state, &buffer, offset, size);
	}
	/* (the staging block's buffer, a reference of the caller's own) */
	BufferBlockAllocation request_scratch_buffer_memory(VkDeviceSize size);

	void set_viewport(const VkViewport &viewport)
	{
		VK_ASSERT(state.framebuffer);
		granite_cmdbuf_set_viewport(&state, &viewport);
	}
	void set_scissor(const VkRect2D &rect)
	{
		VK_ASSERT(state.framebuffer && rect.offset.x >= 0 && rect.offset.y >= 0);
		granite_cmdbuf_set_scissor(&state, &rect);
	}

	void draw(uint32_t vertex_count, uint32_t instance_count = 1, uint32_t first_vertex = 0,
	          uint32_t first_instance = 0)
	{
		VK_ASSERT(!state.is_compute);
		granite_cmdbuf_draw(&state, vertex_count, instance_count, first_vertex, first_instance);
	}
	void dispatch(uint32_t groups_x, uint32_t groups_y, uint32_t groups_z)
	{
		VK_ASSERT(state.is_compute);
		granite_cmdbuf_dispatch(&state, groups_x, groups_y, groups_z);
	}
	void dispatch_indirect(const Buffer &buffer, VkDeviceSize offset)
	{
		VK_ASSERT(state.is_compute);
		granite_cmdbuf_dispatch_indirect(&state, buffer.state.buffer, offset);
	}
	void set_opaque_sprite_state()
	{
		granite_cmdbuf_set_opaque_sprite_state(&state);
	}

	/* The pipeline state setters (cmdbuf.h, inline). */
	void set_blend_enable(bool blend_enable)
	{
		granite_cmdbuf_set_blend_enable(&state, blend_enable);
	}
	void set_blend_factors(VkBlendFactor src_color_blend, VkBlendFactor src_alpha_blend,
	                       VkBlendFactor dst_color_blend, VkBlendFactor dst_alpha_blend)
	{
		granite_cmdbuf_set_blend_factors(&state, src_color_blend, src_alpha_blend, dst_color_blend, dst_alpha_blend);
	}
	void set_blend_op(VkBlendOp color_blend_op, VkBlendOp alpha_blend_op)
	{
		granite_cmdbuf_set_blend_op(&state, color_blend_op, alpha_blend_op);
	}
	void set_blend_op(VkBlendOp blend_op)
	{
		set_blend_op(blend_op, blend_op);
	}
	void set_specialization_constant_mask(uint32_t spec_constant_mask)
	{
		VK_ASSERT((spec_constant_mask & ~((1u << VULKAN_NUM_USER_SPEC_CONSTANTS) - 1u)) == 0u);
		granite_cmdbuf_set_spec_constant_mask(&state, spec_constant_mask);
	}
	template <typename T>
	void set_specialization_constant(unsigned index, const T &value)
	{
		static_assert(sizeof(value) == sizeof(uint32_t), "Spec constant data must be 32-bit.");
		VK_ASSERT(index < VULKAN_NUM_USER_SPEC_CONSTANTS);
		uint32_t bits;
		memcpy(&bits, &value, sizeof(bits));
		granite_cmdbuf_set_spec_constant(&state, index, bits);
	}
	void set_specialization_constant(unsigned index, bool value)
	{
		set_specialization_constant(index, uint32_t(value));
	}
	uint32_t get_specialization_constant(unsigned index) const
	{
		VK_ASSERT(index < VULKAN_NUM_USER_SPEC_CONSTANTS);
		return state.pipeline_state.potential_static_state.spec_constants[index];
	}
	Program *get_program() const
	{
		return state.pipeline_state.program;
	}
	uint32_t get_specialization_constant_mask() const
	{
		return state.pipeline_state.potential_static_state.spec_constant_mask;
	}
	void enable_subgroup_size_control(bool subgroup_control_size)
	{
		granite_cmdbuf_enable_subgroup_size_control(&state, subgroup_control_size);
	}
	void set_subgroup_size_log2(bool subgroup_full_group, uint8_t subgroup_minimum_size_log2,
	                            uint8_t subgroup_maximum_size_log2)
	{
		VK_ASSERT(subgroup_minimum_size_log2 < 8 && subgroup_maximum_size_log2 < 8);
		granite_cmdbuf_set_subgroup_size_log2(&state, subgroup_full_group, subgroup_minimum_size_log2,
		                                      subgroup_maximum_size_log2);
	}
	void set_dynamic_blend_constants(const float blend_constants[4])
	{
		granite_cmdbuf_set_dynamic_blend_constants(&state, blend_constants);
	}

	Type get_command_buffer_type() const
	{
		return Type(state.type);
	}

	// Used when recording command buffers in a thread, and submitting them in a different thread.
	// Need to make sure that no further commands on the VkCommandBuffer happen.
	void end_threaded_recording()
	{
		granite_cmdbuf_end_recording(&state);
	}
	// End is called automatically by Device in submission. Should not be called by application.
	void end();

	void extract_pipeline_state(DeferredPipelineCompile &compile) const
	{
		granite_cmdbuf_extract_pipeline_state(&state, &compile);
	}
	/* The graphics state set so far as it would be drawn with in @pass,
	 * whether or not a render pass is begun. */
	void extract_graphics_pipeline_state(DeferredPipelineCompile &compile, const RenderPass &pass) const
	{
		granite_cmdbuf_extract_graphics_pipeline_state(&state, &compile, &pass);
	}

	enum class CompileMode
	{
		Sync = GRANITE_COMPILE_SYNC,
		FailOnCompileRequired = GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED,
		/* Built ahead, off the recording thread: returned to the caller
		 * and held by nothing, for Device::hand_over_pipeline. */
		AsyncThread = GRANITE_COMPILE_ASYNC_THREAD
	};
	static Pipeline build_graphics_pipeline(Device *device, const DeferredPipelineCompile &compile, CompileMode mode);
	static Pipeline build_compute_pipeline(Device *device, const DeferredPipelineCompile &compile, CompileMode mode);

private:
	friend class Util::ThreadSafeObjectPool<CommandBuffer>;
	CommandBuffer(Device *device, VkCommandBuffer cmd, VkPipelineCache cache, Type type);

	Device *device;
	granite_cmdbuf state; /* (cmdbuf.h) */

};

using CommandBufferHandle = Util::IntrusivePtr<CommandBuffer>;
}
