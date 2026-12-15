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

/* What a command buffer flushes before a draw or a dispatch
 * (draw_state.h). */

#include "draw_state.h"

static uint32_t granite_take_dirty(granite_draw_state *state, uint32_t flags)
{
	const uint32_t mask = state->dirty & flags;
	state->dirty &= ~flags;
	return mask;
}

void granite_rect2d_clip(VkRect2D *rect)
{
	if (rect->offset.x < 0)
	{
		rect->extent.width += rect->offset.x;
		rect->offset.x = 0;
	}
	if (rect->offset.y < 0)
	{
		rect->extent.height += rect->offset.y;
		rect->offset.y = 0;
	}
	if (rect->extent.width > 0x7fffffffu - (uint32_t)rect->offset.x)
		rect->extent.width = 0x7fffffffu - (uint32_t)rect->offset.x;
	if (rect->extent.height > 0x7fffffffu - (uint32_t)rect->offset.y)
		rect->extent.height = 0x7fffffffu - (uint32_t)rect->offset.y;
}

void granite_draw_bind_pipeline(granite_draw_state *state, VkPipelineBindPoint bind_point)
{
	state->table->vkCmdBindPipeline(state->cmd, bind_point, state->pipeline.pipeline);
	/* (dynamic state the pipeline has as static is clobbered by it; only
	 * that is set again) */
	state->dirty |= ~state->pipeline.dynamic_mask & GRANITE_DIRTY_DYNAMIC_BITS;
}

VkPipeline granite_draw_flush(granite_draw_state *state, VkPipelineBindPoint bind_point, int synchronous,
	unsigned frame_index)
{
	const struct VulkanDeviceTable *table = state->table;
	VkCommandBuffer cmd = state->cmd;

	if (state->pipeline.pipeline == VK_NULL_HANDLE)
		state->dirty |= GRANITE_DIRTY_PIPELINE_BIT;

	if (granite_take_dirty(state, GRANITE_DIRTY_STATIC_STATE_BIT | GRANITE_DIRTY_PIPELINE_BIT))
	{
		const VkPipeline old = state->pipeline.pipeline;
		if (!state->resolve(state->resolve_ctx, synchronous))
			return VK_NULL_HANDLE;
		if (old != state->pipeline.pipeline)
			granite_draw_bind_pipeline(state, bind_point);
	}

	if (state->pipeline.pipeline == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;

	granite_binder_flush(state->binder, state->binder_layout, table, state->device, cmd, bind_point,
		state->thread_index, frame_index);

	if (granite_take_dirty(state, GRANITE_DIRTY_PUSH_CONSTANTS_BIT) && state->push_range.stageFlags)
		table->vkCmdPushConstants(cmd, state->layout, state->push_range.stageFlags, 0, state->push_range.size,
			state->binder->push_constant_data);

	if (bind_point != VK_PIPELINE_BIND_POINT_GRAPHICS)
		return state->pipeline.pipeline;

	if (granite_take_dirty(state, GRANITE_DIRTY_VIEWPORT_BIT))
		table->vkCmdSetViewport(cmd, 0, 1, &state->viewport);

	if (granite_take_dirty(state, GRANITE_DIRTY_SCISSOR_BIT))
	{
		VkRect2D scissor = state->scissor;
		granite_rect2d_clip(&scissor);
		table->vkCmdSetScissor(cmd, 0, 1, &scissor);
	}

	/* (only a pipeline that takes the constants has the bit in its mask) */
	if (granite_take_dirty(state, state->pipeline.dynamic_mask & GRANITE_DIRTY_BLEND_CONSTANTS_BIT))
		table->vkCmdSetBlendConstants(cmd, state->blend_constants);

	return state->pipeline.pipeline;
}
