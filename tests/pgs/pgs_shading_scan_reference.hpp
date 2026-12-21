/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::dispatch_shading's FB/Z alias scan and variant flags as
 * they were before pgs_shading_alias_scan and pgs_shading_variant_flags
 * (gs/gs_renderer.cpp, cut from git), on stand-ins for the pass.
 * tests/pgs/pgs_shading_scan_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"

namespace RefShadingScan
{
using namespace ParallelGS;
struct Frame { uint32_t page; uint32_t page_of(uint32_t) const { return page; } };
struct Instance { bool z_sensitive; uint32_t frame_page, z_page; };
struct RenderPass
{
	enum Feedback { None, Color, Depth };
	bool has_aa1, has_scanmsk;
	Feedback feedback_mode;
};
struct Out { uint32_t variant_flags, first, last_single, last_z; bool single; };

static Out run(const RenderPass &rp, const Instance &inst, PrimitiveAttribute *prim, uint32_t base_primitive,
               uint32_t num_primitives, uint32_t instance, bool super_sample, bool bound_texture_has_array)
{
	struct { PrimitiveAttribute *prim; } buffers = { prim };
	auto can_potentially_super_sample = [&]() { return super_sample; };
	const uint32_t vram_size = 0;
	(void)vram_size;
	uint32_t variant_flags = 0;

	bool fb_z_alias = inst.z_sensitive && inst.frame_page == inst.z_page;
	uint32_t first_primitive_index_z_sensitive = UINT32_MAX;
	uint32_t last_primitive_index_single_step = 0;
	uint32_t last_primitive_index_z_sensitive = 0;
	bool single_primitive_step = false;

	if (fb_z_alias)
	{
		for (uint32_t i = 0; i < num_primitives; i++)
		{
			uint32_t &state = buffers.prim[base_primitive + i].state;

			uint32_t prim_instance = (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
			                         ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

			if (prim_instance != instance)
				continue;

			// If we have duelling color and Z write we're in deep trouble, so have to fall back
			// to single primitive stepping.
			if ((state & (1u << STATE_BIT_Z_WRITE)) != 0)
			{
				single_primitive_step = true;
				last_primitive_index_single_step = i;
			}

			if ((state & ((1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE))) != 0)
			{
				if (first_primitive_index_z_sensitive == UINT32_MAX)
					first_primitive_index_z_sensitive = i;
				last_primitive_index_z_sensitive = i;
			}
		}
	}

	if (rp.has_aa1)
		variant_flags |= VARIANT_FLAG_HAS_AA1_BIT;
	if (rp.has_scanmsk)
		variant_flags |= VARIANT_FLAG_HAS_SCANMSK_BIT;

	if (first_primitive_index_z_sensitive != UINT32_MAX)
		variant_flags |= VARIANT_FLAG_HAS_PRIMITIVE_RANGE_BIT;

	if (rp.feedback_mode != RenderPass::Feedback::None)
	{
		variant_flags |= VARIANT_FLAG_FEEDBACK_BIT;
		if (rp.feedback_mode == RenderPass::Feedback::Depth)
			variant_flags |= VARIANT_FLAG_FEEDBACK_DEPTH_BIT;
	}
	else
	{
	}

	if (can_potentially_super_sample())
		variant_flags |= VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT;

	if (bound_texture_has_array)
		variant_flags |= VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT;

	Out out = { variant_flags, first_primitive_index_z_sensitive, last_primitive_index_single_step,
	            last_primitive_index_z_sensitive, single_primitive_step };
	return out;
}
}
