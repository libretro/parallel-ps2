// draw_is_degenerate as gs_interface.cpp had it at 80d29e0f5 (its dirty-flag
// memo, which stays in C++, taken out), the reference pgs_degenerate_equiv
// checks pgs_util.c against.
#pragma once
#include <stdint.h>
#include "common.h"

namespace pgs_degenerate_reference
{
struct ContextState
{
	Reg64<SCISSORBits> scissor;
	Reg64<TESTBits> test;
	Reg64<FRAMEBits> frame;
	Reg64<ZBUFBits> zbuf;
	Reg64<ALPHABits> alpha;
};
struct DegenerateState
{
	bool degenerate_draw;
};

static bool draw_is_degenerate(Reg64<PRIMBits> &prim, ContextState &ctx)
{
	DegenerateState state_tracker;

	// Degenerate scissor.
	if (ctx.scissor.desc.SCAX0 > ctx.scissor.desc.SCAX1 ||
	    ctx.scissor.desc.SCAY0 > ctx.scissor.desc.SCAY1)
	{
		state_tracker.degenerate_draw = true;
		return true;
	}

	// We never pass the depth test.
	if (ctx.test.desc.ZTE == TESTBits::ZTE_ENABLED && ctx.test.desc.ZTST == TESTBits::ZTST_NEVER)
	{
		state_tracker.degenerate_draw = true;
		return true;
	}

	// We force alpha test to fail, and fail mode is to keep FB contents -> no side effects.
	if (ctx.test.desc.ATE && ctx.test.desc.ATST == ATST_NEVER && ctx.test.desc.AFAIL == AFAIL_KEEP)
	{
		state_tracker.degenerate_draw = true;
		return true;
	}

	// If ATEST_NEVER is used, it functions like a secondary write mask.
	// Compute the effective static write mask, and figure out if we can discard the primitive.
	uint32_t fbmsk = ctx.frame.desc.FBMSK;
	uint32_t zmsk = ctx.zbuf.desc.ZMSK;

	if (ctx.frame.desc.PSM == PSMCT24 || ctx.frame.desc.PSM == PSMZ24)
		fbmsk |= 0xff << 24;

	if (ctx.test.desc.ATE && ctx.test.desc.ATST == ATST_NEVER)
	{
		switch (ctx.test.desc.AFAIL)
		{
		case AFAIL_ZB_ONLY:
			// Only Z is written.
			fbmsk |= UINT32_MAX;
			break;

		case AFAIL_KEEP:
			// Nothing is written. Obvious degenerate draw.
			fbmsk |= UINT32_MAX;
			zmsk |= 1;
			break;

		case AFAIL_FB_ONLY:
			// RGBA is written.
			zmsk |= 1;
			break;

		case AFAIL_RGB_ONLY:
			// RGB is written. A is masked. For 24-bit, A masking is implied.
			fbmsk |= 0xff << 24;
			break;

		default:
			break;
		}
	}

	// Color is effectively masked here, functioning as a noop.
	if (prim.desc.ABE && ctx.alpha.desc.D == BLEND_RGB_DEST && ctx.alpha.desc.A == ctx.alpha.desc.B)
		fbmsk |= 0xffffff;

	// Any write is ignored. PS2 rendering does not have side effects.
	// Undefined ZTE seems to mean ignore depth completely.

	bool read_only_color = fbmsk == UINT32_MAX;
	bool read_only_depth = zmsk || ctx.test.desc.ZTE == TESTBits::ZTE_UNDEFINED;
	state_tracker.degenerate_draw = read_only_color && read_only_depth;
	return state_tracker.degenerate_draw;
}

}
