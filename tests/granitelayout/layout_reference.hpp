// Granite's resource layouts (vulkan/descriptor_set.hpp, vulkan/shader.hpp)
// and the device's Device::merge_combined_resource_layout and its cache
// keys (vulkan/device.cpp: request_pipeline_layout,
// request_descriptor_set_allocator, request_program), as they were before
// resource_layout.c, in their own namespace: the reference
// tests/granitelayout checks the C against. LOGE counts its messages.
#pragma once
#include <stdint.h>
#include <algorithm>
#include <vulkan/vulkan_core.h>
#include "../granitehash/hash_reference.hpp"

namespace Old
{
extern unsigned log_count;
#define OLD_LOGE(...) (void)(log_count++)

enum { VULKAN_NUM_DESCRIPTOR_SETS = 4, VULKAN_NUM_BINDINGS = 32 };

enum class ShaderStage
{
	Vertex = 0,
	Fragment = 4, // Skip over tess/geom to match Vulkan ordering.
	Compute,
	Count
};

struct ArraySizeAccessMeta
{
	uint8_t array_size : 7;
	uint8_t requires_descriptor_size : 1;
};
static_assert(sizeof(ArraySizeAccessMeta) == sizeof(uint8_t), "Unexpected bitfield padding.");

struct DescriptorSetLayout
{
	uint32_t sampled_image_mask = 0;
	uint32_t storage_image_mask = 0;
	uint32_t uniform_buffer_mask = 0;
	uint32_t storage_buffer_mask = 0;
	uint32_t rtas_mask = 0;
	uint32_t sampled_texel_buffer_mask = 0;
	uint32_t storage_texel_buffer_mask = 0;
	uint32_t input_attachment_mask = 0;
	uint32_t sampler_mask = 0;
	uint32_t separate_image_mask = 0;
	uint32_t fp_mask = 0;
	uint32_t immutable_sampler_mask = 0;
	ArraySizeAccessMeta meta[VULKAN_NUM_BINDINGS] = {};
	enum { UNSIZED_ARRAY = 0x7f };
};

struct ResourceLayout
{
	DescriptorSetLayout sets[VULKAN_NUM_DESCRIPTOR_SETS];
	uint32_t input_mask = 0; /* serialized; unused */
	uint32_t output_mask = 0;
	uint32_t push_constant_size = 0;
	uint32_t spec_constant_mask = 0;
	uint32_t bindless_set_mask = 0;
	enum { Version = 7 };
};

struct CombinedResourceLayout
{
	uint32_t render_target_mask = 0;
	DescriptorSetLayout sets[VULKAN_NUM_DESCRIPTOR_SETS] = {};
	uint32_t stages_for_bindings[VULKAN_NUM_DESCRIPTOR_SETS][VULKAN_NUM_BINDINGS] = {};
	uint32_t stages_for_sets[VULKAN_NUM_DESCRIPTOR_SETS] = {};
	VkPushConstantRange push_constant_range = {};
	uint32_t descriptor_set_mask = 0;
	uint32_t bindless_descriptor_set_mask = 0;
	uint32_t spec_constant_mask[unsigned(ShaderStage::Count)] = {};
	uint32_t combined_spec_constant_mask = 0;
	uint64_t push_constant_layout_hash = 0;
};

template <typename T>
static inline void for_each_bit(uint32_t value, const T &func)
{
	while (value)
	{
		uint32_t bit = uint32_t(__builtin_ctz(value));
		func(bit);
		value &= ~(1u << bit);
	}
}

/* (a Program reduced to its shaders' layouts, NULL where none) */
struct Program
{
	const ResourceLayout *layouts[unsigned(ShaderStage::Count)];
};

static void merge_combined_resource_layout(CombinedResourceLayout &layout, const Program &program)
{
	if (program.layouts[unsigned(ShaderStage::Fragment)])
		layout.render_target_mask |= program.layouts[unsigned(ShaderStage::Fragment)]->output_mask;

	for (unsigned i = 0; i < static_cast<unsigned>(ShaderStage::Count); i++)
	{
		auto *shader = program.layouts[i];
		if (!shader)
			continue;

		uint32_t stage_mask = 1u << i;

		auto &shader_layout = *shader;

		for (unsigned set = 0; set < VULKAN_NUM_DESCRIPTOR_SETS; set++)
		{
			layout.sets[set].sampled_image_mask |= shader_layout.sets[set].sampled_image_mask;
			layout.sets[set].storage_image_mask |= shader_layout.sets[set].storage_image_mask;
			layout.sets[set].uniform_buffer_mask |= shader_layout.sets[set].uniform_buffer_mask;
			layout.sets[set].storage_buffer_mask |= shader_layout.sets[set].storage_buffer_mask;
			layout.sets[set].rtas_mask |= shader_layout.sets[set].rtas_mask;
			layout.sets[set].sampled_texel_buffer_mask |= shader_layout.sets[set].sampled_texel_buffer_mask;
			layout.sets[set].storage_texel_buffer_mask |= shader_layout.sets[set].storage_texel_buffer_mask;
			layout.sets[set].input_attachment_mask |= shader_layout.sets[set].input_attachment_mask;
			layout.sets[set].sampler_mask |= shader_layout.sets[set].sampler_mask;
			layout.sets[set].separate_image_mask |= shader_layout.sets[set].separate_image_mask;

			uint32_t active_binds =
					shader_layout.sets[set].sampled_image_mask |
					shader_layout.sets[set].storage_image_mask |
					shader_layout.sets[set].uniform_buffer_mask|
					shader_layout.sets[set].storage_buffer_mask |
					shader_layout.sets[set].rtas_mask |
					shader_layout.sets[set].sampled_texel_buffer_mask |
					shader_layout.sets[set].storage_texel_buffer_mask |
					shader_layout.sets[set].input_attachment_mask |
					shader_layout.sets[set].sampler_mask |
					shader_layout.sets[set].separate_image_mask;

			if (active_binds)
				layout.stages_for_sets[set] |= stage_mask;

			for_each_bit(active_binds, [&](uint32_t bit) {
				layout.stages_for_bindings[set][bit] |= stage_mask;

				auto &combined_meta = layout.sets[set].meta[bit];
				auto &shader_meta = shader_layout.sets[set].meta[bit];
				if (combined_meta.array_size && combined_meta.array_size != shader_meta.array_size)
					OLD_LOGE("Mismatch between array sizes in different shaders.\n");
				else
					combined_meta.array_size = shader_meta.array_size;

				combined_meta.requires_descriptor_size |= shader_meta.requires_descriptor_size;
			});
		}

		if (shader_layout.push_constant_size != 0)
		{
			layout.push_constant_range.stageFlags |= 1u << i;
			layout.push_constant_range.size =
					std::max(layout.push_constant_range.size, shader_layout.push_constant_size);
		}

		layout.spec_constant_mask[i] = shader_layout.spec_constant_mask;
		layout.combined_spec_constant_mask |= shader_layout.spec_constant_mask;
		layout.bindless_descriptor_set_mask |= shader_layout.bindless_set_mask;
	}

	for (unsigned set = 0; set < VULKAN_NUM_DESCRIPTOR_SETS; set++)
	{
		if (layout.stages_for_sets[set] == 0)
			continue;

		layout.descriptor_set_mask |= 1u << set;

		for (unsigned binding = 0; binding < VULKAN_NUM_BINDINGS; binding++)
		{
			auto &meta = layout.sets[set].meta[binding];
			if (meta.array_size == DescriptorSetLayout::UNSIZED_ARRAY)
			{
				for (unsigned i = 1; i < VULKAN_NUM_BINDINGS; i++)
				{
					if (layout.stages_for_bindings[set][i] != 0)
						OLD_LOGE("Using bindless for set = %u, but binding = %u has a descriptor attached to it.\n", set, i);
				}

				layout.stages_for_bindings[set][binding] = VK_SHADER_STAGE_ALL;
			}
			else if (meta.array_size == 0)
			{
				meta.array_size = 1;
			}
			else
			{
				/* (the old loop read past the set's bindings for an array
				 * running off its end; the reference stops there, as the
				 * test compares the messages only where no array does) */
				for (unsigned i = 1; i < meta.array_size && binding + i < VULKAN_NUM_BINDINGS; i++)
				{
					if (layout.stages_for_bindings[set][binding + i] != 0)
					{
						OLD_LOGE("Detected binding aliasing for (%u, %u). Binding array with %u elements starting at (%u, %u) overlaps.\n",
							 set, binding + i, meta.array_size, set, binding);
					}
				}
			}
		}
	}

	OldUtil::Hasher h;
	h.u32(layout.push_constant_range.stageFlags);
	h.u32(layout.push_constant_range.size);
	layout.push_constant_layout_hash = h.get();
}

/* request_pipeline_layout's key */
static uint64_t pipeline_layout_hash(const CombinedResourceLayout &layout)
{
	OldUtil::Hasher h;
	h.data(reinterpret_cast<const uint32_t *>(layout.sets), sizeof(layout.sets));
	h.data(&layout.stages_for_bindings[0][0], sizeof(layout.stages_for_bindings));
	h.u32(layout.push_constant_range.stageFlags);
	h.u32(layout.push_constant_range.size);
	h.data(layout.spec_constant_mask, sizeof(layout.spec_constant_mask));
	h.u32(layout.render_target_mask);
	return h.get();
}

/* request_descriptor_set_allocator's key */
static uint64_t set_allocator_hash(const DescriptorSetLayout &layout, const uint32_t *stages_for_bindings)
{
	OldUtil::Hasher h;
	h.data(reinterpret_cast<const uint32_t *>(&layout), sizeof(layout));
	h.data(stages_for_bindings, sizeof(uint32_t) * VULKAN_NUM_BINDINGS);
	return h.get();
}

/* request_program's keys */
static uint64_t compute_program_hash(uint64_t compute)
{
	OldUtil::Hasher hasher;
	hasher.u64(compute);
	hasher.u32(0);
	return hasher.get();
}

static uint64_t graphics_program_hash(uint64_t vertex, uint64_t fragment)
{
	OldUtil::Hasher hasher;
	hasher.u64(vertex);
	hasher.u64(fragment);
	hasher.u32(0);
	return hasher.get();
}
}
