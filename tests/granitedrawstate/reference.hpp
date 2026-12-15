// The command buffer's flush before a draw or a dispatch, as it was before
// draw_state.c (vulkan/command_buffer.cpp, cut from git): rect2d_clip,
// flush_dynamic_render_state, bind_pipeline, flush_compute_state and
// flush_render_state, around the members they read. The pipeline lookup
// and the descriptor flush are the test's (resolve, flush_descriptor_sets).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include "draw_state.h"

namespace Old
{
#define VK_ASSERT(x) ((void)0)
enum
{
	COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT = 1 << 0,
	COMMAND_BUFFER_DIRTY_PIPELINE_BIT = 1 << 1,
	COMMAND_BUFFER_DIRTY_VIEWPORT_BIT = 1 << 2,
	COMMAND_BUFFER_DIRTY_SCISSOR_BIT = 1 << 3,
	COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT = 1 << 4,
	COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT = 1 << 5,
	COMMAND_BUFFER_DYNAMIC_BITS = COMMAND_BUFFER_DIRTY_VIEWPORT_BIT | COMMAND_BUFFER_DIRTY_SCISSOR_BIT |
	                              COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT
};
static inline uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

struct OldCommandBuffer
{
	const VulkanDeviceTable &table;
	VkCommandBuffer cmd;
	explicit OldCommandBuffer(const VulkanDeviceTable &t, VkCommandBuffer c) : table(t), cmd(c) {}

	granite_pipeline current_pipeline = {};
	VkPipelineLayout current_pipeline_layout = VK_NULL_HANDLE;
	VkViewport viewport = {};
	VkRect2D scissor = {};
	uint32_t dirty = ~0u;
	struct { float blend_constants[4] = {}; } dynamic_state;
	struct { uint8_t push_constant_data[GRANITE_PUSH_CONSTANT_SIZE]; } binder = {};
	VkPushConstantRange push_range = {};
	bool has_program = false;
	std::function<bool(bool)> resolve;
	std::function<void()> flush_descriptor_sets;

	void set_dirty(uint32_t flags) { dirty |= flags; }
	uint32_t get_and_clear(uint32_t flags)
	{
		auto mask = dirty & flags;
		dirty &= ~flags;
		return mask;
	}

	void flush_dynamic_render_state();
	void bind_pipeline(VkPipelineBindPoint bind_point, VkPipeline pipeline, uint32_t active_dynamic_state);
	VkPipeline flush_compute_state(bool synchronous);
	VkPipeline flush_render_state(bool synchronous);
};

static inline void rect2d_clip(VkRect2D &rect)
{
	if (rect.offset.x < 0)
	{
		rect.extent.width += rect.offset.x;
		rect.offset.x = 0;
	}

	if (rect.offset.y < 0)
	{
		rect.extent.height += rect.offset.y;
		rect.offset.y = 0;
	}

	rect.extent.width = min_u32(rect.extent.width, 0x7fffffffu - rect.offset.x);
	rect.extent.height = min_u32(rect.extent.height, 0x7fffffffu - rect.offset.y);
}

void OldCommandBuffer::flush_dynamic_render_state()
{
	if (get_and_clear(current_pipeline.dynamic_mask & COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT))
		table.vkCmdSetBlendConstants(cmd, dynamic_state.blend_constants);
}

void OldCommandBuffer::bind_pipeline(VkPipelineBindPoint bind_point, VkPipeline pipeline, uint32_t active_dynamic_state)
{
	table.vkCmdBindPipeline(cmd, bind_point, pipeline);

	// If some dynamic state is static in the pipeline it clobbers the dynamic state.
	// As a performance optimization don't clobber everything.
	uint32_t static_state_clobber = ~active_dynamic_state & COMMAND_BUFFER_DYNAMIC_BITS;
	set_dirty(static_state_clobber);
}

VkPipeline OldCommandBuffer::flush_compute_state(bool synchronous)
{
	if (!has_program)
		return VK_NULL_HANDLE;


	if (current_pipeline.pipeline == VK_NULL_HANDLE)
		set_dirty(COMMAND_BUFFER_DIRTY_PIPELINE_BIT);

	if (get_and_clear(COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT | COMMAND_BUFFER_DIRTY_PIPELINE_BIT))
	{
		VkPipeline old_pipe = current_pipeline.pipeline;
		if (!resolve(synchronous))
			return VK_NULL_HANDLE;

		if (old_pipe != current_pipeline.pipeline)
			bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, current_pipeline.pipeline, current_pipeline.dynamic_mask);
	}

	if (current_pipeline.pipeline == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;

	flush_descriptor_sets();

	if (get_and_clear(COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT))
	{
		auto &range = push_range;

		if (range.stageFlags != 0)
		{
			VK_ASSERT(range.offset == 0);
			table.vkCmdPushConstants(cmd, current_pipeline_layout, range.stageFlags,
									 0, range.size,
									 binder.push_constant_data);
		}
	}

	return current_pipeline.pipeline;
}

VkPipeline OldCommandBuffer::flush_render_state(bool synchronous)
{
	if (!has_program)
		return VK_NULL_HANDLE;


	if (current_pipeline.pipeline == VK_NULL_HANDLE)
		set_dirty(COMMAND_BUFFER_DIRTY_PIPELINE_BIT);

	// We've invalidated pipeline state, update the VkPipeline.
	if (get_and_clear(COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT | COMMAND_BUFFER_DIRTY_PIPELINE_BIT))
	{
		VkPipeline old_pipe = current_pipeline.pipeline;
		if (!resolve(synchronous))
			return VK_NULL_HANDLE;

		if (old_pipe != current_pipeline.pipeline)
			bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, current_pipeline.pipeline, current_pipeline.dynamic_mask);
	}

	if (current_pipeline.pipeline == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;

	flush_descriptor_sets();

	if (get_and_clear(COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT))
	{
		auto &range = push_range;

		if (range.stageFlags != 0)
		{
			VK_ASSERT(range.offset == 0);
			table.vkCmdPushConstants(cmd, current_pipeline_layout, range.stageFlags,
									 0, range.size,
									 binder.push_constant_data);
		}
	}

	if (get_and_clear(COMMAND_BUFFER_DIRTY_VIEWPORT_BIT))
	{
		table.vkCmdSetViewport(cmd, 0, 1, &viewport);
	}

	if (get_and_clear(COMMAND_BUFFER_DIRTY_SCISSOR_BIT))
	{
		auto tmp_scissor = scissor;
		rect2d_clip(tmp_scissor);
		table.vkCmdSetScissor(cmd, 0, 1, &tmp_scissor);
	}

	/* The bound pipeline's dynamic mask has the bit only when its state
	 * takes the constants. */
	if (dirty & current_pipeline.dynamic_mask & COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT)
		flush_dynamic_render_state();

	return current_pipeline.pipeline;
}
}
