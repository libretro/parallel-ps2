// The end of the command buffer's pipeline builds, as it was before
// granite_pipeline_create (vulkan/command_buffer.cpp, cut from git): the
// cache control gate, the driver call and its error, and the program's
// table (another thread's pipeline kept, this one destroyed), around
// stand-ins for what they read. The compile timing went with them.
#pragma once
#include <stdint.h>
#include "program_pipelines.h"

namespace Old
{
/* (LOGE is logging.hpp's, through the test's pgs_log) */
enum class CompileMode { Sync, FailOnCompileRequired, AsyncThread };
typedef granite_pipeline Pipeline;
static inline int64_t cpu_features_get_time_usec() { return 0; }
static inline void log_compile_time(const char *, uint64_t, int64_t, VkResult, CompileMode) {}

struct Program
{
	granite_program_pipelines *table;
	Pipeline add_pipeline(uint64_t hash, const Pipeline &p) { return granite_program_pipelines_add(table, hash, p); }
};
struct Compile { VkPipelineCache cache; uint64_t hash; Program *program; };
struct Device
{
	const VulkanDeviceTable *t;
	VkDevice d;
	bool cache_control, broken;
	const VulkanDeviceTable &get_device_table() const { return *t; }
	VkDevice get_device() const { return d; }
};

static bool gate(const Device *device, CompileMode mode)
{
	// If we don't have pipeline creation cache control feature,
	// we must assume compilation can be synchronous.
	if (mode == CompileMode::FailOnCompileRequired &&
	    (device->broken ||
	     !device->cache_control))
	{
		return false;
	}
	return true;
}

static Pipeline compute_tail(Device *device, const Compile &compile, CompileMode mode,
                             const VkComputePipelineCreateInfo &desc_info)
{
	struct { VkComputePipelineCreateInfo info; } desc = { desc_info };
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

static Pipeline graphics_tail(Device *device, const Compile &compile, CompileMode mode,
                              const VkGraphicsPipelineCreateInfo &desc_info, uint32_t dynamic_mask)
{
	struct { VkGraphicsPipelineCreateInfo info; } desc = { desc_info };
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
}
