/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSInterface::texture_page_rects_read_uv and state_is_z_sensitive before
 * pgs_texture_uv_page_rect and pgs_state_is_z_sensitive
 * (gs/gs_interface.cpp, cut from git), around stand-ins for what they
 * read. tests/pgs/pgs_tex_reads_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "pgs_util.h"
#include "shaders/swizzle_utils.h"

namespace RefTexReads
{
using namespace ParallelGS;
typedef pgs_page_rect PageRect;
struct ContextState { Reg64<TEX0Bits> tex0; Reg64<TESTBits> test; Reg64<ZBUFBits> zbuf; };
struct Iface
{
	struct { Reg64<PRIMBits> prim; } registers;
	ContextState ctx[2];
	unsigned field_display_width;
	/* (the base RR5's patch gives the texture: the test's) */
	uint32_t base;
	uint32_t rr5_render_texture_base(uint64_t, unsigned) const { return base; }
	ContextState &rendering_context(uint32_t c) { return ctx[c]; }
	const ContextState &rendering_context(uint32_t c) const { return ctx[c]; }
	int read_full;
	PageRect read;
	int read_marked;
	void texture_page_rects_read_full() { read_full = 1; }
	struct Tracker { Iface *self; void mark_texture_read(const PageRect &r) { self->read = r; self->read_marked = 1; } } tracker;

	void texture_page_rects_read_uv(const ivec4 &uv_bb)
	{
		Reg64<PRIMBits> &prim = registers.prim;
		ContextState &ctx = rendering_context(prim.desc.CTXT);
		const uint32_t psm = uint32_t(ctx.tex0.desc.PSM);
		LocalDataStructure layout = get_data_structure(psm);

		uint32_t stride = uint32_t(ctx.tex0.desc.TBW);
		if (psm == PSMT4 || psm == PSMT8)
			stride >>= 1;
		if (stride == 0 || uv_bb.x < 0 || uv_bb.y < 0)
		{
			texture_page_rects_read_full();
			return;
		}

		uint32_t min_x = uint32_t(uv_bb.x) >> layout.page_width_log2;
		uint32_t min_y = uint32_t(uv_bb.y) >> layout.page_height_log2;
		uint32_t max_x = uint32_t(uv_bb.z) >> layout.page_width_log2;
		uint32_t max_y = uint32_t(uv_bb.w) >> layout.page_height_log2;

		PageRect rect = {};
		rect.base_page = uint32_t(rr5_render_texture_base(ctx.tex0.bits, field_display_width)) / PGS_BLOCKS_PER_PAGE + min_y * stride + min_x;
		// A base that is not page aligned straddles one more page.
		rect.page_width = max_x - min_x + 1 + ((rr5_render_texture_base(ctx.tex0.bits, field_display_width) & (PGS_BLOCKS_PER_PAGE - 1)) != 0 ? 1 : 0);
		rect.page_height = max_y - min_y + 1;
		rect.page_stride = stride;
		rect.block_mask = UINT32_MAX;
		rect.write_mask = UINT32_MAX;

		tracker.mark_texture_read(rect);
	}

	bool state_is_z_sensitive() const
	{
		const Reg64<PRIMBits> &prim = registers.prim;
		const ContextState &ctx = rendering_context(prim.desc.CTXT);

		if (ctx.test.desc.ZTE == TESTBits::ZTE_ENABLED)
		{
			// We need to read depth.
			if (ctx.test.desc.has_z_test())
				return true;

			bool implied_z_mask = ctx.test.desc.ATE != 0 &&
			                      ctx.test.desc.ATST == ATST_NEVER &&
			                      ctx.test.desc.AFAIL != AFAIL_ZB_ONLY;

			// We need to write depth.
			// ZTST_NEVER will trigger degenerate draw and won't hit this path.
			if (!implied_z_mask && ctx.zbuf.desc.ZMSK == 0)
				return true;
		}

		return false;
	}

};
}
