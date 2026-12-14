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

#ifndef GRANITE_PIPELINE_BUILD_H
#define GRANITE_PIPELINE_BUILD_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif
#include "pipeline_hash.h"

/* What a compute or graphics pipeline is created from (pipeline_build.c):
 * the create info and every structure it points to, filled in place from
 * a command buffer's pipeline state, ready for vkCreate*Pipelines. A
 * description points into itself, so it is filled where it is used and
 * never copied. */

/* shader stages a program has: vertex 0, fragment 4 (tessellation and
 * geometry skipped to keep Vulkan's order), compute 5 */
#define GRANITE_NUM_SHADER_STAGES 6
#define GRANITE_NUM_COLOR_ATTACHMENTS 8

/* the command buffer's dynamic state bits a graphics pipeline leaves
 * dynamic (COMMAND_BUFFER_DIRTY_*_BIT) */
#define GRANITE_DYNAMIC_VIEWPORT_BIT (1u << 2)
#define GRANITE_DYNAMIC_SCISSOR_BIT (1u << 3)
#define GRANITE_DYNAMIC_BLEND_CONSTANTS_BIT (1u << 5)

/* the device's subgroup sizes and what it can require of them */
typedef struct granite_subgroup_caps
{
	uint32_t size_control;   /* subgroupSizeControl */
	uint32_t full_subgroups; /* computeFullSubgroups */
	uint32_t subgroup_size;  /* subgroupSize: the one size without control */
	uint32_t min_size;       /* minSubgroupSize */
	uint32_t max_size;       /* maxSubgroupSize */
	uint32_t required_stages; /* requiredSubgroupSizeStages */
} granite_subgroup_caps;

typedef struct granite_compute_pipeline_desc
{
	VkComputePipelineCreateInfo info;
	VkSpecializationInfo spec;
	VkSpecializationMapEntry spec_entries[GRANITE_NUM_USER_SPEC_CONSTANTS];
	uint32_t spec_data[GRANITE_NUM_USER_SPEC_CONSTANTS];
	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup;
} granite_compute_pipeline_desc;

/* A graphics pipeline's inputs. The blend fields are VkBlendFactor and
 * VkBlendOp values; write_mask holds 4 bits per colour attachment.
 * spec_mask is the state's specialisation constants, ANDed with each
 * stage's own mask in stage_spec_masks. A stage with no module is not in
 * the pipeline. */
typedef struct granite_graphics_pipeline_state
{
	VkPipelineLayout layout;
	VkRenderPass render_pass;
	uint32_t num_color_attachments;
	uint32_t sample_count;
	uint32_t render_target_mask;
	VkShaderModule modules[GRANITE_NUM_SHADER_STAGES];
	uint32_t stage_spec_masks[GRANITE_NUM_SHADER_STAGES];
	uint32_t spec_mask;
	const uint32_t *spec_constants;
	uint32_t write_mask;
	uint32_t blend_enable;
	uint32_t dynamic_blend_constants;
	uint32_t src_color_blend, dst_color_blend, color_blend_op;
	uint32_t src_alpha_blend, dst_alpha_blend, alpha_blend_op;
	const float *blend_constants;
	uint32_t fail_on_compile_required;
} granite_graphics_pipeline_state;

typedef struct granite_graphics_pipeline_desc
{
	VkGraphicsPipelineCreateInfo info;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineDynamicStateCreateInfo dynamic;
	VkDynamicState dynamic_states[3];
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineColorBlendAttachmentState blend_attachments[GRANITE_NUM_COLOR_ATTACHMENTS];
	VkPipelineDepthStencilStateCreateInfo depth_stencil;
	VkPipelineVertexInputStateCreateInfo vertex_input;
	VkPipelineInputAssemblyStateCreateInfo input_assembly;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineShaderStageCreateInfo stages[GRANITE_NUM_SHADER_STAGES];
	VkSpecializationInfo spec[GRANITE_NUM_SHADER_STAGES];
	VkSpecializationMapEntry spec_entries[GRANITE_NUM_SHADER_STAGES][GRANITE_NUM_USER_SPEC_CONSTANTS];
	uint32_t spec_data[GRANITE_NUM_SHADER_STAGES][GRANITE_NUM_USER_SPEC_CONSTANTS];
	/* the dynamic state bits the pipeline leaves to the command buffer */
	uint32_t dynamic_mask;
} granite_graphics_pipeline_desc;

#ifdef __cplusplus
extern "C" {
#endif

/* Whether a shader of @stage can run with subgroups of 2^min_log2 to
 * 2^max_log2 (0 and 0: any size), in full subgroups if @full_group. */
int granite_subgroup_size_supported(const granite_subgroup_caps *caps, int full_group, unsigned min_log2,
	unsigned max_log2, VkShaderStageFlagBits stage);

/* Asks @stage_info for that subgroup size: the flags, or a required size
 * chained in front of its pNext through @required. 0 if the device
 * cannot. */
int granite_subgroup_size_control(const granite_subgroup_caps *caps, VkPipelineShaderStageCreateInfo *stage_info,
	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *required, VkShaderStageFlagBits stage, int full_group,
	unsigned min_log2, unsigned max_log2);

/* The specialisation constants in @mask, lowest first, with their values
 * from @constants; @entries and @data hold them. Returns how many. */
uint32_t granite_specialization_fill(VkSpecializationInfo *info, VkSpecializationMapEntry *entries, uint32_t *data,
	uint32_t mask, const uint32_t *constants);

/* A compute pipeline of @module in @layout. @caps is read only when
 * @subgroup_control; returns 0 if the device cannot run the subgroup
 * size asked for. */
int granite_compute_pipeline_desc_init(granite_compute_pipeline_desc *desc, VkPipelineLayout layout,
	VkShaderModule module, uint32_t spec_mask, const uint32_t *spec_constants, const granite_subgroup_caps *caps,
	int subgroup_control, int full_group, unsigned min_log2, unsigned max_log2, int fail_on_compile_required);

void granite_graphics_pipeline_desc_init(granite_graphics_pipeline_desc *desc,
	const granite_graphics_pipeline_state *state);

#ifdef __cplusplus
}
#endif

#endif
