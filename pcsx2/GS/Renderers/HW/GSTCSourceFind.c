/* SPDX-License-Identifier: LGPL-3.0+ */
/* A draw's texture looked up in the cache (GSTextureCache::LookupSource
 * and LookupDepthSource, as they were in C++): the arguments made, RR5's
 * texture base taken to its physical block, and the source found, a
 * depth buffer's looked up as colour when it is none. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSTCCache.h"
#include "GSTCSources.h"
#include "../../GSBackend.h"
#include "../../../../patch_manager/ridge_racer_v/render.h"

void gs_tc_source_args_make(gs_tc_source_args* a, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, GIFRegCLAMP CLAMP, const int r[4],
	const int* lod, bool possible_shuffle, bool linear, u32 frame_fbp, bool req_color, bool req_alpha)
{
	a->TEX0 = TEX0;
	a->physical_base_plus_one = 0;
	if (GSConfig.RR5DisplayWidth)
	{
		const u32 bp = rr5_render_texture_base(TEX0.U64, GSConfig.RR5DisplayWidth);
		if (bp != TEX0.TBP0)
		{
			a->TEX0.TBP0 = bp & 0x3fffu;
			a->physical_base_plus_one = bp + 1u;
		}
	}
	a->TEXA = TEXA;
	a->CLAMP = CLAMP;
	memcpy(a->r, r, sizeof(a->r));
	a->linear = linear;
	a->lod = lod;
	a->possible_shuffle = possible_shuffle;
	a->frame_fbp = frame_fbp;
	a->req_color = req_color;
	a->req_alpha = req_alpha;
}

gs_tc_source* gs_tc_draw_source(gs_tc* tc, const gs_tc_source_args* a, bool is_color)
{
	return gs_tc_lookup_source(gs_tc_sources_env_of(tc), a, is_color);
}

gs_tc_source* gs_tc_draw_depth_source(gs_tc* tc, const gs_tc_source_args* a, bool is_depth, bool palette)
{
	bool as_colour;
	gs_tc_source* const src = gs_tc_lookup_depth_source(gs_tc_sources_env_of(tc), a, is_depth, palette, &as_colour);
	if (!as_colour)
		return src;
	/* (it could load junk from local memory, but better than no draw;
	 * the args are the same, no mip levels, as a colour texture) */
	return gs_tc_lookup_source(gs_tc_sources_env_of(tc), a, false);
}
