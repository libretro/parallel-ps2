/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer's hierarchical binning choice and dispatch_binning's shared
 * memory and blend demotion as they were before pgs_hierarchical_binning,
 * pgs_binning_shared_1024 and pgs_binning_blend_demote
 * (gs/gs_renderer.cpp, cut from git), on stand-ins for the device and
 * command buffer. tests/pgs/pgs_binning_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include <assert.h>
#include "common.h"
#include "shaders/data_structures.h"

namespace RefBinning
{
using namespace ParallelGS;
namespace Util
{
inline uint32_t next_pow2(uint32_t v)
{
	v--;
	v |= v >> 16;
	v |= v >> 8;
	v |= v >> 4;
	v |= v >> 2;
	v |= v >> 1;
	return v + 1;
}
}
struct Limits { uint32_t maxComputeWorkGroupInvocations; };
struct Device
{
	struct { struct { uint32_t subgroupSize; } vk11_props; } features;
	struct { Limits limits; } props;
	const decltype(features) &get_device_features() const { return features; }
	const decltype(props) &get_gpu_properties() const { return props; }
};
struct Cmd { uint32_t spec4 = 0; void set_specialization_constant(uint32_t i, uint32_t v) { if (i == 4) spec4 = v; } };
struct RenderPass { bool allow_blend_demote; const StateVector *states; uint32_t num_states; };

static uint32_t target(const Device *device, uint32_t num_primitives, uint32_t coarse_tiles_width,
                       uint32_t coarse_tiles_height)
{
	// Only bother for large number of primitives.
	// Simpler full-screen blit passes and similar should just use the simplified flat binner.
	if (num_primitives < 256)
		return 1;

	// Small resolution, we won't really be able to go wide anyway.
	if (coarse_tiles_width <= 4 || coarse_tiles_height <= 4)
		return 1;

	uint32_t target_binning = num_primitives < 4096 ? 2 : 4;
	uint32_t maximum_invocations = device->get_device_features().vk11_props.subgroupSize * target_binning * target_binning;

	// Make sure that we can support the worst case size of the workgroup.
	while (maximum_invocations > device->get_gpu_properties().limits.maxComputeWorkGroupInvocations)
	{
		maximum_invocations /= 4;
		target_binning /= 2;
	}

	assert(target_binning > 0);

	return target_binning;
}

static void binning(Cmd &cmd, const RenderPass &rp, uint32_t hier_binning, uint32_t num_primitives,
                    uint32_t &budget)
{
	bool allow_blend_demote = false;
	constexpr uint32_t BlendDemoteBudget = 32;

	if (rp.allow_blend_demote)
	{
		allow_blend_demote = true;
		for (uint32_t i = 0; i < rp.num_states && allow_blend_demote; i++)
			if ((rp.states[i].blend_mode & BLEND_MODE_ABE_BIT) == 0)
				allow_blend_demote = false;
	}

	if (hier_binning > 1)
	{
		// Hierarchical binning is a bit more special.
		// Use POT sized shared memory to not have too many shader variants.
		// We mostly just want to avoid swarming the GPU with large LDS buffers for mid-sized render passes.
		uint32_t clamped_num_primitives = Util::next_pow2(num_primitives);
		uint32_t clamped_num_primitives_1024 = (clamped_num_primitives + 1023u) / 1024u;
		cmd.set_specialization_constant(4, clamped_num_primitives_1024);
	}
	else
	{
		cmd.set_specialization_constant(4, 1u);
	}

	budget = allow_blend_demote ? BlendDemoteBudget : 0;
}
}
