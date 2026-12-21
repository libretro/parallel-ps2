/* SPDX-License-Identifier: LGPL-3.0+ */
/* The palette memoization in GSInterface::handle_clut_upload, as it was
 * before pgs_palette_memo.c (gs/gs_interface.cpp, cut from git), around
 * stand-ins for what it reads: tests/pgs/pgs_palette_memo_equiv holds the
 * C to it. The palette cache is the test's (update_palette_cache). */
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"

namespace RefMemo
{
using namespace ParallelGS;
struct PaletteUploadDescriptor
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEXCLUTBits> texclut;
	uint32_t csm2_x_bias;
	uint32_t csm2_x_offsets[4];
	uint32_t csm1_reference_base;
	uint32_t csm1_mask;
	uint32_t incoming_clut_instance;
};
enum { NumMemoizedPalettes = 64 };
struct PageRectCLUT { uint32_t csa_mask; };

struct Interface
{
	struct RenderPassState
	{
		uint32_t clut_instance = 0;
		uint32_t latest_clut_instance = 0;
		struct MemoizedPaletteState
		{
			uint32_t clut_instance;
			uint32_t csa_mask;
			PaletteUploadDescriptor upload;
		};
		MemoizedPaletteState memoized_palettes[NumMemoizedPalettes];
		uint32_t num_memoized_palettes = 0;
	} render_pass;
	unsigned dirty_marks = 0;
	std::function<uint32_t(const PaletteUploadDescriptor &)> update_palette_cache;
	void mark_texture_state_dirty() { dirty_marks++; }

	/* the memoization; true where it went on past (a miss), with
	 * @replacing as the old code had it */
	bool memoize(PaletteUploadDescriptor palette_desc, PageRectCLUT page, bool &replacing_out)
	{
		struct { std::function<uint32_t(const PaletteUploadDescriptor &)> &update_palette_cache; } renderer = { update_palette_cache };
	// Try to find a memoized palette. In case game constantly uploads CLUT redundantly.
			// This is very common, and this optimization is extremely important.
			uint32_t punchthrough_candidate = UINT32_MAX;
			palette_desc.incoming_clut_instance = render_pass.clut_instance;

			for (uint32_t i = render_pass.num_memoized_palettes; i; i--)
			{
				RenderPassState::MemoizedPaletteState &memoized = render_pass.memoized_palettes[i - 1];

				// Try to optimize for a certain pattern where a game is doing
				// 256 color, 16 color, 256 color, 16 color, etc.

				// If a later update wrote something that this update did not write, we have diverging history.
				// Normally, games don't seem to use CSA offsets much, so this should be okay?
				if ((memoized.csa_mask & ~page.csa_mask) != 0)
				{
					// More than one candidate, ignore.
					// Also, if the 256 color entry doesn't clobber the full CSA bank, we cannot know for sure there
					// aren't any secondary CLUT updates that need to be preserved somehow.
					if (punchthrough_candidate != UINT32_MAX || memoized.csa_mask != UINT32_MAX)
						break;

					punchthrough_candidate = memoized.clut_instance;
					continue;
				}

				if (memoized.csa_mask == page.csa_mask &&
				    memoized.upload.texclut.bits == palette_desc.texclut.bits &&
				    memoized.upload.tex0.bits == palette_desc.tex0.bits &&
				    memoized.upload.csm2_x_bias == palette_desc.csm2_x_bias &&
				    memoized.upload.csm2_x_offsets[0] == palette_desc.csm2_x_offsets[0] &&
				    memoized.upload.csm2_x_offsets[1] == palette_desc.csm2_x_offsets[1] &&
				    memoized.upload.csm2_x_offsets[2] == palette_desc.csm2_x_offsets[2] &&
				    memoized.upload.csm2_x_offsets[3] == palette_desc.csm2_x_offsets[3] &&
				    memoized.upload.csm1_mask == palette_desc.csm1_mask &&
				    memoized.upload.csm1_reference_base == palette_desc.csm1_reference_base)
				{
					// We found the candidate, but we must be appending our 16 color write on top of the same CLUT
					// state we used to have at the time of CLUT commit.
					if (punchthrough_candidate != UINT32_MAX && punchthrough_candidate != memoized.upload.incoming_clut_instance)
						break;

					if (memoized.clut_instance != render_pass.clut_instance)
						mark_texture_state_dirty();
					render_pass.clut_instance = memoized.clut_instance;

					// Move to end.
					if (i < render_pass.num_memoized_palettes)
					{
						memmove(render_pass.memoized_palettes + i - 1,
						        render_pass.memoized_palettes + i,
						        (render_pass.num_memoized_palettes - i) * sizeof(render_pass.memoized_palettes[0]));

						RenderPassState::MemoizedPaletteState &last_memoized = render_pass.memoized_palettes[render_pass.num_memoized_palettes - 1];
						last_memoized.csa_mask = page.csa_mask;
						last_memoized.upload = palette_desc;
						last_memoized.clut_instance = render_pass.clut_instance;
					}

					return false;
				}
			}

			render_pass.clut_instance = renderer.update_palette_cache(palette_desc);
			bool replacing_clut = render_pass.latest_clut_instance == render_pass.clut_instance;
			render_pass.latest_clut_instance = render_pass.clut_instance;
			mark_texture_state_dirty();

			if (replacing_clut)
			{
				// If we replaced an existing memoization entry which went unused, it's no longer part of the cache.
				for (uint32_t i = 0; i < render_pass.num_memoized_palettes; i++)
				{
					if (render_pass.memoized_palettes[i].clut_instance == render_pass.clut_instance)
					{
						render_pass.num_memoized_palettes--;

						// Avoid case where incoming CLUT == new CLUT instance, which can happen if we have a replacing update.
						// The memoization cache will know about the true incoming CLUT instance.
						palette_desc.incoming_clut_instance = render_pass.memoized_palettes[i].upload.incoming_clut_instance;

						if (i < render_pass.num_memoized_palettes)
						{
							memmove(render_pass.memoized_palettes + i,
							        render_pass.memoized_palettes + i + 1,
							        (render_pass.num_memoized_palettes - i) * sizeof(render_pass.memoized_palettes[0]));
						}

						break;
					}
				}
			}

			// Maintain a sliding window.
			if (render_pass.num_memoized_palettes == NumMemoizedPalettes)
			{
				memmove(render_pass.memoized_palettes, render_pass.memoized_palettes + 1,
				        sizeof(render_pass.memoized_palettes) - sizeof(render_pass.memoized_palettes[0]));
				render_pass.num_memoized_palettes--;
			}

			RenderPassState::MemoizedPaletteState &memoized = render_pass.memoized_palettes[render_pass.num_memoized_palettes++];
			memoized.clut_instance = render_pass.clut_instance;
			memoized.csa_mask = page.csa_mask;
			memoized.upload = palette_desc;


		replacing_out = replacing_clut;
		return true;
	}
};
}
