/* SPDX-License-Identifier: LGPL-3.0+ */
/* The mip levels and TEX1 of GSInterface::drawing_kick_update_texture
 * before pgs_texture_upload_levels and pgs_texture_upload_tex1
 * (gs/gs_interface.cpp, cut from git), around stand-ins for what they
 * read. tests/pgs/pgs_texture_levels_equiv holds the C to it. */
#pragma once
#include <stdint.h>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"

namespace RefTexLevels
{
using namespace ParallelGS;
struct TextureDescriptor
{
	Reg64<TEX1Bits> tex1;
	Reg64<MIPTBPBits> miptbp1_3, miptbp4_6;
	struct { uint32_t levels; } rect;
};
struct ContextState { Reg64<MIPTBPBits> miptbl_1_3, miptbl_4_6; };
struct StateTracker { struct { struct { uint32_t base, stride; } levels[7]; } tex; };

static void levels(TextureDescriptor &desc, const ContextState &ctx, StateTracker &state_tracker)
{
	if (desc.rect.levels >= 2)
	{
		desc.miptbp1_3.desc.TBP1 = state_tracker.tex.levels[1].base = ctx.miptbl_1_3.desc.TBP1;
		desc.miptbp1_3.desc.TBW1 = state_tracker.tex.levels[1].stride = ctx.miptbl_1_3.desc.TBW1;
	}

	if (desc.rect.levels >= 3)
	{
		desc.miptbp1_3.desc.TBP2 = state_tracker.tex.levels[2].base = ctx.miptbl_1_3.desc.TBP2;
		desc.miptbp1_3.desc.TBW2 = state_tracker.tex.levels[2].stride = ctx.miptbl_1_3.desc.TBW2;
	}

	if (desc.rect.levels >= 4)
	{
		desc.miptbp1_3.desc.TBP3 = state_tracker.tex.levels[3].base = ctx.miptbl_1_3.desc.TBP3;
		desc.miptbp1_3.desc.TBW3 = state_tracker.tex.levels[3].stride = ctx.miptbl_1_3.desc.TBW3;
	}

	if (desc.rect.levels >= 5)
	{
		desc.miptbp4_6.desc.TBP1 = state_tracker.tex.levels[4].base = ctx.miptbl_4_6.desc.TBP1;
		desc.miptbp4_6.desc.TBW1 = state_tracker.tex.levels[4].stride = ctx.miptbl_4_6.desc.TBW1;
	}

	if (desc.rect.levels >= 6)
	{
		desc.miptbp4_6.desc.TBP2 = state_tracker.tex.levels[5].base = ctx.miptbl_4_6.desc.TBP2;
		desc.miptbp4_6.desc.TBW2 = state_tracker.tex.levels[5].stride = ctx.miptbl_4_6.desc.TBW2;
	}

	if (desc.rect.levels >= 7)
	{
		desc.miptbp4_6.desc.TBP3 = state_tracker.tex.levels[6].base = ctx.miptbl_4_6.desc.TBP3;
		desc.miptbp4_6.desc.TBW3 = state_tracker.tex.levels[6].stride = ctx.miptbl_4_6.desc.TBW3;
	}

	// Only affects shading.
	desc.tex1.desc.LCM = 0;
	desc.tex1.desc.MMAG = 0;
	desc.tex1.desc.MMIN = 0;
	desc.tex1.desc.MTBA = 0;
	desc.tex1.desc.L = 0;
	desc.tex1.desc.K = 0;
}
}
