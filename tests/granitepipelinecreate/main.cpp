// granite_pipeline_create and granite_pipeline_can_fail_on_compile
// (Granite/vulkan/program_pipelines.c) against the end of the command
// buffer's pipeline builds they replaced (reference.hpp, from git),
// through a fake driver: pipelines made, refused to compile, failed or
// made as null; built ahead or put in a program's table that another
// thread may have filled first. What is returned, what goes in the table,
// what is destroyed and what is logged as an error must match.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "program_pipelines.h"
#include "reference.hpp"

static unsigned s_errors;
extern "C" void pgs_log(int level, const char *, ...)
{
	if (level == 3)
		s_errors++;
}

static uint64_t rng = 0x2545f4914f6cdd1dull;
static uint32_t rnd()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return uint32_t(rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* the driver's answer for the next create, and what it was handed */
static VkResult s_result;
static VkPipeline s_made;
static const void *s_info;
static VkPipelineCache s_cache;
static std::vector<uint64_t> *s_destroyed;
static VKAPI_ATTR VkResult VKAPI_CALL fake_compute(VkDevice, VkPipelineCache c, uint32_t n,
	const VkComputePipelineCreateInfo *i, const VkAllocationCallbacks *, VkPipeline *p)
{
	s_info = n == 1 ? i : nullptr;
	s_cache = c;
	*p = s_made;
	return s_result;
}
static VKAPI_ATTR VkResult VKAPI_CALL fake_graphics(VkDevice, VkPipelineCache c, uint32_t n,
	const VkGraphicsPipelineCreateInfo *i, const VkAllocationCallbacks *, VkPipeline *p)
{
	s_info = n == 1 ? i : nullptr;
	s_cache = c;
	*p = s_made;
	return s_result;
}
static VKAPI_ATTR void VKAPI_CALL fake_destroy(VkDevice, VkPipeline p, const VkAllocationCallbacks *)
{
	if (s_destroyed)
		s_destroyed->push_back(uint64_t(uintptr_t(p)));
}

int main()
{
	VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkCreateComputePipelines = fake_compute;
	table.vkCreateGraphicsPipelines = fake_graphics;
	table.vkDestroyPipeline = fake_destroy;
	const VkDevice dev = reinterpret_cast<VkDevice>(uintptr_t(0xdd));
	unsigned runs = 200000, made = 0, kept_other = 0, differ = 0;

	for (unsigned run = 0; run < runs; run++)
	{
		granite_program_pipelines old_table, new_table;
		granite_program_pipelines_init(&old_table);
		granite_program_pipelines_init(&new_table);
		/* another thread's pipeline already in, for some hashes */
		const uint64_t hash = rnd_n(4);
		for (uint64_t h = 0; h < 4; h++)
			if (rnd_n(3) == 0)
			{
				const granite_pipeline other = { reinterpret_cast<VkPipeline>(uintptr_t(0x9000 + h)), rnd() & 0x3f };
				granite_program_pipelines_add(&old_table, h, other);
				granite_program_pipelines_add(&new_table, h, other);
			}

		static const VkResult results[] = { VK_SUCCESS, VK_PIPELINE_COMPILE_REQUIRED, VK_ERROR_OUT_OF_HOST_MEMORY,
		                                    VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_SUCCESS, VK_SUCCESS };
		s_result = results[rnd_n(6)];
		s_made = rnd_n(16) ? reinterpret_cast<VkPipeline>(uintptr_t(0x100 + run)) : VK_NULL_HANDLE;
		const VkPipelineCache cache = reinterpret_cast<VkPipelineCache>(uintptr_t(0x77 + rnd_n(2)));
		const bool graphics = rnd_n(2);
		const Old::CompileMode mode = Old::CompileMode(rnd_n(3));
		const uint32_t mask = graphics ? rnd() & 0x3f : 0;
		Old::Device od = { &table, dev, rnd_n(4) != 0, rnd_n(8) == 0 };

		/* the gate */
		const bool old_goes = Old::gate(&od, mode);
		const bool new_goes = !(mode == Old::CompileMode::FailOnCompileRequired &&
		                        !granite_pipeline_can_fail_on_compile(od.cache_control, od.broken));
		if (old_goes != new_goes)
			differ++;

		VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
		VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
		Old::Program prog = { &old_table };
		Old::Compile compile = { cache, hash, &prog };

		std::vector<uint64_t> old_destroyed, new_destroyed;
		s_destroyed = &old_destroyed;
		s_errors = 0;
		const granite_pipeline a = graphics ? Old::graphics_tail(&od, compile, mode, gi, mask)
		                                    : Old::compute_tail(&od, compile, mode, ci);
		const unsigned old_errors = s_errors;

		s_destroyed = &new_destroyed;
		s_errors = 0;
		s_info = nullptr;
		s_cache = VK_NULL_HANDLE;
		const granite_pipeline b = granite_pipeline_create(&table, dev, cache, graphics,
		                                                   graphics ? (const void *)&gi : (const void *)&ci, mask,
		                                                   mode == Old::CompileMode::AsyncThread ? nullptr : &new_table,
		                                                   hash);
		if (a.pipeline != b.pipeline || a.dynamic_mask != b.dynamic_mask || old_destroyed != new_destroyed ||
		    s_errors != old_errors || s_cache != cache ||
		    s_info != (graphics ? (const void *)&gi : (const void *)&ci))
			differ++;
		for (uint64_t h = 0; h < 4; h++)
		{
			const granite_pipeline x = granite_program_pipelines_get(&old_table, h);
			const granite_pipeline y = granite_program_pipelines_get(&new_table, h);
			if (x.pipeline != y.pipeline || x.dynamic_mask != y.dynamic_mask)
				differ++;
		}
		made += b.pipeline == s_made && s_made;
		kept_other += b.pipeline && b.pipeline != s_made;

		s_destroyed = nullptr;
		granite_program_pipelines_destroy(&old_table, dev, &table);
		granite_program_pipelines_destroy(&new_table, dev, &table);
	}

	printf("%s: granite pipeline create, %u builds (%u made, %u another thread's kept), %u differ\n",
	       differ ? "FAIL" : "PASS", runs, made, kept_other, differ);
	return differ ? 1 : 0;
}
