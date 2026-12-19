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


#ifndef GRANITE_PIPELINE_COMPILE_H
#define GRANITE_PIPELINE_COMPILE_H

#include "vulkan_headers.h"
#include "granite_limits.h"
#include "object_cache.h"
#include "pipeline_build.h"

#define GRANITE_BLEND_FACTOR_BITS 5
#define GRANITE_BLEND_OP_BITS 3

/* A pipeline's static state. Every pass draws a triangle strip, culling
 * nothing, into colour alone: blend, write mask and subgroup control are
 * all a pipeline varies by. Hashed and recorded on disk as its words. */
typedef union granite_static_state
{
	struct
	{
		/* word 0, tightly packed */
		unsigned int blend_enable : 1;
		unsigned int src_color_blend : GRANITE_BLEND_FACTOR_BITS;
		unsigned int dst_color_blend : GRANITE_BLEND_FACTOR_BITS;
		unsigned int color_blend_op : GRANITE_BLEND_OP_BITS;
		unsigned int src_alpha_blend : GRANITE_BLEND_FACTOR_BITS;
		unsigned int dst_alpha_blend : GRANITE_BLEND_FACTOR_BITS;
		unsigned int alpha_blend_op : GRANITE_BLEND_OP_BITS;
		/* blend constants are dynamic state, not part of the pipeline */
		unsigned int dynamic_blend_constants : 1;
		unsigned int subgroup_control_size : 1;
		unsigned int subgroup_full_group : 1;
		unsigned int padding0 : 2;

		/* word 1, tightly packed */
		unsigned int subgroup_minimum_size_log2 : 3;
		unsigned int subgroup_maximum_size_log2 : 3;
		unsigned int padding1 : 26;

		/* word 2 */
		uint32_t write_mask;
	} state;
	uint32_t words[3];
} granite_static_state;

/* The state a pipeline is keyed by only where its shaders read it. */
typedef struct granite_potential_state
{
	float blend_constants[4];
	uint32_t spec_constants[GRANITE_NUM_USER_SPEC_CONSTANTS];
	uint8_t spec_constant_mask;
} granite_potential_state;

/* What a pipeline is built from: the state set on a command buffer (or a
 * record of it on disk) and its key. */
typedef struct granite_pipeline_compile
{
	granite_program *program;
	const granite_layout *layout;
	const granite_cached_render_pass *compatible_render_pass;
	granite_static_state static_state;
	granite_potential_state potential_static_state;
	uint64_t hash;
	VkPipelineCache cache;
	uint32_t subgroup_size_tag;
} granite_pipeline_compile;

/* How a pipeline is built */
#define GRANITE_COMPILE_SYNC 0
#define GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED 1 /* only from the cache; none if it would compile */
#define GRANITE_COMPILE_ASYNC_THREAD 2             /* built ahead: returned, held by nothing */

/* What building needs of the device. */
typedef struct granite_pipeline_builder
{
	const struct VulkanDeviceTable *table;
	VkDevice device;
	granite_subgroup_caps caps;
	int can_fail_on_compile; /* (granite_pipeline_can_fail_on_compile) */
} granite_pipeline_builder;

#ifdef __cplusplus
extern "C" {
#endif

/* @compile's key (pipeline_hash.c), into its hash. */
void granite_pipeline_compile_hash_compute(granite_pipeline_compile *compile);
void granite_pipeline_compile_hash_graphics(granite_pipeline_compile *compile);

/* @compile's pipeline built (@mode: GRANITE_COMPILE_*). Unless built
 * ahead, it goes into its program's table, which gives back the one there
 * when another thread put it in first. None when it cannot be built. */
granite_pipeline granite_pipeline_compile_build_compute(const granite_pipeline_builder *builder,
	const granite_pipeline_compile *compile, int mode);
granite_pipeline granite_pipeline_compile_build_graphics(const granite_pipeline_builder *builder,
	const granite_pipeline_compile *compile, int mode);

#ifdef __cplusplus
}
#endif

#endif
