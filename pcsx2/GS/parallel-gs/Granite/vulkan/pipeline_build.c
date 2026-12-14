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

/* Pipeline create infos (pipeline_build.h). */

#include <string.h>

#include "pipeline_build.h"

int granite_subgroup_size_supported(const granite_subgroup_caps *caps, int full_group, unsigned min_log2,
	unsigned max_log2, VkShaderStageFlagBits stage)
{
	uint32_t min_size, max_size;
	if (stage != VK_SHADER_STAGE_COMPUTE_BIT)
		return 0;

	/* Without subgroup size control a compute shader runs at the one size
	 * the device reports, in the full subgroups of a workgroup whose size
	 * is a multiple of it: that size is what the range must hold. */
	if (!caps->size_control)
		return (min_log2 == 0 && max_log2 == 0) ||
		       ((1u << min_log2) <= caps->subgroup_size && caps->subgroup_size <= (1u << max_log2));
	if (full_group && !caps->full_subgroups)
		return 0;

	/* any size, or a range holding all the device's: a varying size */
	if (min_log2 == 0 && max_log2 == 0)
		return 1;
	min_size = 1u << min_log2;
	max_size = 1u << max_log2;
	if (min_size <= caps->min_size && max_size >= caps->max_size)
		return 1;

	/* no size both allow */
	if (min_size > caps->max_size || max_size < caps->min_size)
		return 0;

	/* one size, which the stage must be able to require */
	return (caps->required_stages & (uint32_t)stage) != 0;
}

int granite_subgroup_size_control(const granite_subgroup_caps *caps, VkPipelineShaderStageCreateInfo *stage_info,
	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *required, VkShaderStageFlagBits stage, int full_group,
	unsigned min_log2, unsigned max_log2)
{
	uint32_t min_size, max_size;
	if (!granite_subgroup_size_supported(caps, full_group, min_log2, max_log2, stage))
		return 0;

	/* Without subgroup size control, the device's one size is in range. */
	if (!caps->size_control)
		return 1;

	if (full_group)
		stage_info->flags |= VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;

	min_size = 1u << min_log2;
	max_size = 1u << max_log2;
	if ((min_log2 == 0 && max_log2 == 0) || (min_size <= caps->min_size && max_size >= caps->max_size))
		stage_info->flags |= VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT;
	else
	{
		/* one size: the smallest the range and the device both allow */
		memset(required, 0, sizeof(*required));
		required->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
		required->requiredSubgroupSize = min_size < caps->min_size ? caps->min_size : min_size;
		required->pNext = (void *)stage_info->pNext;
		stage_info->pNext = required;
	}
	return 1;
}

uint32_t granite_specialization_fill(VkSpecializationInfo *info, VkSpecializationMapEntry *entries, uint32_t *data,
	uint32_t mask, const uint32_t *constants)
{
	uint32_t count = 0;
	uint32_t bit;
	for (bit = 0; bit < GRANITE_NUM_USER_SPEC_CONSTANTS; bit++)
	{
		if (!(mask & (1u << bit)))
			continue;
		entries[count].constantID = bit;
		entries[count].offset = (uint32_t)(count * sizeof(uint32_t));
		entries[count].size = sizeof(uint32_t);
		data[count] = constants[bit];
		count++;
	}
	info->mapEntryCount = count;
	info->pMapEntries = entries;
	info->dataSize = count * sizeof(uint32_t);
	info->pData = data;
	return count;
}

int granite_compute_pipeline_desc_init(granite_compute_pipeline_desc *desc, VkPipelineLayout layout,
	VkShaderModule module, uint32_t spec_mask, const uint32_t *spec_constants, const granite_subgroup_caps *caps,
	int subgroup_control, int full_group, unsigned min_log2, unsigned max_log2, int fail_on_compile_required)
{
	VkComputePipelineCreateInfo *info = &desc->info;
	memset(info, 0, sizeof(*info));
	info->sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info->layout = layout;
	info->stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info->stage.module = module;
	info->stage.pName = "main";
	info->stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	if (fail_on_compile_required)
		info->flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;

	if (spec_mask & ((1u << GRANITE_NUM_USER_SPEC_CONSTANTS) - 1u))
	{
		granite_specialization_fill(&desc->spec, desc->spec_entries, desc->spec_data, spec_mask, spec_constants);
		info->stage.pSpecializationInfo = &desc->spec;
	}

	if (subgroup_control)
		return granite_subgroup_size_control(caps, &info->stage, &desc->subgroup, VK_SHADER_STAGE_COMPUTE_BIT,
			full_group, min_log2, max_log2);
	return 1;
}

