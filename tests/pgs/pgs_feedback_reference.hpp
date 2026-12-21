/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSInterface::update_color_feedback_state, as it was before
 * pgs_feedback.c (gs/gs_interface.cpp, cut from git), around the members
 * it reads: tests/pgs/pgs_feedback_equiv holds the C to it. The RR5 render
 * texture base is the test's (texture_base), as is whether the draw is
 * depth sensitive; the helpers are pgs_util.c's, which pgs_util_equiv holds
 * to their C++. */
#pragma once
#include <stdint.h>
#include <algorithm>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "pgs_util.h"
#include "shaders/swizzle_utils.h"

namespace RefFeedback
{
using namespace ParallelGS;
static inline uint32_t psm_word_write_mask(uint32_t psm) { return pgs_psm_word_write_mask(psm); }
template <typename T>
static inline uint64_t bits_of(const T &r) { uint64_t b; memcpy(&b, &r, 8); return b; }
static inline void compute_has_potential_feedback(const TEX0Bits &tex0, const CLAMPBits &clamp, const FRAMEBits &frame,
                                                  const ZBUFBits &z, uint32_t pages, bool &color, bool &depth,
                                                  uint32_t base)
{
	int c = 0, d = 0;
	pgs_compute_has_potential_feedback(bits_of(tex0), bits_of(clamp), bits_of(frame), bits_of(z), pages, &c, &d, base);
	color = c != 0;
	depth = d != 0;
}

enum { STATE_DIRTY_FEEDBACK_BIT = 1, STATE_DIRTY_PRIM_TEMPLATE_BIT = 2, STATE_DIRTY_TEX_BIT = 4 };

struct ContextState
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEX1Bits> tex1;
	Reg64<CLAMPBits> clamp;
	Reg64<FRAMEBits> frame;
	Reg64<ZBUFBits> zbuf;
};

struct Interface
{
	struct { Reg64<PRIMBits> prim; } registers;
	ContextState context;
	uint32_t texture_base = 0;
	bool z_sensitive = false;
	struct { bool disable_mipmaps = false; } hacks;
	uint32_t vram_size = 4 * 1024 * 1024;
	struct { uint32_t dirty_flags = 0; } state_tracker;
	struct Instance
	{
		Reg64<FRAMEBits> frame;
		Reg64<ZBUFBits> zbuf;
		bool z_write = false, z_sensitive = false;
	};
	struct
	{
		Instance instances[1];
		uint32_t current_instance = 0;
		bool is_color_feedback = false, is_depth_feedback = false, is_awkward_color_feedback = false;
		bool is_potential_feedback = false, is_potential_channel_shuffle = false;
		struct
		{
			uint32_t base_page = 0, page_width_log2 = 0, page_height_log2 = 0, page_stride = 0, width_bias = 0,
			         max_safe_page = 0;
		} potential_feedback;
	} render_pass;
	typedef Instance RenderPassStateInstance;

