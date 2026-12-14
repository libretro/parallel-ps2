/* Generated from git (command_buffer.cpp, device.cpp before the pipeline
 * builders moved to C): the pipeline builders and the device's subgroup
 * size check as they were, over stand-ins for the device, program,
 * layout and render pass. Regenerate rather than edit. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include "vulkan_headers.hpp"

namespace Old
{
#undef LOGE
#define LOGE(...) ((void)0)
static inline unsigned long long cpu_features_get_time_usec(void) { return 0; }
template <typename T, typename F> static inline void for_each_bit(T value, const F &func)
{
	while (value) { uint32_t bit = (uint32_t)__builtin_ctz((uint32_t)value); func(bit); value &= value - 1; }
}
template <typename T> constexpr int ecast(T x) { return (int)x; }
namespace Util { using Old::ecast; using Old::for_each_bit; }
enum class ShaderStage { Vertex = 0, Fragment = 4, Compute, Count };
enum { VULKAN_NUM_USER_SPEC_CONSTANTS = 8, VULKAN_NUM_ATTACHMENTS = 8 };
enum { COMMAND_BUFFER_DIRTY_VIEWPORT_BIT = 1 << 2, COMMAND_BUFFER_DIRTY_SCISSOR_BIT = 1 << 3,
       COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT = 1 << 5 };
struct Pipeline { VkPipeline pipeline; uint32_t dynamic_mask; };
enum class CompileMode { Sync, FailOnCompileRequired, AsyncThread };

struct Exts
{
	VkPhysicalDeviceVulkan13Features vk13_features;
	VkPhysicalDeviceVulkan13Properties vk13_props;
	VkPhysicalDeviceVulkan11Properties vk11_props;
};
struct Workarounds { bool broken_pipeline_cache_control; };
/* what vkCreate*Pipelines is handed, for the test to read */
struct Table
{
	std::function<VkResult(const VkComputePipelineCreateInfo *, VkPipeline *)> compute;
	std::function<VkResult(const VkGraphicsPipelineCreateInfo *, VkPipeline *)> graphics;
	VkResult vkCreateComputePipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo *i,
	                                  const VkAllocationCallbacks *, VkPipeline *p) const { return compute(i, p); }
	VkResult vkCreateGraphicsPipelines(VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo *i,
	                                   const VkAllocationCallbacks *, VkPipeline *p) const { return graphics(i, p); }
	void vkDestroyPipeline(VkDevice, VkPipeline, const VkAllocationCallbacks *) const {}
};
struct OldDevice
{
	Exts ext;
	Workarounds wa;
	Table table;
	const Exts &get_device_features() const { return ext; }
	const Workarounds &get_workarounds() const { return wa; }
	const Table &get_device_table() const { return table; }
	VkDevice get_device() const { return VK_NULL_HANDLE; }
	bool supports_subgroup_size_log2(bool subgroup_full_group, uint8_t subgroup_minimum_size_log2,
	                                 uint8_t subgroup_maximum_size_log2, VkShaderStageFlagBits stage = VK_SHADER_STAGE_COMPUTE_BIT) const;
};
using Device = OldDevice;
struct Shader { VkShaderModule module; VkShaderModule get_module() const { return module; } };
struct Program
{
	Shader shaders[6]; bool has[6];
	const Shader *get_shader(ShaderStage s) const { return has[int(s)] ? &shaders[int(s)] : nullptr; }
	Pipeline add_pipeline(uint64_t, const Pipeline &p) const { return p; }
};
struct ResourceLayout { uint32_t combined_spec_constant_mask, render_target_mask, spec_constant_mask[6]; };
struct Layout
{
	VkPipelineLayout layout; ResourceLayout res;
	VkPipelineLayout get_layout() const { return layout; }
	const ResourceLayout &get_resource_layout() const { return res; }
};
struct Pass
{
	VkRenderPass rp; unsigned colors; unsigned samples;
	VkRenderPass get_render_pass() const { return rp; }
	unsigned get_num_color_attachments() const { return colors; }
	unsigned get_sample_count() const { return samples; }
};
struct State
{
	unsigned write_mask, blend_enable, dynamic_blend_constants;
	unsigned src_color_blend, dst_color_blend, color_blend_op, src_alpha_blend, dst_alpha_blend, alpha_blend_op;
	unsigned subgroup_control_size, subgroup_full_group, subgroup_minimum_size_log2, subgroup_maximum_size_log2;
};
struct DeferredPipelineCompile
{
	const Program *program; const Layout *layout; const Pass *compatible_render_pass;
	struct { State state; } static_state;
	struct { float blend_constants[4]; uint32_t spec_constants[8]; uint8_t spec_constant_mask; } potential_static_state;
	VkPipelineCache cache; uint64_t hash;
};
static inline uint32_t get_combined_spec_constant_mask(const DeferredPipelineCompile &c)
{
	return c.potential_static_state.spec_constant_mask;
}
static inline void log_compile_time(const char *, uint64_t, int64_t, VkResult, CompileMode) {}