void granite_graphics_pipeline_desc_init(granite_graphics_pipeline_desc *desc,
	const granite_graphics_pipeline_state *state)
{
	VkGraphicsPipelineCreateInfo *pipe = &desc->info;
	uint32_t num_stages = 0;
	uint32_t i;

	memset(&desc->viewport, 0, sizeof(desc->viewport));
	desc->viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	desc->viewport.viewportCount = 1;
	desc->viewport.scissorCount = 1;

	/* viewport and scissor always dynamic, blend constants when asked */
	memset(&desc->dynamic, 0, sizeof(desc->dynamic));
	desc->dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	desc->dynamic.pDynamicStates = desc->dynamic_states;
	desc->dynamic_states[0] = VK_DYNAMIC_STATE_SCISSOR;
	desc->dynamic_states[1] = VK_DYNAMIC_STATE_VIEWPORT;
	desc->dynamic.dynamicStateCount = 2;
	desc->dynamic_mask = GRANITE_DYNAMIC_VIEWPORT_BIT | GRANITE_DYNAMIC_SCISSOR_BIT;
	if (state->dynamic_blend_constants)
	{
		desc->dynamic_states[desc->dynamic.dynamicStateCount++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
		desc->dynamic_mask |= GRANITE_DYNAMIC_BLEND_CONSTANTS_BIT;
	}

	/* the shader's render targets written, with the one blend state */
	memset(&desc->blend, 0, sizeof(desc->blend));
	desc->blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	desc->blend.attachmentCount = state->num_color_attachments;
	desc->blend.pAttachments = desc->blend_attachments;
	for (i = 0; i < state->num_color_attachments; i++)
	{
		VkPipelineColorBlendAttachmentState *att = &desc->blend_attachments[i];
		memset(att, 0, sizeof(*att));
		if (!(state->render_target_mask & (1u << i)))
			continue;
		att->colorWriteMask = (state->write_mask >> (4 * i)) & 0xf;
		att->blendEnable = state->blend_enable ? VK_TRUE : VK_FALSE;
		if (att->blendEnable)
		{
			att->alphaBlendOp = (VkBlendOp)state->alpha_blend_op;
			att->colorBlendOp = (VkBlendOp)state->color_blend_op;
			att->dstAlphaBlendFactor = (VkBlendFactor)state->dst_alpha_blend;
			att->srcAlphaBlendFactor = (VkBlendFactor)state->src_alpha_blend;
			att->dstColorBlendFactor = (VkBlendFactor)state->dst_color_blend;
			att->srcColorBlendFactor = (VkBlendFactor)state->src_color_blend;
		}
	}
	if (!state->dynamic_blend_constants)
		memcpy(desc->blend.blendConstants, state->blend_constants, sizeof(desc->blend.blendConstants));

	/* No pass has a depth attachment: no depth or stencil test. */
	memset(&desc->depth_stencil, 0, sizeof(desc->depth_stencil));
	desc->depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

	/* No vertex input: each pass makes its vertices from their index. */
	memset(&desc->vertex_input, 0, sizeof(desc->vertex_input));
	desc->vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	memset(&desc->input_assembly, 0, sizeof(desc->input_assembly));
	desc->input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	desc->input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	memset(&desc->multisample, 0, sizeof(desc->multisample));
	desc->multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	desc->multisample.rasterizationSamples = (VkSampleCountFlagBits)state->sample_count;

	memset(&desc->raster, 0, sizeof(desc->raster));
	desc->raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	desc->raster.cullMode = VK_CULL_MODE_NONE;
	desc->raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	desc->raster.lineWidth = 1.0f;
	desc->raster.polygonMode = VK_POLYGON_MODE_FILL;

	/* each stage the program has, with its specialisation constants */
	for (i = 0; i < GRANITE_NUM_SHADER_STAGES; i++)
	{
		VkPipelineShaderStageCreateInfo *s;
		uint32_t mask;
		if (state->modules[i] == VK_NULL_HANDLE)
			continue;
		s = &desc->stages[num_stages++];
		memset(s, 0, sizeof(*s));
		s->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		s->module = state->modules[i];
		s->pName = "main";
		s->stage = (VkShaderStageFlagBits)(1u << i);
		mask = state->stage_spec_masks[i] & state->spec_mask;
		if (granite_specialization_fill(&desc->spec[i], desc->spec_entries[i], desc->spec_data[i], mask,
		                                state->spec_constants))
			s->pSpecializationInfo = &desc->spec[i];
	}

	memset(pipe, 0, sizeof(*pipe));
	pipe->sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	pipe->layout = state->layout;
	pipe->renderPass = state->render_pass;
	pipe->subpass = 0;
	pipe->pViewportState = &desc->viewport;
	pipe->pDynamicState = &desc->dynamic;
	pipe->pColorBlendState = &desc->blend;
	pipe->pDepthStencilState = &desc->depth_stencil;
	if (state->modules[0] != VK_NULL_HANDLE)
	{
		pipe->pVertexInputState = &desc->vertex_input;
		pipe->pInputAssemblyState = &desc->input_assembly;
	}
	pipe->pMultisampleState = &desc->multisample;
	pipe->pRasterizationState = &desc->raster;
	pipe->pStages = desc->stages;
	pipe->stageCount = num_stages;
	if (state->fail_on_compile_required)
		pipe->flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
}
