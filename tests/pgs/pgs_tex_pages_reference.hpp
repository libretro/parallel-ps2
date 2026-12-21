/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSInterface::texture_page_rects_read_region and update_texture_page_rects
 * before pgs_texture_region_page_rect and pgs_texture_level_page_rects
 * (gs/gs_interface.cpp, cut from git), around stand-ins for what they
 * read. tests/pgs/pgs_tex_pages_equiv holds the C to them. */
#pragma once
#include <assert.h>
#include <stdint.h>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "pgs_util.h"

namespace RefTexPages
{
using namespace ParallelGS;
typedef pgs_page_rect PageRect;
static inline PageRect compute_page_rect(uint32_t base_256, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                                         uint32_t row_length_64, uint32_t psm)
{
	return pgs_compute_page_rect(base_256, x, y, width, height, row_length_64, psm);
}
enum { STATE_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT = 1 };
struct ContextState { Reg64<TEX0Bits> tex0; };
struct TexRect { uint32_t x, y, width, height, levels; };
struct Iface
{
	struct { Reg64<PRIMBits> prim; } registers;
	ContextState ctx[2];
	unsigned field_display_width;
	uint32_t base;
	uint32_t rr5_render_texture_base(uint64_t, unsigned) const { return base; }
	ContextState &rendering_context(uint32_t c) { return ctx[c]; }
	struct { bool is_potential_feedback; pgs_potential_feedback potential_feedback; } render_pass;
	struct StateTracker
	{
		struct StateTrackerTexture
		{
			PageRect page_rects[7];
			TexRect rect;
			struct { uint32_t base; uint32_t stride; } levels[7];
		} tex;
	} state_tracker;
	uint32_t dirty;
	bool get_and_clear_dirty_flag(uint32_t bit) { const bool d = (dirty & bit) != 0; dirty &= ~bit; return d; }
	PageRect read;
	int read_marked;
	struct Tracker { Iface *self; void mark_texture_read(const PageRect &r) { self->read = r; self->read_marked = 1; } } tracker;

	void texture_page_rects_read_region(const ivec4 &uv_bb)
	{
		Reg64<PRIMBits> &prim = registers.prim;
		ContextState &ctx = rendering_context(prim.desc.CTXT);

		assert(render_pass.is_potential_feedback);
		pgs_potential_feedback &feedback = render_pass.potential_feedback;

		assert(state_tracker.tex.rect.levels == 1);
		uint32_t tex_base_page = uint32_t(rr5_render_texture_base(ctx.tex0.bits, field_display_width)) / PGS_BLOCKS_PER_PAGE;

		assert(uv_bb.z >= 0);
		assert(uv_bb.w >= 0);
		uint32_t max_page_x = uint32_t(uv_bb.z) >> feedback.page_width_log2;
		uint32_t max_page_y = uint32_t(uv_bb.w) >> feedback.page_height_log2;

		if (!get_and_clear_dirty_flag(STATE_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT))
		{
			// Don't have to loop over all pages if we know we won't collide.
			// It's only safe to skip the page traversal if we have checked once already
			// and frame buffer pointer isn't stale.
			if (max_page_x + max_page_y * feedback.page_stride <= feedback.max_safe_page)
				return;
		}

		// Clamp the hazard region so we don't falsely invalidate the texture.
		PageRect rect = {};
		rect.base_page = tex_base_page;
		rect.page_width = max_page_x + 1 + feedback.width_bias;
		rect.page_height = max_page_y + 1;
		rect.page_stride = feedback.page_stride;
		rect.block_mask = UINT32_MAX;
		rect.write_mask = UINT32_MAX;

		tracker.mark_texture_read(rect);
	}

	void update_texture_page_rects()
	{
		Reg64<PRIMBits> &prim = registers.prim;
		ContextState &ctx = rendering_context(prim.desc.CTXT);
		uint32_t psm = uint32_t(ctx.tex0.desc.PSM);
		StateTracker::StateTrackerTexture &tex = state_tracker.tex;

		// Mark that we're starting a read. This will check for any hazards and flush render pass if need be.
		for (uint32_t level = 0; level < tex.rect.levels; level++)
		{
			tex.page_rects[level] = compute_page_rect(
					tex.levels[level].base,
					tex.rect.x >> level,
					tex.rect.y >> level,
					tex.rect.width >> level,
					tex.rect.height >> level,
					tex.levels[level].stride,
					psm);
		}
	}

};
}
