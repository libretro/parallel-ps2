/* SPDX-License-Identifier: LGPL-3.0+ */
/* The middle of GSInterface::drawing_kick_append as it was before
 * pgs_prim_raster.h (gs/gs_interface.cpp, cut from git): the scissor, the
 * primitive's pixel box, its shape's state bits, the wrap past the frame
 * buffer's width and the render pass box it grows, around stand-ins for
 * what they read. tests/pgs/pgs_prim_raster_equiv holds the header to it. */
#pragma once
#include <stdint.h>
#include <algorithm>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"
#include "pgs_vertex_kernels.h"

namespace RefPrimRaster
{
using namespace ParallelGS;
enum { STATE_DIRTY_SCISSOR_BIT = 1 };
struct ContextState { Reg64<SCISSORBits> scissor; Reg64<FRAMEBits> frame; };
struct Instance { ivec4 bb; uint32_t fb_page_width_log2, fb_page_height_log2; };
struct Interface
{
	struct {
		ivec2 scissor_lo, scissor_hi;
		int scissor_hi_x_fb;
		bool can_fb_wraparound;
		bool field_aware_rendering;
		uint32_t current_instance;
	} render_pass = {};
	struct { uint32_t dirty_flags = 0; } state_tracker;
	struct { Reg64<PRIMBits> prim; } registers;
	uint32_t sampling_rate_y_log2 = 0;

	bool get_and_clear_dirty_flag(uint32_t f)
	{
		bool r = (state_tracker.dirty_flags & f) != 0;
		state_tracker.dirty_flags &= ~f;
		return r;
	}

	/* the box; false where the original returned */
	bool box(VertexPosition *pos, unsigned num_vertices, bool is_line, ContextState &ctx,
	         ivec2 &pre_snap_lo_out, ivec2 &pre_snap_hi_out, ivec4 &bb_out)
	{
		ivec2 lo_pos, hi_pos;
		pgs_pair_min_max3(&pos[0].pos, &pos[1].pos, &pos[2].pos,
		                  num_vertices == 3 ? 1 : 0, &lo_pos, &hi_pos);

		ivec2 pre_snap_lo = lo_pos;
		ivec2 pre_snap_hi = hi_pos;

		hi_pos.x -= 1; hi_pos.y -= 1;
		// Tighten the bounding box according to top-left raster rules.
		if (!render_pass.field_aware_rendering)
		{
			const int32_t snap = (1 << int(PGS_SUBPIXEL_BITS - sampling_rate_y_log2)) - 1;
			lo_pos.x += snap; lo_pos.y += snap;
		}

		lo_pos.x >>= int(PGS_SUBPIXEL_BITS); lo_pos.y >>= int(PGS_SUBPIXEL_BITS);
		hi_pos.x >>= int(PGS_SUBPIXEL_BITS); hi_pos.y >>= int(PGS_SUBPIXEL_BITS);

		// We implement lines as a parallelogram which expand X or Y by +/- 0.5
		// pixel or 1.0 pixel depending on AA1 mode.
		// Triangle AA1 is very similar to line AA since it's modelled as line AA on edges,
		// creating some kind of "feathered" rasterization.
		if (is_line || registers.prim.desc.enables_aa1())
		{
			lo_pos.x -= 1; lo_pos.y -= 1;
			hi_pos.x += 1; hi_pos.y += 1;
		}

		if (get_and_clear_dirty_flag(STATE_DIRTY_SCISSOR_BIT))
		{
			ivec2 sci_lo = { int32_t(ctx.scissor.desc.SCAX0), int32_t(ctx.scissor.desc.SCAY0) };
			ivec2 sci_hi = { int32_t(ctx.scissor.desc.SCAX1), int32_t(ctx.scissor.desc.SCAY1) };
			// This is somewhat dubious, but there's no logical reason to render outside one page's worth of width
			// when using FBW = 0 for whatever reason. Duplicating page writes would wreak havoc.
			render_pass.scissor_lo = sci_lo;
			render_pass.scissor_hi = sci_hi;
			int fbw_deduced_width = std::max<int>(1, int(ctx.frame.desc.FBW)) * PGS_BUFFER_WIDTH_SCALE;
			render_pass.scissor_hi_x_fb = std::min<int>(sci_hi.x, fbw_deduced_width - 1);
			render_pass.can_fb_wraparound = ctx.frame.desc.FBW != 0 && render_pass.scissor_hi_x_fb < render_pass.scissor_hi.x;
		}

		pgs_pair_clamp(&render_pass.scissor_lo, &render_pass.scissor_hi, &lo_pos, &hi_pos);
		ivec4 bb = { lo_pos.x, lo_pos.y, hi_pos.x, hi_pos.y };

		// Check for degenerate BB. Can happen if primitive is clipped away completely by scissor.
		if (bb.z < bb.x || bb.w < bb.y)
		{
			return false;
		}


		pre_snap_lo_out = pre_snap_lo;
		pre_snap_hi_out = pre_snap_hi;
		bb_out = bb;
		return true;
	}

