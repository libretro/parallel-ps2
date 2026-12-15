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

#ifndef GRANITE_DRAW_STATE_H
#define GRANITE_DRAW_STATE_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

#include "descriptor_binder.h"
#include "program_pipelines.h"

/* What a command buffer flushes before a draw or a dispatch
 * (draw_state.c): the pipeline for the state set, the descriptor sets,
 * the push constants and the dynamic state, each only when it changed. */

/* What changed since the last flush. */
enum
{
	GRANITE_DIRTY_STATIC_STATE_BIT = 1 << 0,
	GRANITE_DIRTY_PIPELINE_BIT = 1 << 1,
	GRANITE_DIRTY_VIEWPORT_BIT = 1 << 2,
	GRANITE_DIRTY_SCISSOR_BIT = 1 << 3,
	GRANITE_DIRTY_PUSH_CONSTANTS_BIT = 1 << 4,
	GRANITE_DIRTY_BLEND_CONSTANTS_BIT = 1 << 5,
	GRANITE_DIRTY_DYNAMIC_BITS = GRANITE_DIRTY_VIEWPORT_BIT | GRANITE_DIRTY_SCISSOR_BIT |
	                             GRANITE_DIRTY_BLEND_CONSTANTS_BIT
};

/* The pipeline for the state set, into state->pipeline (VK_NULL_HANDLE
 * for none): found, taken from those built ahead, or built (@synchronous,
 * else only if it needs no compile). 0 when there is none. */
typedef int (*granite_draw_resolve_fn)(void *ctx, int synchronous);

typedef struct granite_draw_state
{
	uint32_t dirty;
	granite_pipeline pipeline;
	VkPipelineLayout layout;
	/* the layout's, as set with it */
	const granite_binder_layout *binder_layout;
	VkPushConstantRange push_range;
	VkViewport viewport;
	VkRect2D scissor;
	float blend_constants[4];

	/* the command buffer's, for its life */
	const struct VulkanDeviceTable *table;
	VkCommandBuffer cmd;
	VkDevice device;
	granite_descriptor_binder *binder;
	unsigned thread_index;
	granite_draw_resolve_fn resolve;
	void *resolve_ctx;
} granite_draw_state;

#ifdef __cplusplus
extern "C" {
#endif

/* A scissor within what Vulkan takes: offsets not negative, the far edges
 * within 2^31 - 1. */
void granite_rect2d_clip(VkRect2D *rect);

/* The pipeline bound, and the dynamic state it takes as static marked to
 * set again after it. */
void granite_draw_bind_pipeline(granite_draw_state *state, VkPipelineBindPoint bind_point);

/* Everything set flushed for a draw (graphics) or a dispatch: the
 * pipeline (resolved again when the state or program changed, bound when
 * it differs), the descriptor sets, the push constants and, for a draw,
 * the viewport, the scissor and the blend constants. The pipeline,
 * VK_NULL_HANDLE when there is none to draw with. */
VkPipeline granite_draw_flush(granite_draw_state *state, VkPipelineBindPoint bind_point, int synchronous,
	unsigned frame_index);

#ifdef __cplusplus
}
#endif

#endif