static bool setup_subgroup_size_control(Device &device, VkPipelineShaderStageCreateInfo &stage_info,
                                        VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT &required_info,
                                        VkShaderStageFlagBits stage, bool full_group,
                                        unsigned min_size_log2, unsigned max_size_log2);

bool OldDevice::supports_subgroup_size_log2(bool subgroup_full_group, uint8_t subgroup_minimum_size_log2,
                                         uint8_t subgroup_maximum_size_log2, VkShaderStageFlagBits stage) const
{
	if (stage != VK_SHADER_STAGE_COMPUTE_BIT)
		return false;

	/* Without subgroup size control a compute shader runs at the one size
	 * the device reports, in the full subgroups of a workgroup whose size
	 * is a multiple of it: that size is what the range must hold. */
	if (!ext.vk13_features.subgroupSizeControl)
	{
		uint32_t size = ext.vk11_props.subgroupSize;
		return (subgroup_minimum_size_log2 == 0 && subgroup_maximum_size_log2 == 0) ||
		       ((1u << subgroup_minimum_size_log2) <= size && size <= (1u << subgroup_maximum_size_log2));
	}
	if (subgroup_full_group && !ext.vk13_features.computeFullSubgroups)
		return false;

	// VARIABLE_SIZE is always supported.
	// 0/0 is degenerate case.
	if (subgroup_minimum_size_log2 == 0 && subgroup_maximum_size_log2 == 0)
		return true;

	uint32_t min_subgroups = 1u << subgroup_minimum_size_log2;
	uint32_t max_subgroups = 1u << subgroup_maximum_size_log2;

	bool full_range = min_subgroups <= ext.vk13_props.minSubgroupSize &&
	                  max_subgroups >= ext.vk13_props.maxSubgroupSize;

	// We can use VARYING size.
	if (full_range)
		return true;

	if (min_subgroups > ext.vk13_props.maxSubgroupSize ||
	    max_subgroups < ext.vk13_props.minSubgroupSize)
	{
		// No overlap in requested subgroup size and available subgroup size.
		return false;
	}

	// We need requiredSubgroupSizeStages support here.
	return (ext.vk13_props.requiredSubgroupSizeStages & stage) != 0;
}


static bool setup_subgroup_size_control(
		Device &device, VkPipelineShaderStageCreateInfo &stage_info,
		VkPipelineShaderStageRequiredSubgroupSizeCreateInfo &required_info,
		VkShaderStageFlagBits stage, bool full_group,
		unsigned min_size_log2, unsigned max_size_log2)
{
	if (!device.supports_subgroup_size_log2(full_group, min_size_log2, max_size_log2, stage))
		return false;

	auto &features = device.get_device_features();

	/* Without subgroup size control, the device's one size is in range. */
	if (!features.vk13_features.subgroupSizeControl)
		return true;

	if (full_group)
		stage_info.flags |= VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;

	// If subgroup size control is only enabled, we want varying subgroup size, whatever it is.
	uint32_t min_subgroups = 1u << min_size_log2;
	uint32_t max_subgroups = 1u << max_size_log2;
	if ((min_size_log2 == 0 && max_size_log2 == 0) ||
	    ((min_subgroups <= features.vk13_props.minSubgroupSize &&
	      max_subgroups >= features.vk13_props.maxSubgroupSize)))
	{
		stage_info.flags |= VK_PIPELINE_SHADER_STAGE_CREATE_ALLOW_VARYING_SUBGROUP_SIZE_BIT;
	}
	else
	{
		required_info = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO };

		// Pick a fixed subgroup size. Prefer smallest subgroup size.
		if (min_subgroups < features.vk13_props.minSubgroupSize)
			required_info.requiredSubgroupSize = features.vk13_props.minSubgroupSize;
		else
			required_info.requiredSubgroupSize = min_subgroups;

		required_info.pNext = const_cast<void *>(stage_info.pNext);
		stage_info.pNext = &required_info;
	}

	return true;
}


