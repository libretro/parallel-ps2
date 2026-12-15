/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::kick_compilation_tasks's VRAM copy, upload and binning
 * variant loops as they were before pgs_copy_variants,
 * pgs_upload_variants and pgs_binning_variants (gs/gs_renderer.cpp, cut
 * from git), on a stand-in command buffer recording each extracted
 * pipeline's program, subgroup setup and constants.
 * tests/pgs/pgs_prebuild_lists_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include <vector>
#include "common.h"
#include "shaders/data_structures.h"

namespace RefPrebuildLists
{
using namespace ParallelGS;
#define VRAM_COPY_SOURCE_DYNAMIC 0xffffffffu
static constexpr uint32_t PageSize = 8 * 1024;
namespace Vulkan { struct Program { uint32_t id; }; }
struct Record { uint32_t program, subgroup, spec[8]; };
struct Deferred { Record r; };
struct Cmd
{
	Record cur = {};
	void set_program(Vulkan::Program *p) { cur.program = p->id; }
	void set_specialization_constant(uint32_t i, uint32_t v) { cur.spec[i] = v; }
	void extract_pipeline_state(Deferred &d) { d.r = cur; }
};
struct Tasks
{
	std::vector<Record> *all;
	void push_back(const Deferred &d) { all->push_back(d.r); }
};

static std::vector<Record> copies(uint32_t vram_size, bool super_sample)
{
	std::vector<Record> all;
	Tasks small_tasks = { &all };
	Cmd c;
	Cmd *cmd = &c;
	Deferred deferred;
	auto can_potentially_super_sample = [&]() { return super_sample; };
		struct CopyFormat { uint32_t wg_size, psm; };
		static const CopyFormat formats[] = {
			{ 64, PSMCT32 },
			{ 64, PSMCT24 },
			{ 64, PSMCT16 },
			{ 64, PSMCT16S },
			{ 64, PSMZ32 },
			{ 64, PSMZ24 },
			{ 64, PSMZ16 },
			{ 64, PSMZ16S },
			{ 64, PSMT8 },
			{ 64, PSMT8H },
			{ 64, PSMT4HH },
			{ 64, PSMT4HL },
			{ 32, PSMT4 },
			{ 64, PSMT4 },
		};

		/* (each with the state the dispatch sets in full; waited for, as
		 * the first frames upload and copy. A host transfer and a copy's
		 * first pass are keyed on the destination's format alone, a copy
		 * between two formats draws with the source format the
		 * descriptor's while its own is built; a readback is no copy.) */
		static const uint32_t directions[] = { HOST_TO_LOCAL, LOCAL_TO_LOCAL };


		cmd->set_specialization_constant(3, vram_size - 1);
		cmd->set_specialization_constant(5, uint32_t(can_potentially_super_sample()));

		for (const uint32_t &direction : directions)
		{
			cmd->set_specialization_constant(4, direction);
			for (const CopyFormat &format : formats)
			{
				cmd->set_specialization_constant(0, format.wg_size);
				cmd->set_specialization_constant(1, format.psm);
				cmd->set_specialization_constant(2, format.psm);

				for (unsigned prepare_only = 0; prepare_only < 2; prepare_only++)
				{
					cmd->set_specialization_constant(6, prepare_only);
					cmd->extract_pipeline_state(deferred);
					small_tasks.push_back(deferred);
				}
				if (direction == LOCAL_TO_LOCAL)
				{
					cmd->set_specialization_constant(1, VRAM_COPY_SOURCE_DYNAMIC);
					cmd->set_specialization_constant(6, 0);
					cmd->extract_pipeline_state(deferred);
					small_tasks.push_back(deferred);
				}
			}
		}

	return all;
}

static std::vector<Record> uploads(uint32_t vram_size)
{
	std::vector<Record> all;
	Tasks small_tasks = { &all };
	Cmd c;
	Cmd *cmd = &c;
	Deferred deferred;
	Vulkan::Program p0 = { 0 }, p1 = { 1 };
	Vulkan::Program *upload_programs[2] = { &p0, &p1 };
		struct UploadFormat { uint32_t psm; uint32_t cpsm; };
		static const UploadFormat formats[] = {
			{ PSMCT32, 0 },
			{ PSMCT24, 0 },
			{ PSMCT16, 0 },
			{ PSMCT16S, 0 },
			{ PSMZ32, 0 },
			{ PSMZ24, 0 },
			{ PSMZ16, 0 },
			{ PSMZ16S, 0 },
			{ PSMT8, PSMCT32 },
			{ PSMT8, PSMCT16 },
			{ PSMT8H, PSMCT32 },
			{ PSMT8H, PSMCT16 },
			{ PSMT4, PSMCT32 },
			{ PSMT4, PSMCT16 },
			{ PSMT4HH, PSMCT32 },
			{ PSMT4HH, PSMCT16 },
			{ PSMT4HL, PSMCT32 },
			{ PSMT4HL, PSMCT16 },
		};

		const uint32_t vram_masks[] = { PageSize - 1, vram_size - 1 };

		for (const UploadFormat &format : formats)
		{
			cmd->set_specialization_constant(0, format.psm);
			cmd->set_specialization_constant(2, format.cpsm);

			for (uint32_t mask : vram_masks)
			{
				cmd->set_specialization_constant(1, mask);
				for (Vulkan::Program *prog : upload_programs)
				{
					unsigned indirection;
					cmd->set_program(prog);
					for (indirection = 0; indirection < 2; indirection++)
					{
						cmd->set_specialization_constant(3, uint32_t(indirection));
						cmd->extract_pipeline_state(deferred);
						small_tasks.push_back(deferred);
					}
				}
			}
		}

	return all;
}

static std::vector<Record> binning()
{
	std::vector<Record> all;
	Tasks small_tasks = { &all };
	Cmd c;
	Cmd *cmd = &c;
	Deferred deferred;
	auto set_hierarchical_binning_subgroup_config = [&](Cmd &k, uint32_t hier) { k.cur.subgroup = hier; };
		for (uint32_t hier_binning_size = 1; hier_binning_size <= 4; hier_binning_size *= 2)
		{
			for (uint32_t sampling_rate_non_zero = 0; sampling_rate_non_zero < 2; sampling_rate_non_zero++)
			{
				for (uint32_t prim_size = 1; prim_size <= 64; prim_size *= 2)
				{
					if (prim_size != 1 && hier_binning_size == 1)
						continue;

					set_hierarchical_binning_subgroup_config(*cmd, hier_binning_size);
					cmd->set_specialization_constant(2, sampling_rate_non_zero);
					cmd->set_specialization_constant(3, hier_binning_size);
					cmd->set_specialization_constant(4, prim_size);

					for (uint32_t feedback = 0; feedback < 2; feedback++)
					{
						cmd->set_specialization_constant(1, feedback);
						cmd->extract_pipeline_state(deferred);
						small_tasks.push_back(deferred);
					}
				}
			}
		}

	return all;
}
}
