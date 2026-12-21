/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::emit_copy_vram's work items as they were before
 * pgs_copy_workgroups and pgs_copy_work_items (gs/gs_renderer.cpp, cut
 * from git), on a stand-in command buffer recording each dispatch's
 * items. tests/pgs/pgs_copy_items_equiv holds the C to it. */
#pragma once
#include <stdint.h>
#include <algorithm>
#include <vector>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"

namespace RefCopyItems
{
using namespace ParallelGS;
struct CopyDescriptor { Reg64<TRXREGBits> trxreg; };
struct Pending { CopyDescriptor copy; };
struct Cmd
{
	std::vector<std::vector<uvec4>> dispatched;
	std::vector<uvec4> current;
	template <typename T> T *allocate_typed_constant_data(uint32_t, uint32_t, uint32_t n)
	{
		current.assign(n, uvec4{ 0xdeadu, 0xdeadu, 0xdeadu, 0xdeadu });
		return current.data();
	}
	void dispatch(uint32_t n, uint32_t, uint32_t)
	{
		dispatched.push_back(std::vector<uvec4>(current.begin(), current.begin() + n));
	}
};

static void emit(Cmd &cmd, const Pending *pending_copies, const uint32_t *dispatch_order, uint32_t num_dispatches)
{
	uint32_t max_wgs = 0;
	for (uint32_t i = 0; i < num_dispatches; i++)
	{
		const CopyDescriptor &desc = pending_copies[dispatch_order[i]].copy;
		max_wgs += ((desc.trxreg.desc.RRW + 7) / 8) * ((desc.trxreg.desc.RRH + 7) / 8);
	}

	constexpr uint32_t MaxWorkgroups = 4096;
	uvec4 *work_items = cmd.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
	uint32_t num_wgs = 0;
	for (uint32_t i = 0; i < num_dispatches; i++)
	{
		const CopyDescriptor &desc = pending_copies[dispatch_order[i]].copy;
		uint32_t wgs_x = (desc.trxreg.desc.RRW + 7) / 8;
		uint32_t wgs_y = (desc.trxreg.desc.RRH + 7) / 8;
		for (uint32_t y = 0; y < wgs_y; y++)
		{
			for (uint32_t x = 0; x < wgs_x; x++)
			{
				if (num_wgs == MaxWorkgroups)
				{
					cmd.dispatch(num_wgs, 1, 1);
					max_wgs -= num_wgs;
					work_items = cmd.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
					num_wgs = 0;
				}
				work_items[num_wgs++] = uvec4{ x, y, dispatch_order[i], 0u };
			}
		}
	}

	if (num_wgs)
		cmd.dispatch(num_wgs, 1, 1);
}
}