static Pipeline build_compute_pipeline(Device *device, const DeferredPipelineCompile &compile,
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

	auto &shader = *compile.program->get_shader(ShaderStage::Compute);
	VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	info.layout = compile.layout->get_layout();
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.module = shader.get_module();
	info.stage.pName = "main";
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;

	VkSpecializationInfo spec_info = {};
	VkSpecializationMapEntry spec_entries[VULKAN_NUM_USER_SPEC_CONSTANTS];
	auto mask = compile.layout->get_resource_layout().combined_spec_constant_mask &
	            get_combined_spec_constant_mask(compile);

	uint32_t spec_constants[VULKAN_NUM_USER_SPEC_CONSTANTS];

	if (mask)
	{
		info.stage.pSpecializationInfo = &spec_info;
		spec_info.pData = spec_constants;
		spec_info.pMapEntries = spec_entries;

		for_each_bit(mask, [&](uint32_t bit) {
			auto &entry = spec_entries[spec_info.mapEntryCount];
			entry.offset = sizeof(uint32_t) * spec_info.mapEntryCount;
			entry.size = sizeof(uint32_t);
			entry.constantID = bit;

			spec_constants[spec_info.mapEntryCount] = compile.potential_static_state.spec_constants[bit];
			spec_info.mapEntryCount++;
		});
		spec_info.dataSize = spec_info.mapEntryCount * sizeof(uint32_t);
	}

	VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_size_info;

	if (compile.static_state.state.subgroup_control_size)
	{
		if (!setup_subgroup_size_control(*device, info.stage, subgroup_size_info,
		                                 VK_SHADER_STAGE_COMPUTE_BIT,
		                                 compile.static_state.state.subgroup_full_group,
		                                 compile.static_state.state.subgroup_minimum_size_log2,
		                                 compile.static_state.state.subgroup_maximum_size_log2))
		{
			LOGE("Subgroup size configuration not supported.\n");
			return {};
		}
	}

	VkPipeline compute_pipeline = VK_NULL_HANDLE;

	auto &table = device->get_device_table();

	if (mode == CompileMode::FailOnCompileRequired)
		info.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;

	auto start_ts = (int64_t(cpu_features_get_time_usec()) * 1000);
	VkResult vr = table.vkCreateComputePipelines(device->get_device(), compile.cache, 1, &info, nullptr,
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


static Pipeline build_graphics_pipeline(Device *device, const DeferredPipelineCompile &compile,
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

	// Viewport state
	VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vp.viewportCount = 1;
	vp.scissorCount = 1;

	// Dynamic state
	VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dyn.dynamicStateCount = 2;
	VkDynamicState states[3] = {
		VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VIEWPORT,
	};
	dyn.pDynamicStates = states;

	uint32_t dynamic_mask = COMMAND_BUFFER_DIRTY_VIEWPORT_BIT | COMMAND_BUFFER_DIRTY_SCISSOR_BIT;

	if (compile.static_state.state.dynamic_blend_constants)
	{
		states[dyn.dynamicStateCount++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
		dynamic_mask |= COMMAND_BUFFER_DIRTY_BLEND_CONSTANTS_BIT;
	}

	// Blend state
	VkPipelineColorBlendAttachmentState blend_attachments[VULKAN_NUM_ATTACHMENTS];
	VkPipelineColorBlendStateCreateInfo blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	blend.attachmentCount = compile.compatible_render_pass->get_num_color_attachments();
	blend.pAttachments = blend_attachments;
	for (unsigned i = 0; i < blend.attachmentCount; i++)
	{
		auto &att = blend_attachments[i];
		att = {};

		if (compile.layout->get_resource_layout().render_target_mask & (1u << i))
		{
			att.colorWriteMask = (compile.static_state.state.write_mask >> (4 * i)) & 0xf;
			att.blendEnable = compile.static_state.state.blend_enable;
			if (att.blendEnable)
			{
				att.alphaBlendOp = static_cast<VkBlendOp>(compile.static_state.state.alpha_blend_op);
				att.colorBlendOp = static_cast<VkBlendOp>(compile.static_state.state.color_blend_op);
				att.dstAlphaBlendFactor = static_cast<VkBlendFactor>(compile.static_state.state.dst_alpha_blend);
				att.srcAlphaBlendFactor = static_cast<VkBlendFactor>(compile.static_state.state.src_alpha_blend);
				att.dstColorBlendFactor = static_cast<VkBlendFactor>(compile.static_state.state.dst_color_blend);
				att.srcColorBlendFactor = static_cast<VkBlendFactor>(compile.static_state.state.src_color_blend);
			}
		}
	}
	if (!compile.static_state.state.dynamic_blend_constants)
		memcpy(blend.blendConstants, compile.potential_static_state.blend_constants, sizeof(blend.blendConstants));

	/* No pass has a depth attachment: no depth or stencil test. */
	VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };

	/* No vertex input: each pass makes its vertices from their index. */
	VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };

	VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(compile.compatible_render_pass->get_sample_count());

	VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	raster.polygonMode = VK_POLYGON_MODE_FILL;

	// Stages
	VkPipelineShaderStageCreateInfo stages[Util::ecast(ShaderStage::Count)];
	unsigned num_stages = 0;

	VkSpecializationInfo spec_info[ecast(ShaderStage::Count)] = {};
	VkSpecializationMapEntry spec_entries[ecast(ShaderStage::Count)][VULKAN_NUM_USER_SPEC_CONSTANTS];
	uint32_t spec_constants[Util::ecast(ShaderStage::Count)][VULKAN_NUM_USER_SPEC_CONSTANTS];

	for (int i = 0; i < Util::ecast(ShaderStage::Count); i++)
	{
		auto mask = compile.layout->get_resource_layout().spec_constant_mask[i] &
		            get_combined_spec_constant_mask(compile);

		if (mask)
		{
			spec_info[i].pData = spec_constants[i];
			spec_info[i].pMapEntries = spec_entries[i];

			for_each_bit(mask, [&](uint32_t bit)
			{
				auto &entry = spec_entries[i][spec_info[i].mapEntryCount];
				entry.offset = sizeof(uint32_t) * spec_info[i].mapEntryCount;
				entry.size = sizeof(uint32_t);
				entry.constantID = bit;
				spec_constants[i][spec_info[i].mapEntryCount] = compile.potential_static_state.spec_constants[bit];
				spec_info[i].mapEntryCount++;
			});
			spec_info[i].dataSize = spec_info[i].mapEntryCount * sizeof(uint32_t);
		}
	}

	for (int i = 0; i < Util::ecast(ShaderStage::Count); i++)
	{
		auto stage = static_cast<ShaderStage>(i);
		if (compile.program->get_shader(stage))
		{
			auto &s = stages[num_stages++];
			s = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
			s.module = compile.program->get_shader(stage)->get_module();
			s.pName = "main";
			s.stage = static_cast<VkShaderStageFlagBits>(1u << i);
			if (spec_info[i].mapEntryCount)
				s.pSpecializationInfo = &spec_info[i];

		}
	}

	VkGraphicsPipelineCreateInfo pipe = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	pipe.layout = compile.layout->get_layout();
	pipe.renderPass = compile.compatible_render_pass->get_render_pass();
	pipe.subpass = 0;

	pipe.pViewportState = &vp;
	pipe.pDynamicState = &dyn;
	pipe.pColorBlendState = &blend;
	pipe.pDepthStencilState = &ds;
	if (compile.program->get_shader(ShaderStage::Vertex))
	{
		pipe.pVertexInputState = &vi;
		pipe.pInputAssemblyState = &ia;
	}
	pipe.pMultisampleState = &ms;
	pipe.pRasterizationState = &raster;
	pipe.pStages = stages;
	pipe.stageCount = num_stages;

	VkPipeline pipeline = VK_NULL_HANDLE;

	auto &table = device->get_device_table();

	if (mode == CompileMode::FailOnCompileRequired)
		pipe.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;

	auto start_ts = (int64_t(cpu_features_get_time_usec()) * 1000);
	VkResult res = table.vkCreateGraphicsPipelines(device->get_device(), compile.cache, 1, &pipe, nullptr, &pipeline);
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


#undef LOGE
}
