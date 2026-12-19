/* The old C++ command buffer's pipeline state and its setters and keys,
 * from git (command_buffer.hpp / .cpp before cmdbuf.c and
 * pipeline_compile.c), on a stand-in for the command buffer. */
#pragma once
#include <string.h>
#include "pipeline_hash.h"
#include "object_cache.h"

namespace Old
{
#define BLEND_FACTOR_BITS 5
#define BLEND_OP_BITS 3
/* Every pass draws a triangle strip, culling nothing, into colour alone:
 * blend, write mask and subgroup control are all a pipeline varies by. */
union PipelineState {
	struct
	{
		// Word 0, tightly packed.
		uint32_t blend_enable : 1;
		uint32_t src_color_blend : BLEND_FACTOR_BITS;
		uint32_t dst_color_blend : BLEND_FACTOR_BITS;
		uint32_t color_blend_op : BLEND_OP_BITS;
		uint32_t src_alpha_blend : BLEND_FACTOR_BITS;
		uint32_t dst_alpha_blend : BLEND_FACTOR_BITS;
		uint32_t alpha_blend_op : BLEND_OP_BITS;
		/* Blend constants are dynamic state, set by
		 * set_dynamic_blend_constants: not part of the pipeline. */
		uint32_t dynamic_blend_constants : 1;
		uint32_t subgroup_control_size : 1;
		uint32_t subgroup_full_group : 1;
		uint32_t padding0 : 2;

		// Word 1, tightly packed.
		uint32_t subgroup_minimum_size_log2 : 3;
		uint32_t subgroup_maximum_size_log2 : 3;
		uint32_t padding1 : 26;

		// Word 2
		uint32_t write_mask;
	} state;
	uint32_t words[3];
};

struct PotentialState
{
	float blend_constants[4];
	uint32_t spec_constants[GRANITE_NUM_USER_SPEC_CONSTANTS];
	uint8_t spec_constant_mask;
};


struct DeferredPipelineCompile
{
	granite_program *program;
	const granite_layout *layout;
	const granite_cached_render_pass *compatible_render_pass;
	PipelineState static_state;
	PotentialState potential_static_state;
	uint64_t hash;
	VkPipelineCache cache;
	uint32_t subgroup_size_tag;
};

enum { DIRTY_STATIC = GRANITE_DIRTY_STATIC_STATE_BIT, DIRTY_BLEND_CONSTANTS = GRANITE_DIRTY_BLEND_CONSTANTS_BIT };

struct Cmd
{
	DeferredPipelineCompile pipeline_state = {};
	struct { uint32_t dirty; float blend_constants[4]; } draw_state = {};
	void set_dirty(uint32_t f) { draw_state.dirty |= f; }

#define SET_STATIC_STATE(value) do { if (pipeline_state.static_state.state.value != value) { pipeline_state.static_state.state.value = value; set_dirty(DIRTY_STATIC); } } while (0)
#define SET_POTENTIALLY_STATIC_STATE(value) do { if (pipeline_state.potential_static_state.value != value) { pipeline_state.potential_static_state.value = value; set_dirty(DIRTY_STATIC); } } while (0)
#define SET_DYNAMIC_STATE(state, flags) do { if (draw_state.state != state) { draw_state.state = state; set_dirty(flags); } } while (0)
	void set_blend_enable(bool blend_enable) { SET_STATIC_STATE(blend_enable); }
	void set_blend_factors(VkBlendFactor src_color_blend, VkBlendFactor src_alpha_blend, VkBlendFactor dst_color_blend,
	                       VkBlendFactor dst_alpha_blend)
	{
		SET_STATIC_STATE(src_color_blend); SET_STATIC_STATE(dst_color_blend);
		SET_STATIC_STATE(src_alpha_blend); SET_STATIC_STATE(dst_alpha_blend);
	}
	void set_blend_op(VkBlendOp color_blend_op, VkBlendOp alpha_blend_op)
	{
		SET_STATIC_STATE(color_blend_op); SET_STATIC_STATE(alpha_blend_op);
	}
	void set_specialization_constant_mask(uint32_t spec_constant_mask) { SET_POTENTIALLY_STATIC_STATE(spec_constant_mask); }
	template <typename T> void set_specialization_constant(unsigned index, const T &value)
	{
		if (memcmp(&pipeline_state.potential_static_state.spec_constants[index], &value, sizeof(value)))
		{
			memcpy(&pipeline_state.potential_static_state.spec_constants[index], &value, sizeof(value));
			if (pipeline_state.potential_static_state.spec_constant_mask & (1u << index))
				set_dirty(DIRTY_STATIC);
		}
	}
	void enable_subgroup_size_control(bool subgroup_control_size) { SET_STATIC_STATE(subgroup_control_size); }
	void set_subgroup_size_log2(bool subgroup_full_group, uint8_t subgroup_minimum_size_log2, uint8_t subgroup_maximum_size_log2)
	{
		SET_STATIC_STATE(subgroup_full_group); SET_STATIC_STATE(subgroup_minimum_size_log2);
		SET_STATIC_STATE(subgroup_maximum_size_log2);
	}
	void set_dynamic_blend_constants(const float blend_constants[4])
	{
		if (!pipeline_state.static_state.state.dynamic_blend_constants)
		{
			pipeline_state.static_state.state.dynamic_blend_constants = 1;
			set_dirty(DIRTY_STATIC);
		}
		SET_DYNAMIC_STATE(blend_constants[0], DIRTY_BLEND_CONSTANTS);
		SET_DYNAMIC_STATE(blend_constants[1], DIRTY_BLEND_CONSTANTS);
		SET_DYNAMIC_STATE(blend_constants[2], DIRTY_BLEND_CONSTANTS);
		SET_DYNAMIC_STATE(blend_constants[3], DIRTY_BLEND_CONSTANTS);
	}
	void set_opaque_sprite_state()
	{
		auto &state = pipeline_state.static_state.state;
		memset(&state, 0, sizeof(state));
		pipeline_state.static_state.state.write_mask = ~0u;
		set_dirty(DIRTY_STATIC);
	}
};

static void update_hash_compute_pipeline(DeferredPipelineCompile &compile)
{
	const auto &state = compile.static_state.state;
	compile.hash = granite_compute_pipeline_hash(
			compile.program->hash, compile.layout->hash,
			compile.layout->layout.combined_spec_constant_mask & compile.potential_static_state.spec_constant_mask,
			compile.potential_static_state.spec_constants, state.subgroup_control_size,
			state.subgroup_minimum_size_log2, state.subgroup_maximum_size_log2, state.subgroup_full_group,
			compile.subgroup_size_tag);
}

static void update_hash_graphics_pipeline(DeferredPipelineCompile &compile)
{
	const auto &state = compile.static_state.state;
	compile.hash = granite_graphics_pipeline_hash(
			compile.compatible_render_pass->hash, compile.program->hash, compile.layout->hash,
			compile.static_state.words, sizeof(compile.static_state.words), state.blend_enable,
			state.dynamic_blend_constants, state.src_color_blend, state.src_alpha_blend, state.dst_color_blend,
			state.dst_alpha_blend, compile.potential_static_state.blend_constants,
			compile.layout->layout.combined_spec_constant_mask & compile.potential_static_state.spec_constant_mask,
			compile.potential_static_state.spec_constants);
}
}