	uint32_t shape(uint32_t state, bool quad, bool field_line, bool field_point, bool is_line, unsigned num_vertices)
	{
		PrimitiveAttribute prim_attr = {};
		prim_attr.state = state;
		if (quad || field_line || field_point)
		{
			prim_attr.state |= 1u << STATE_BIT_PARALLELOGRAM;
			prim_attr.state |= 1u << STATE_BIT_SPRITE;
			prim_attr.state |= 1u << STATE_BIT_SNAP_RASTER;
			prim_attr.state |= 1u << STATE_BIT_SNAP_ATTRIBUTE;
			prim_attr.state &= ~(1u << STATE_BIT_MULTISAMPLE);
		}
		else if (is_line)
		{
			prim_attr.state |= 1u << STATE_BIT_PARALLELOGRAM;
			prim_attr.state |= 1u << STATE_BIT_LINE;
			// Lines always have less than full coverage, if using AA1, never write Z.
			if ((prim_attr.state & (1u << STATE_BIT_MULTISAMPLE)) != 0)
				prim_attr.state &= ~(1u << STATE_BIT_Z_WRITE);
		}

		if (num_vertices == 1)
		{
			// Don't interpolate anything.
			prim_attr.state |= 1u << STATE_BIT_FIX;
			// Don't think we can reasonably upscale a point. Games can rely on the rounding to generate an exact pixel.
			prim_attr.state |= 1u << STATE_BIT_SNAP_RASTER;
			prim_attr.state |= 1u << STATE_BIT_SNAP_ATTRIBUTE;
		}

		prim_attr.state |= render_pass.current_instance << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;


		return prim_attr.state;
	}

	/* the wrap; false where the original returned */
	bool wrap(ivec4 &bb, VertexPosition *pos, unsigned num_vertices, ContextState &ctx, Instance &fb_instance)
	{
		if (render_pass.can_fb_wraparound && bb.x > render_pass.scissor_hi_x_fb)
		{
			// Esoteric edge case where a game is attempting to render beyond the width of the frame buffer.
			// What would happen in this case is a wraparound effect where it appears
			// as-if the primitives render on the next page in Y direction instead.
			// The simplest possible fix is to just fix-up the coordinates here.
			// This isn't technically correct in scenarios where there is partial wraparound on the framebuffer's edge,
			// but that would lead to absolute nonsense outcomes and there are no known cases of that happening.

			// Shift the primitive in place, and hope for the best.
			int x_offset = -int(ctx.frame.desc.FBW << fb_instance.fb_page_width_log2);
			int y_offset = int(1u << fb_instance.fb_page_height_log2);

			// It's overwhelmingly likely to resolve in one iteration,
			// so don't bother trying to be cute with integer divisions.
			while (bb.x > render_pass.scissor_hi_x_fb)
			{
				bb.x += x_offset;
				bb.y += y_offset;
				bb.z += x_offset;
				bb.w += y_offset;

				for (uint32_t i = 0; i < num_vertices; i++)
				{
					pos[i].pos.x += x_offset * (1 << PGS_SUBPIXEL_BITS);
					pos[i].pos.y += y_offset * (1 << PGS_SUBPIXEL_BITS);
				}
			}

			bb.z = std::min<int>(bb.z, render_pass.scissor_hi_x_fb);
			bb.x = std::max<int>(bb.x, 0);

			if (bb.z < bb.x)
			{
				return false;
			}
		}
		else if (render_pass.can_fb_wraparound)
		{
			bb.z = std::min<int>(bb.z, render_pass.scissor_hi_x_fb);
		}


		return true;
	}

	bool grow(ivec4 &current_bb, const ivec4 &bb)
	{
		bool rp_expands = false;
		if (bb.x < current_bb.x) { rp_expands = true; current_bb.x = bb.x; }
		if (bb.y < current_bb.y) { rp_expands = true; current_bb.y = bb.y; }
		if (bb.z > current_bb.z) { rp_expands = true; current_bb.z = bb.z; }
		if (bb.w > current_bb.w) { rp_expands = true; current_bb.w = bb.w; }


		return rp_expands;
	}
};
}
