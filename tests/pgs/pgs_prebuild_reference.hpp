/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::kick_compilation_tasks's ubershader variants as they were
 * before pgs_ubershader_variants (gs/gs_renderer.cpp, cut from git), on a
 * stand-in command buffer recording the specialisation constants each
 * pipeline was extracted with. tests/pgs/pgs_prebuild_equiv holds the C
 * to it. */
#pragma once
#include <stdint.h>
#include <vector>
#include "common.h"
#include "shaders/data_structures.h"
#include "shaders/swizzle_utils.h"

namespace RefPrebuild
{
using namespace ParallelGS;
struct Variant { uint32_t spec[8]; bool small; };
struct Deferred { uint32_t spec[8]; };
struct Cmd
{
	uint32_t spec[8] = {};
	void set_specialization_constant(uint32_t i, uint32_t v) { spec[i] = v; }
	void extract_pipeline_state(Deferred &d) { for (int i = 0; i < 8; i++) d.spec[i] = spec[i]; }
};
struct Tasks
{
	std::vector<Variant> *all;
	bool small;
	void push_back(const Deferred &d)
	{
		Variant v;
		for (int i = 0; i < 8; i++)
			v.spec[i] = d.spec[i];
		v.small = small;
		all->push_back(v);
	}
};

static std::vector<Variant> run(uint32_t sample_x, uint32_t sample_y, uint32_t vram_size, bool super_sample)
{
	std::vector<Variant> all;
	Tasks tasks = { &all, false }, small_tasks = { &all, true };
	Cmd cmd_storage;
	Cmd *cmd = &cmd_storage;
	Deferred deferred = {};
	struct { uint32_t sample_x, sample_y; } rate = { sample_x, sample_y }, *rates = &rate;
	auto can_potentially_super_sample = [&]() { return super_sample; };
		static const uint32_t variant_flags[] = {
			0,
			VARIANT_FLAG_HAS_AA1_BIT,
			VARIANT_FLAG_HAS_SCANMSK_BIT,
			VARIANT_FLAG_HAS_AA1_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
			VARIANT_FLAG_FEEDBACK_BIT,
			VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_AA1_BIT,
			VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
			VARIANT_FLAG_FEEDBACK_BIT | VARIANT_FLAG_HAS_AA1_BIT | VARIANT_FLAG_HAS_SCANMSK_BIT,
		};

		// Prime all common combinations.
		struct PrimeFormat { uint32_t color_psm, depth_psm; };
		static const PrimeFormat formats[] = {
			{ PSMCT24, PSMZ24 },
			{ PSMCT32, PSMZ24 },
			{ PSMCT16S, PSMZ24 },
			{ PSMCT24, PSMZ16S },
			{ PSMCT32, PSMZ16S },
			{ PSMCT16S, PSMZ16S },
			{ PSMCT24, UINT32_MAX },
			{ PSMCT32, UINT32_MAX },
			{ PSMCT16S, UINT32_MAX },
			{ PSMZ24, UINT32_MAX },
			{ PSMZ32, UINT32_MAX },
			{ PSMZ16S, UINT32_MAX },
			{ PSMZ16, UINT32_MAX },
		};

		struct PrimeFeedback { uint32_t feedback_psm, feedback_cpsm; };
		static const PrimeFeedback feedbacks[] = {
			{ PSMCT32, 0 },
			{ PSMCT24, 0 },
			{ PSMCT16S, 0 },
			{ PSMT4HL, PSMCT32 },
			{ PSMT4HL, PSMCT16 },
			{ PSMT4HH, PSMCT32 },
			{ PSMT4HH, PSMCT16 },
			{ PSMT8H, PSMCT32 },
			{ PSMT8H, PSMCT16 },
		};

			for (const PrimeFormat &format : formats)
			{
				for (const uint32_t &flags : variant_flags)
				{
					for (const PrimeFeedback &feedback : feedbacks)
					{
						if ((flags & VARIANT_FLAG_FEEDBACK_BIT) != 0)
						{
							if (swizzle_compat_key(feedback.feedback_psm) != swizzle_compat_key(format.color_psm))
								continue;
						}
						else if (feedback.feedback_psm != 0 || feedback.feedback_cpsm != 0)
							continue;

						cmd->set_specialization_constant(0, rates->sample_x);
						cmd->set_specialization_constant(1, rates->sample_y);
						cmd->set_specialization_constant(2, format.color_psm);
						cmd->set_specialization_constant(3, format.depth_psm);
						cmd->set_specialization_constant(4, vram_size - 1);
						cmd->set_specialization_constant(6, feedback.feedback_psm);
						cmd->set_specialization_constant(7, feedback.feedback_cpsm);

						uint32_t active_flags =
								flags | (rates->sample_y ? VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT : 0);
						cmd->set_specialization_constant(5, active_flags);
						cmd->extract_pipeline_state(deferred);
						/* (the plain variants, which nearly every draw
						 * takes, are waited for) */
						if (flags == 0)
							small_tasks.push_back(deferred);
						else
							tasks.push_back(deferred);

						if (rates->sample_y != 0)
						{
							active_flags |= VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT;
							cmd->set_specialization_constant(5, active_flags);
							cmd->extract_pipeline_state(deferred);
							if (flags == 0)
								small_tasks.push_back(deferred);
							else
								tasks.push_back(deferred);

							/* The same pass's single-sample dispatch: the
							 * native rate, with the pass's subgroup size. */
							cmd->set_specialization_constant(0, 0);
							cmd->set_specialization_constant(1, 0);
							for (unsigned array = 0; array < 2; array++)
							{
								cmd->set_specialization_constant(5, flags | VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT |
								                                    (array ? VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT : 0));
								cmd->extract_pipeline_state(deferred);
								if (flags == 0)
									small_tasks.push_back(deferred);
								else
									tasks.push_back(deferred);
							}
						}

						if (rates->sample_x == 0 && rates->sample_y == 0 && can_potentially_super_sample())
						{
							cmd->set_specialization_constant(
								5, flags | VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT);
							cmd->extract_pipeline_state(deferred);
							if (flags == 0)
								small_tasks.push_back(deferred);
							else
								tasks.push_back(deferred);
						}
					}
				}
			}

	return all;
}
}
