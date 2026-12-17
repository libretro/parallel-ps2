// Granite's Util::Hasher (util/hash.hpp) and the command buffer's
// update_hash_compute_pipeline / update_hash_graphics_pipeline, as they
// were at 416cc2d8d, in their own namespace: the reference tests/granitehash
// checks hash.h and pipeline_hash.c against. The compile state is a
// stand-in with the fields the two read.
#pragma once
#include <stdint.h>
#include <string>

namespace OldUtil
{
using Hash = uint64_t;

class Hasher
{
public:
	explicit Hasher(Hash h_)
		: h(h_)
	{
	}

	Hasher() = default;

	template <typename T>
	inline void data(const T *data_, size_t size)
	{
		size /= sizeof(*data_);
		for (size_t i = 0; i < size; i++)
			h = (h * 0x100000001b3ull) ^ data_[i];
	}

	inline void u32(uint32_t value)
	{
		h = (h * 0x100000001b3ull) ^ value;
	}

	inline void s32(int32_t value)
	{
		u32(uint32_t(value));
	}

	inline void u64(uint64_t value)
	{
		u32(value & 0xffffffffu);
		u32(value >> 32);
	}

	template <typename T>
	inline void pointer(T *ptr)
	{
		u64(reinterpret_cast<uintptr_t>(ptr));
	}

	inline Hash get() const
	{
		return h;
	}

private:
	Hash h = 0xcbf29ce484222325ull;
};
}

#include <vulkan/vulkan_core.h>
namespace OldHash
{
/* (Granite's util/bitops.hpp for_each_bit, gone from Granite) */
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
union PipelineState
{
	struct
	{
		uint32_t blend_enable : 1;
		uint32_t src_color_blend : 5;
		uint32_t dst_color_blend : 5;
		uint32_t color_blend_op : 3;
		uint32_t src_alpha_blend : 5;
		uint32_t dst_alpha_blend : 5;
		uint32_t alpha_blend_op : 3;
		uint32_t dynamic_blend_constants : 1;
		uint32_t subgroup_control_size : 1;
		uint32_t subgroup_full_group : 1;
		uint32_t padding0 : 2;
		uint32_t subgroup_minimum_size_log2 : 3;
		uint32_t subgroup_maximum_size_log2 : 3;
		uint32_t padding1 : 26;
		uint32_t write_mask;
	} state;
	uint32_t words[3];
};
struct PotentialState
{
	float blend_constants[4];
	uint32_t spec_constants[8];
	uint8_t spec_constant_mask;
};
struct Hashed
{
	uint64_t hash;
	uint64_t get_hash() const { return hash; }
};
struct ResourceLayoutStub { uint32_t combined_spec_constant_mask; };
struct LayoutStub : Hashed
{
	ResourceLayoutStub layout;
	const ResourceLayoutStub &get_resource_layout() const { return layout; }
};
struct DeferredPipelineCompile
{
	const Hashed *program;
	const LayoutStub *layout;
	const Hashed *compatible_render_pass;
	PipelineState static_state;
	PotentialState potential_static_state;
	uint32_t subgroup_size_tag;
	uint64_t hash;
};
static inline uint32_t get_combined_spec_constant_mask(const DeferredPipelineCompile &compile)
{
	return compile.potential_static_state.spec_constant_mask;
}
static void update_hash_compute_pipeline(DeferredPipelineCompile &compile)
{
	OldUtil::Hasher h;
	h.u64(compile.program->get_hash());
	h.u64(compile.layout->get_hash());

	// Spec constants.
	auto &layout = compile.layout->get_resource_layout();
	uint32_t combined_spec_constant = layout.combined_spec_constant_mask;
	combined_spec_constant &= get_combined_spec_constant_mask(compile);
	h.u32(combined_spec_constant);
	for_each_bit(combined_spec_constant, [&](uint32_t bit) {
		h.u32(compile.potential_static_state.spec_constants[bit]);
	});

	if (compile.static_state.state.subgroup_control_size)
	{
		h.s32(1);
		h.u32(compile.static_state.state.subgroup_minimum_size_log2);
		h.u32(compile.static_state.state.subgroup_maximum_size_log2);
		h.u32(compile.static_state.state.subgroup_full_group);
		// Required for Fossilize since we don't know exactly how to lower these requirements to a PSO
		// without knowing some device state.
		h.u32(compile.subgroup_size_tag);
	}
	else
		h.s32(0);

	compile.hash = h.get();
}

static void update_hash_graphics_pipeline(DeferredPipelineCompile &compile)
{
	OldUtil::Hasher h;
	auto &layout = compile.layout->get_resource_layout();

	h.u64(compile.compatible_render_pass->get_hash());
	h.u64(compile.program->get_hash());
	h.u64(compile.layout->get_hash());
	h.data(compile.static_state.words, sizeof(compile.static_state.words));

	if (compile.static_state.state.blend_enable && !compile.static_state.state.dynamic_blend_constants)
	{
		const auto needs_blend_constant = [](VkBlendFactor factor) {
			return factor == VK_BLEND_FACTOR_CONSTANT_COLOR || factor == VK_BLEND_FACTOR_CONSTANT_ALPHA;
		};
		bool b0 = needs_blend_constant(static_cast<VkBlendFactor>(compile.static_state.state.src_color_blend));
		bool b1 = needs_blend_constant(static_cast<VkBlendFactor>(compile.static_state.state.src_alpha_blend));
		bool b2 = needs_blend_constant(static_cast<VkBlendFactor>(compile.static_state.state.dst_color_blend));
		bool b3 = needs_blend_constant(static_cast<VkBlendFactor>(compile.static_state.state.dst_alpha_blend));
		if (b0 || b1 || b2 || b3)
			h.data(reinterpret_cast<const uint32_t *>(compile.potential_static_state.blend_constants),
			       sizeof(compile.potential_static_state.blend_constants));
	}

	// Spec constants.
	uint32_t combined_spec_constant = layout.combined_spec_constant_mask;
	combined_spec_constant &= get_combined_spec_constant_mask(compile);
	h.u32(combined_spec_constant);
	for_each_bit(combined_spec_constant, [&](uint32_t bit) {
		h.u32(compile.potential_static_state.spec_constants[bit]);
	});

	compile.hash = h.get();
}

}
