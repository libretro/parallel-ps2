/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::flush_rendering's split of a multi-instance render pass as
 * it was before pgs_instance_next_run and pgs_instance_ranges
 * (gs/gs_renderer.cpp, cut from git), the instance flushes and barriers
 * logged. tests/pgs/pgs_instance_runs_equiv holds the C to it. */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "common.h"
#include "shaders/data_structures.h"

namespace RefInstanceRuns
{
using namespace ParallelGS;
static constexpr uint32_t MaxRenderPassInstances = 8;
enum { VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT };
struct Log
{
	std::vector<std::string> events;
	void barrier(int, int, int, int) { events.push_back("barrier"); }
};
namespace Util
{
template <typename F> static void for_each_bit(uint32_t v, const F &f)
{
	while (v)
	{
		uint32_t bit = 0;
		while (!(v & (1u << bit)))
			bit++;
		f(bit);
		v &= ~(1u << bit);
	}
}
}
struct RenderPass { uint32_t num_primitives, num_instances; };

static std::vector<std::string> run(const RenderPass &rp, PrimitiveAttribute *prims, const uint8_t *hazard_mask,
                                    bool has_hazards)
{
	Log cmd;
	struct { PrimitiveAttribute *prim; } buffers = { prims };
	auto flush_rendering = [&](const RenderPass &, uint32_t inst, uint32_t base, uint32_t count) {
		char b[64];
		snprintf(b, sizeof(b), "flush %u %u %u", inst, base, count);
		cmd.events.push_back(b);
	};
	{
		{
			if (has_hazards)
			{
				uint32_t active_instances = 0;
				uint32_t active_hazards = 0;
				uint32_t base_primitive = 0;

				for (uint32_t prim = 0; prim < rp.num_primitives; prim++)
				{
					uint32_t instance = (buffers.prim[prim].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
					                    ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

					if (active_hazards & (1u << instance))
					{
						// We have a hazard. Need to flush now. These can run in parallel.
						Util::for_each_bit(active_instances, [&](uint32_t bit)
						{
							flush_rendering(rp, bit, base_primitive, prim - base_primitive);
						});

						cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
						            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
						            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

						base_primitive = prim;
						active_instances = 0;
						active_hazards = 0;
					}

					active_instances |= 1u << instance;
					active_hazards |= hazard_mask[instance];
				}

				// Flush the rest now.
				Util::for_each_bit(active_instances, [&](uint32_t bit)
				{
					flush_rendering(rp, bit, base_primitive, rp.num_primitives - base_primitive);
				});
			}
			else
			{
				// This really matters if we need to deal with workarounds of any kind like Color/Z aliasing.
				// Compute effective stepping range.

				uint32_t prim_lo[MaxRenderPassInstances];
				uint32_t prim_hi[MaxRenderPassInstances];

				for (uint32_t i = 0; i < rp.num_instances; i++)
				{
					prim_lo[i] = UINT32_MAX;
					prim_hi[i] = 0;
				}

				for (uint32_t prim = 0; prim < rp.num_primitives; prim++)
				{
					uint32_t instance = (buffers.prim[prim].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
					                    ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

					if (prim_lo[instance] == UINT32_MAX)
						prim_lo[instance] = prim;
					prim_hi[instance] = prim;
				}

				for (uint32_t i = 0; i < rp.num_instances; i++)
					if (prim_lo[i] != UINT32_MAX)
						flush_rendering(rp, i, prim_lo[i], prim_hi[i] - prim_lo[i] + 1);
			}
				}
	}
	return cmd.events;
}
}
