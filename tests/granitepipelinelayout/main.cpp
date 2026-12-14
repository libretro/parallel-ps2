/* Granite's pipeline layouts and shader modules in C
 * (Granite/vulkan/pipeline_layout.c) against the PipelineLayout and
 * Shader code they replaced (pipeline_layout_reference.hpp, cut from git),
 * through a fake Vulkan device that writes down every pipeline layout
 * (its set layouts, push constant range), every descriptor update template
 * (every entry: type, binding, element, count, offset, stride; the set
 * layout, type, set, bind point, pipeline layout), and every destroy.
 *
 * Layouts of up to four sets, any of them present, bindless or with a
 * push layout; bindings of every type at random places with array sizes
 * of 1 to 4 (the old code's template room held 32 entries: the runs stay
 * within it), immutable samplers, compute and graphics stages, with and
 * without push constants; the driver refusing the pipeline layout now and
 * then. Shader modules of every size, refused now and then. The two must
 * make the same calls in the same order and keep the same push set. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "pipeline_layout_reference.hpp"
#include "pipeline_layout.h"

extern "C" void pgs_log(int, const char *, ...)
{
}

static uint64_t s_rng = 0x6C62272E07BB0142ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static int s_side;
static std::vector<uint64_t> s_log[2];
static uint64_t s_next[2];
static uint32_t s_refuse_one_in, s_calls[2];

static void put(uint64_t v) { s_log[s_side].push_back(v); }
static uint64_t handle(void) { return ++s_next[s_side]; }
static bool refuse(void) { return s_refuse_one_in && ++s_calls[s_side] % s_refuse_one_in == 0; }

static VkResult VKAPI_CALL fake_create_pipeline_layout(VkDevice, const VkPipelineLayoutCreateInfo *info,
                                                       const VkAllocationCallbacks *, VkPipelineLayout *layout)
{
	put(1); put(info->flags); put((uint64_t)(uintptr_t)info->pNext); put(info->setLayoutCount);
	for (uint32_t i = 0; i < info->setLayoutCount; i++)
		put((uint64_t)(uintptr_t)info->pSetLayouts[i]);
	put(info->pushConstantRangeCount);
	for (uint32_t i = 0; i < info->pushConstantRangeCount; i++)
	{
		put(info->pPushConstantRanges[i].stageFlags);
		put(info->pPushConstantRanges[i].offset);
		put(info->pPushConstantRanges[i].size);
	}
	if (refuse())
	{
		put(0xfa11);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*layout = (VkPipelineLayout)(uintptr_t)handle();
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_destroy_pipeline_layout(VkDevice, VkPipelineLayout layout, const VkAllocationCallbacks *)
{
	put(2); put((uint64_t)(uintptr_t)layout);
}

static VkResult VKAPI_CALL fake_create_template(VkDevice, const VkDescriptorUpdateTemplateCreateInfo *info,
                                                const VkAllocationCallbacks *, VkDescriptorUpdateTemplate *t)
{
	put(3); put(info->flags); put((uint64_t)(uintptr_t)info->pNext); put(info->descriptorUpdateEntryCount);
	for (uint32_t i = 0; i < info->descriptorUpdateEntryCount; i++)
	{
		const VkDescriptorUpdateTemplateEntry *e = &info->pDescriptorUpdateEntries[i];
		put(e->dstBinding); put(e->dstArrayElement); put(e->descriptorCount); put(e->descriptorType);
		put(e->offset); put(e->stride);
	}
	put(info->templateType); put((uint64_t)(uintptr_t)info->descriptorSetLayout); put(info->pipelineBindPoint);
	put((uint64_t)(uintptr_t)info->pipelineLayout); put(info->set);
	*t = (VkDescriptorUpdateTemplate)(uintptr_t)handle();
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_destroy_template(VkDevice, VkDescriptorUpdateTemplate t, const VkAllocationCallbacks *)
{
	put(4); put((uint64_t)(uintptr_t)t);
}

static VkResult VKAPI_CALL fake_create_module(VkDevice, const VkShaderModuleCreateInfo *info,
                                              const VkAllocationCallbacks *, VkShaderModule *m)
{
	put(5); put(info->flags); put((uint64_t)(uintptr_t)info->pNext); put(info->codeSize);
	put((uint64_t)(uintptr_t)info->pCode);
	if (refuse())
	{
		put(0xfa12);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*m = (VkShaderModule)(uintptr_t)handle();
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_destroy_module(VkDevice, VkShaderModule m, const VkAllocationCallbacks *)
{
	put(6); put((uint64_t)(uintptr_t)m);
}

int main(int argc, char **argv)
{
	const unsigned cases = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 40000;
	VulkanDeviceTable table;
	const VkDevice device = (VkDevice)(uintptr_t)0xd00d;
	unsigned c, fails = 0, templates = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	memset(&table, 0, sizeof(table));
	table.vkCreatePipelineLayout = fake_create_pipeline_layout;
	table.vkDestroyPipelineLayout = fake_destroy_pipeline_layout;
	table.vkCreateDescriptorUpdateTemplate = fake_create_template;
	table.vkDestroyDescriptorUpdateTemplate = fake_destroy_template;
	table.vkCreateShaderModule = fake_create_module;
	table.vkDestroyShaderModule = fake_destroy_module;

	for (c = 0; c < cases; c++)
	{
		Vulkan::RefResourceLayout layout;
		VkDescriptorSetLayout pool[4], push[4];
		granite_set_bindings sets[4];
		granite_pipeline_layout pl;
		unsigned s;

		s_next[0] = s_next[1] = 0;
		s_calls[0] = s_calls[1] = 0;
		s_log[0].clear();
		s_log[1].clear();
		s_refuse_one_in = rnd_n(6) == 0 ? 1 + rnd_n(3) : 0;

		layout.descriptor_set_mask = rnd_n(16);
		layout.bindless_descriptor_set_mask = rnd_n(4) == 0 ? rnd_n(16) : 0;
		if (rnd_n(2))
		{
			layout.push_constant_range.stageFlags = 1u << rnd_n(6);
			layout.push_constant_range.offset = 0;
			layout.push_constant_range.size = 4 * (1 + rnd_n(32));
		}
		for (s = 0; s < 4; s++)
		{
			Vulkan::DescriptorSetLayout &set = layout.sets[s];
			uint32_t *masks[9] = { &set.uniform_buffer_mask, &set.storage_buffer_mask, &set.sampled_texel_buffer_mask,
			                       &set.storage_texel_buffer_mask, &set.sampled_image_mask, &set.separate_image_mask,
			                       &set.sampler_mask, &set.storage_image_mask, &set.input_attachment_mask };
			unsigned room = 32, n = rnd_n(10);
			for (unsigned k = 0; k < n; k++)
			{
				const uint32_t b = rnd_n(32);
				const uint32_t size = 1 + rnd_n(rnd_n(3) ? 1 : 4);
				if (size > room)
					break;
				room -= size;
				*masks[rnd_n(9)] |= 1u << b;
				set.meta[b].array_size = size;
			}
			if (rnd_n(4) == 0)
				set.immutable_sampler_mask = set.sampler_mask & rnd();
			layout.stages_for_sets[s] = rnd_n(2) ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
			pool[s] = (VkDescriptorSetLayout)(uintptr_t)(0x100 + s);
			push[s] = rnd_n(2) ? (VkDescriptorSetLayout)(uintptr_t)(0x200 + s) : VK_NULL_HANDLE;
			sets[s] = Vulkan::granite_bindings_from(set);
		}

		s_side = 0;
		Vulkan::RefPipelineLayout *ref = new Vulkan::RefPipelineLayout(&table, device, layout, pool, push);
		s_side = 1;
		granite_pipeline_layout_create(device, &table, layout.descriptor_set_mask, layout.bindless_descriptor_set_mask,
		                               pool, push, sets, layout.stages_for_sets, &layout.push_constant_range, &pl);
		if ((s_log[0] != s_log[1] || ref->push_set_index != pl.push_set_index) && fails++ < 10)
			printf("FAIL case %u: the layout differs (%zu against %zu calls)\n", c, s_log[0].size(), s_log[1].size());
		for (size_t k = 0; k < s_log[0].size(); k++)
			if (s_log[0][k] == 3)
				templates++;
		s_log[0].clear();
		s_log[1].clear();
		s_side = 0;
		delete ref;
		s_side = 1;
		granite_pipeline_layout_destroy(device, &table, &pl);
		if (s_log[0] != s_log[1] && fails++ < 10)
			printf("FAIL case %u: the destroys differ\n", c);

		/* a shader module */
		{
			static uint32_t code[4096];
			const size_t size = 4 * (1 + rnd_n(4096));
			VkShaderModule m_old = VK_NULL_HANDLE, m_new;
			VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
			s_log[0].clear();
			s_log[1].clear();
			/* (the old Shader's few lines, as they were) */
			s_side = 0;
			info.codeSize = size;
			info.pCode = code;
			if (table.vkCreateShaderModule(device, &info, nullptr, &m_old) != VK_SUCCESS)
				m_old = VK_NULL_HANDLE;
			if (m_old)
				table.vkDestroyShaderModule(device, m_old, nullptr);
			s_side = 1;
			m_new = granite_shader_module_create(device, &table, code, size);
			granite_shader_module_destroy(device, &table, m_new);
			if (s_log[0] != s_log[1] && fails++ < 10)
				printf("FAIL case %u: the shader module differs\n", c);
		}
	}
	printf("%s: granite pipeline layouts, %u layouts, %u update templates, %u differ\n", fails ? "FAIL" : "PASS", cases,
	       templates, fails);
	return fails != 0;
}
