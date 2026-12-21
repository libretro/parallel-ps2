/* SPDX-License-Identifier: LGPL-3.0+ */
/* The middle of GSInterface::drawing_kick_update_texture as it was before
 * pgs_texture_policy.c (gs/gs_interface.cpp, cut from git): how a draw's
 * texture is cached and the CLAMP and TEX1 it is keyed on, around
 * stand-ins for what it reads. tests/pgs/pgs_texture_policy_equiv holds the
 * C to it. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <algorithm>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/swizzle_utils.h"

namespace RefTexPolicy
{
using namespace ParallelGS;
enum class FBFeedbackMode { None = 0, Pixel = 1, Sliced = 2, BypassHazards = 3 };
struct TextureDescriptor
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEX1Bits> tex1;
	Reg64<CLAMPBits> clamp;
};
struct ContextState { Reg64<FRAMEBits> frame; };
struct Interface
{
	struct { bool current_primitive_is_channel_shuffle = false, last_triangle_is_parallelogram_candidate = false,
	         is_potential_feedback = false; } render_pass;
	struct { bool disable_mipmaps = false; } hacks;

	void policy(FBFeedbackMode feedback_mode, const Reg64<PRIMBits> &prim, const ContextState &ctx,
	            TextureDescriptor &desc, const ivec4 &uv_bb, const ivec4 &bb, uint32_t psm,
	            bool &long_term_out, bool &track_out)
	{
	// As a general rule we should cache a texture long term which allows us to track COPY hazards properly,
		// but in feedback scenarios where there is overlap between
		// the UV BB and rendering BB, we temporarily suspend hazard tracking until we can prove a well-defined
		// rendering pattern where render region and sampling region is disjoint.
		bool long_term_cache_texture = true;
		// Not cached long term, but the pages it samples are checked for this
		// pass's writes (texture_page_rects_read_uv).
		bool track_source_pages = false;

		if (feedback_mode == FBFeedbackMode::Sliced)
		{
			// If game explicitly clamps the rect to a small region, it's likely doing well-defined feedbacks.
			// E.g. Tales of Abyss main menu ping-pong blurs.
			// This code is quite flawed, and I'm not sure what the correct solution is yet.
			if (PRIMType(prim.desc.PRIM) == PRIMType::Sprite)
			{
				// If game is using sprites, it's more likely than not it's doing explicit mip blurs, etc, so cache those.
				// The main problem we always want to avoid is heavy random triangle soup geometry that does feedback.
				long_term_cache_texture = !render_pass.current_primitive_is_channel_shuffle;

				// Very crude heuristic. Some games have full-screen warping effects where
				// they intend to render small sprites at a bias. If we force hazards in this case, performance collapses.
				// Very strange not to use triangles here, but this heuristic should pick up these cases.
				// For geniune mip-mapping scenarios, FBW will likely not be large (>= 256 pixels),
				// and tiny primitives are likely not used.
				if (long_term_cache_texture &&
				    ctx.frame.desc.FBW >= 4 &&
				    uv_bb.z - uv_bb.x < 16 && uv_bb.w - uv_bb.y < 16 &&
				    bb.z - bb.x < 16 && bb.w - bb.y < 16)
				{
					// If the BB and UV_BB are very far part, over a page's worth, we are probably relying on proper feedback
					// and not a simple warp effect.
					ivec4 hazard_bb = {
						std::max<int>(uv_bb.x, bb.x),
							std::max<int>(uv_bb.y, bb.y),
							std::min<int>(uv_bb.z, bb.z),
							std::min<int>(uv_bb.w, bb.w) };

					long_term_cache_texture = (hazard_bb.z + 64 < hazard_bb.x) || (hazard_bb.w + 64 < hazard_bb.y);

					// A sprite sampling 32 or more pixels clear of where it draws is
					// not a warp sampling at a bias, but a chain reading what an
					// earlier sprite wrote (a downsample, a blur ping-pong): the GS
					// reads that write. Its own pages are checked, so the pass ends
					// only when they were written in it, and warps, sampling a few
					// pixels away, keep the copy from before the pass.
					if (!long_term_cache_texture)
					{
						int gap = std::max<int>(std::max<int>(uv_bb.x - bb.z, bb.x - uv_bb.z),
						                        std::max<int>(uv_bb.y - bb.w, bb.y - uv_bb.w));
						track_source_pages = gap >= 32;
					}
				}

				if (long_term_cache_texture && desc.tex1.desc.MMAG)
				{
					// Check case for in-place blur. If a texture is being sampled at a very tiny bias with linear filter, assume
					// the game is abusing some texcache behavior to make it work somehow, or at least look okay.
					// It tends to look very broken, especially when using SSAA textures.
					int u_offset = std::abs(uv_bb.x - bb.x);
					int v_offset = std::abs(uv_bb.y - bb.y);
					/* For linear filter, UV bb is generally 2 extra pixels;
					 * fewer on an axis sampled on texel centres, or at the
					 * texture's edge. The bias is a few taps. */
					int u_extra = (uv_bb.z - uv_bb.x) - (bb.z - bb.x);
					int v_extra = (uv_bb.w - uv_bb.y) - (bb.w - bb.y);

					if (u_offset <= 4 && v_offset <= 4 &&
					    u_extra >= 0 && u_extra <= 2 && v_extra >= 0 && v_extra <= 2)
						long_term_cache_texture = false;
				}
			}
			else if (desc.clamp.desc.WMS == CLAMPBits::REGION_CLAMP && desc.clamp.desc.WMT == CLAMPBits::REGION_CLAMP)
			{
				ivec4 clamped_uv_bb = {
						int(desc.clamp.desc.MINU),
						int(desc.clamp.desc.MINV),
						int(desc.clamp.desc.MAXU),
						int(desc.clamp.desc.MAXV) };

				ivec4 hazard_bb = {
						std::max<int>(clamped_uv_bb.x, bb.x),
						std::max<int>(clamped_uv_bb.y, bb.y),
						std::min<int>(clamped_uv_bb.z, bb.z),
						std::min<int>(clamped_uv_bb.w, bb.w) };

				long_term_cache_texture = hazard_bb.x > hazard_bb.z || hazard_bb.y > hazard_bb.w;
			}
			else
			{
				if (render_pass.last_triangle_is_parallelogram_candidate)
				{
					// Questionable heuristic. If it looks like we're going to be rendering sprites, be a bit more aggressive.
					ivec4 hazard_bb = {
						std::max<int>(uv_bb.x, bb.x),
							std::max<int>(uv_bb.y, bb.y),
							std::min<int>(uv_bb.z, bb.z),
							std::min<int>(uv_bb.w, bb.w) };

					long_term_cache_texture = hazard_bb.x > hazard_bb.z || hazard_bb.y > hazard_bb.w;
				}
				else
				{
					// Questionable, but it seems almost impossible to do this correctly and fast.
					// Need to emulate the PS2 texture cache exactly, which is just insane.
					// This should be fine in most cases.
					long_term_cache_texture = false;
				}
			}
		}
		else if (feedback_mode == FBFeedbackMode::BypassHazards)
		{
			// Only hold this texture for the duration of the render pass.
			long_term_cache_texture = false;
		}

		uint32_t TW = uint32_t(desc.tex0.desc.TW);
		uint32_t TH = uint32_t(desc.tex0.desc.TH);
		uint32_t width = 1u << TW;
		uint32_t height = 1u << TH;

		auto page_height = get_data_structure(psm).page_height;

		if (render_pass.is_potential_feedback &&
		    width > uint32_t(desc.tex0.desc.TBW) * PGS_BUFFER_WIDTH_SCALE &&
		    desc.tex0.desc.TBW != 0 &&
		    height > page_height)
		{
			// Speculate that we can clamp the image region.
			// This is mostly a performance workaround, especially when using SSAA textures.
			// Only do this if height is large enough that stride is even meaningful.
			if (desc.clamp.desc.WMS == CLAMPBits::CLAMP || desc.clamp.desc.WMS == CLAMPBits::REPEAT)
			{
				desc.clamp.desc.WMS = CLAMPBits::REGION_CLAMP;
				desc.clamp.desc.MINU = 0;
				desc.clamp.desc.MAXU = uint32_t(desc.tex0.desc.TBW * PGS_BUFFER_WIDTH_SCALE) - 1;
			}
			else if (desc.clamp.desc.WMS == CLAMPBits::REGION_CLAMP)
			{
				desc.clamp.desc.MINU = std::min<uint32_t>(desc.clamp.desc.MINU, desc.tex0.desc.TBW * PGS_BUFFER_WIDTH_SCALE - 1);
				desc.clamp.desc.MAXU = std::min<uint32_t>(desc.clamp.desc.MAXU, desc.tex0.desc.TBW * PGS_BUFFER_WIDTH_SCALE - 1);
			}
		}

		// In sliced mode with clamping, we can clamp harder based on uv_bb.
		// In this path, we're guaranteed to not hit wrapping with region clamp.
		// For repeat, give up. Should not happen (hopefully).
		if (feedback_mode == FBFeedbackMode::Sliced && long_term_cache_texture &&
		    desc.clamp.desc.WMS != CLAMPBits::REGION_REPEAT &&
		    desc.clamp.desc.WMT != CLAMPBits::REGION_REPEAT)
		{
			// Narrow the texture size for purposes of reducing load, since we'll be discarding this texture right away.
			if (desc.clamp.desc.WMS == CLAMPBits::REGION_CLAMP)
			{
				// Further clamp the range.
				desc.clamp.desc.MINU = std::max<int>(
						int(desc.clamp.desc.MINU), std::min<int>(uv_bb.x, int(desc.clamp.desc.MAXU)));
				desc.clamp.desc.MAXU = std::min<int>(
						int(desc.clamp.desc.MAXU), std::max<int>(uv_bb.z, int(desc.clamp.desc.MINU)));
			}
			else if (desc.clamp.desc.WMS == CLAMPBits::CLAMP || (uv_bb.z < int(width) && uv_bb.x >= 0))
			{
				// Invent a clamp.
				// If we have repeat, we must observe those semantics accurately.
				desc.clamp.desc.WMS = CLAMPBits::REGION_CLAMP;
				desc.clamp.desc.MINU = std::max<int>(0, uv_bb.x);
				desc.clamp.desc.MAXU = std::min<int>(int(width) - 1, uv_bb.z);
			}

			if (desc.clamp.desc.WMT == CLAMPBits::REGION_CLAMP)
			{
				// Further clamp the range.
				desc.clamp.desc.MINV = std::max<int>(
						int(desc.clamp.desc.MINV), std::min<int>(uv_bb.y, int(desc.clamp.desc.MAXV)));
				desc.clamp.desc.MAXV = std::min<int>(
						int(desc.clamp.desc.MAXV), std::max<int>(uv_bb.w, int(desc.clamp.desc.MINV)));
			}
			else if (desc.clamp.desc.WMT == CLAMPBits::CLAMP || (uv_bb.w < int(height) && uv_bb.y >= 0))
			{
				// Invent a clamp.
				// If we have repeat, we must observe those semantics accurately.
				desc.clamp.desc.WMT = CLAMPBits::REGION_CLAMP;
				desc.clamp.desc.MINV = std::max<int>(0, uv_bb.y);
				desc.clamp.desc.MAXV = std::min<int>(int(height) - 1, uv_bb.w);
			}
		}

		// Ignore {MIN,MAX}{U,V} if region modes are not used.
		if (!desc.clamp.desc.has_horizontal_region())
		{
			// Normalize these so we don't create duplicate textures for different clamp modes.
			desc.clamp.desc.MINU = 0;
			desc.clamp.desc.MAXU = 0;
			desc.clamp.desc.WMS = CLAMPBits::CLAMP;
		}

		if (!desc.clamp.desc.has_vertical_region())
		{
			// Normalize these so we don't create duplicate textures for different clamp modes.
			desc.clamp.desc.MINV = 0;
			desc.clamp.desc.MAXV = 0;
			desc.clamp.desc.WMT = CLAMPBits::CLAMP;
		}

		// No point in uploading mips if we never access it.
		if (!desc.tex1.desc.mmin_has_mipmap() || hacks.disable_mipmaps)
			desc.tex1.desc.MXL = 0;


		long_term_out = long_term_cache_texture;
		track_out = track_source_pages;
		(void)TW; (void)TH;
	}
};
}