	bool get_and_clear_dirty_flag(uint32_t flag)
	{
		bool set = (state_tracker.dirty_flags & flag) != 0;
		state_tracker.dirty_flags &= ~flag;
		return set;
	}
	bool state_is_z_sensitive() const { return z_sensitive; }

void update_color_feedback_state()
	{
		if (!get_and_clear_dirty_flag(STATE_DIRTY_FEEDBACK_BIT))
		{
			// If we're in feedback, we have to recheck state every draw. We expect that anyway
			// since FB will likely have to be flushed every draw ...
			if (render_pass.is_color_feedback || render_pass.is_depth_feedback)
				state_tracker.dirty_flags |= STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT;
			return;
		}

		Reg64<PRIMBits> &prim = registers.prim;
		ContextState &ctx = context;
		RenderPassStateInstance &inst = render_pass.instances[render_pass.current_instance];

		render_pass.is_color_feedback = false;
		render_pass.is_depth_feedback = false;
		render_pass.is_awkward_color_feedback = false;
		render_pass.is_potential_feedback = false;
		render_pass.is_potential_channel_shuffle = false;

		if (!prim.desc.TME)
			return;

		// Mip-mapping is too weird to deal with.
		if (ctx.tex1.desc.has_mipmap() && !hacks.disable_mipmaps)
			return;

		uint32_t tbp0 = uint32_t(texture_base);
		uint32_t tex_psm = uint32_t(ctx.tex0.desc.PSM);

		if (ctx.frame.desc.PSM == tex_psm &&
		    (tex_psm == PSMCT16 || tex_psm == PSMCT16S || tex_psm == PSMZ16 || tex_psm == PSMZ16S))
		{
			render_pass.is_potential_channel_shuffle = true;
		}

		// A game might use REGION_CLAMP to align the effective "base pointer" of the texture to the frame buffer.
		if (!is_palette_format(tex_psm))
		{
			if (ctx.clamp.desc.WMS == CLAMPBits::REGION_CLAMP && ctx.clamp.desc.MINU != 0)
				tbp0 += PGS_BLOCKS_PER_PAGE * (uint32_t(ctx.clamp.desc.MINU) >> get_data_structure(tex_psm).page_width_log2);
			if (ctx.clamp.desc.WMT == CLAMPBits::REGION_CLAMP && ctx.clamp.desc.MINV != 0)
				tbp0 += PGS_BLOCKS_PER_PAGE * uint32_t(ctx.tex0.desc.TBW) * (uint32_t(ctx.clamp.desc.MINV) >> get_data_structure(tex_psm).page_height_log2);
		}

		const bool equal_address_color = tbp0 == ctx.frame.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE;
		// Only consider feedbacks if we're actually Z sensitive, i.e. there is a depth buffer to read in the first place.
		const bool equal_address_depth = tbp0 == ctx.zbuf.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE &&
		                                 (inst.z_sensitive || state_is_z_sensitive());

		if (equal_address_color)
		{
			if (swizzle_compat_key(tex_psm) != swizzle_compat_key(ctx.frame.desc.PSM) ||
			    uint32_t(ctx.tex0.desc.TBW) != ctx.frame.desc.FBW)
			{
				// If we have overlapping address, but the swizzling format is off, this is pure mayhem, and we force-disable caching.
				// It makes zero sense to try anything reasonable here.
				render_pass.is_color_feedback = true;
				render_pass.is_awkward_color_feedback = true;
				return;
			}
		}

		if (equal_address_depth)
		{
			if (swizzle_compat_key(tex_psm) != swizzle_compat_key(ctx.zbuf.desc.PSM | ZBUFBits::PSM_MSB) ||
			    uint32_t(ctx.tex0.desc.TBW) != ctx.frame.desc.FBW)
			{
				// Mayhem. We don't really care unless there is content in the wild that relies on this to work well.
				return;
			}
		}

		if (ctx.clamp.desc.WMS == CLAMPBits::REGION_REPEAT || ctx.clamp.desc.WMT == CLAMPBits::REGION_REPEAT)
		{
			// Anything repeat region is too messy.
			return;
		}

		// Check for potential feedback case.
		if (!equal_address_color && !equal_address_depth)
		{
			// If TBP < FBP we may still have a potential feedback caused by game using randomly large TW/TH
			// and not using REGION_CLAMP properly. E.g. a 1024x1024 texture with 32-bit will cover the entirety of VRAM.
			// The end of a texture may straddle into the frame buffer
			// even if game never intends to actually sample from that region.
			// In this case, there's no reasonable way it will work, so try to clamp the page rect to avoid false hazards.
			// This will break if game actually intended to sample like this, but it seems extremely unlikely in practice.
			// TODO: A more proper solution is to do analysis of UV bb per draw when we're in the "potential feedback" case.

			bool is_potential_color_feedback = false;
			bool is_potential_depth_feedback = false;
			compute_has_potential_feedback(ctx.tex0.desc, ctx.clamp.desc,
			                               ctx.frame.desc, ctx.zbuf.desc,
			                               vram_size / PGS_PAGE_ALIGNMENT_BYTES,
			                               is_potential_color_feedback, is_potential_depth_feedback,
			                               texture_base);

			bool existing_z_write = inst.z_write;
			if (existing_z_write)
			{
				// Only accept existing Z writes in the render pass if we keep appending to it,
				// i.e. there are no FB pointer changes. Otherwise, we may falsely consider it a feedback.
				existing_z_write = inst.frame.desc.compat_for_memory(ctx.frame.desc, vram_size) &&
				                   inst.zbuf.desc.compat_for_memory(ctx.zbuf.desc, vram_size);
			}

			// Cannot rely on existing_z_write fully since this is called before we commit Z-state.
			bool has_z_write = existing_z_write || (state_is_z_sensitive() && ctx.zbuf.desc.ZMSK == 0);

			uint32_t tex_write_mask = psm_word_write_mask(tex_psm);
			uint32_t fb_write_mask = psm_word_write_mask(inst.frame.desc.PSM);
			uint32_t z_write_mask = psm_word_write_mask(inst.zbuf.desc.PSM);

			// If aliasing with 8H and 24, that is fine.
			if ((tex_write_mask & fb_write_mask) == 0)
				is_potential_color_feedback = false;
			if ((tex_write_mask & z_write_mask) == 0 || !has_z_write)
				is_potential_depth_feedback = false;

			render_pass.is_potential_feedback = is_potential_color_feedback || is_potential_depth_feedback;

			if (render_pass.is_potential_feedback)
			{
				LocalDataStructure layout = get_data_structure(ctx.tex0.desc.PSM);

				render_pass.potential_feedback.base_page = uint32_t(texture_base) / PGS_BLOCKS_PER_PAGE;
				render_pass.potential_feedback.page_width_log2 = layout.page_width_log2;
				render_pass.potential_feedback.page_height_log2 = layout.page_height_log2;
				render_pass.potential_feedback.page_stride = ctx.tex0.desc.TBW;
				if (ctx.tex0.desc.PSM == PSMT4 || ctx.tex0.desc.PSM == PSMT8)
					render_pass.potential_feedback.page_stride >>= 1;
				// Potential straddle.
				render_pass.potential_feedback.width_bias = (texture_base & (PGS_BLOCKS_PER_PAGE - 1)) != 0 ? 1 : 0;

				uint32_t num_safe_pages = UINT32_MAX;
				if (is_potential_color_feedback)
				{
					uint32_t safe_color_pages = ctx.frame.desc.page(vram_size) - render_pass.potential_feedback.base_page;
					safe_color_pages &= vram_size / PGS_PAGE_ALIGNMENT_BYTES - 1;
					num_safe_pages = std::min<uint32_t>(num_safe_pages, safe_color_pages);
				}

				if (is_potential_depth_feedback)
				{
					uint32_t safe_depth_pages = ctx.zbuf.desc.page(vram_size) - render_pass.potential_feedback.base_page;
					safe_depth_pages &= vram_size / PGS_PAGE_ALIGNMENT_BYTES - 1;
					num_safe_pages = std::min<uint32_t>(num_safe_pages, safe_depth_pages);
				}

				if (render_pass.potential_feedback.width_bias >= num_safe_pages)
					render_pass.is_potential_feedback = false;
				else
					render_pass.potential_feedback.max_safe_page = num_safe_pages - 1u - render_pass.potential_feedback.width_bias;
			}
		}
		else
		{
			// If we're in proper feedback, we have to recheck state every draw, since texture state depends on per-primitive UVs.
			render_pass.is_color_feedback = equal_address_color &&
			                                (psm_word_write_mask(tex_psm) & psm_word_write_mask(ctx.frame.desc.PSM)) != 0;
			render_pass.is_depth_feedback = equal_address_depth &&
			                                (psm_word_write_mask(tex_psm) & psm_word_write_mask(ctx.zbuf.desc.PSM)) != 0;

			state_tracker.dirty_flags |= STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT;
		}
	}
};
}
