/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* How a draw's texture is cached (pgs_texture_policy.h). */

#include <stdlib.h>

#include "pgs_texture_policy.h"
#include "pgs_util.h"
#include "shaders/swizzle_utils.h"

#define PGS_TP_FIELD(bits, shift, width) ((uint32_t)(((bits) >> (shift)) & ((1u << (width)) - 1u)))

#define PGS_TP_SET(bits, shift, width, value) \
	(((bits) & ~((((uint64_t)1 << (width)) - 1u) << (shift))) | \
	 (((uint64_t)(value) & (((uint64_t)1 << (width)) - 1u)) << (shift)))

/* CLAMP */
#define PGS_TP_WMS(r)  PGS_TP_FIELD(r, 0, 2)
#define PGS_TP_WMT(r)  PGS_TP_FIELD(r, 2, 2)
#define PGS_TP_MINU(r) PGS_TP_FIELD(r, 4, 10)
#define PGS_TP_MAXU(r) PGS_TP_FIELD(r, 14, 10)
#define PGS_TP_MINV(r) PGS_TP_FIELD(r, 24, 10)
#define PGS_TP_MAXV(r) PGS_TP_FIELD(r, 34, 10)
#define PGS_TP_REPEAT        0u
#define PGS_TP_CLAMP         1u
#define PGS_TP_REGION_CLAMP  2u
#define PGS_TP_REGION_REPEAT 3u

static int pgs_tp_max(int a, int b) { return a > b ? a : b; }
static int pgs_tp_min(int a, int b) { return a < b ? a : b; }

/* Whether the boxes a and b overlap nowhere. */
static int pgs_tp_disjoint(int ax, int ay, int az, int aw, const int32_t *b)
{
	const int x = pgs_tp_max(ax, b[0]), y = pgs_tp_max(ay, b[1]);
	const int z = pgs_tp_min(az, b[2]), w = pgs_tp_min(aw, b[3]);
	return x > z || y > w;
}

static void pgs_tp_sliced(const pgs_texture_policy_input *in, uint64_t clamp, uint64_t tex1, pgs_texture_policy *out)
{
	const int32_t *uv = in->uv_bb, *bb = in->bb;

	if (PGS_TP_FIELD(in->prim, 0, 3) == 6u)
	{
		/* Sprites: more likely than not explicit mip blurs and such, so
		 * cached; triangle soup that feeds back is what is avoided. */
		out->long_term = !in->channel_shuffle;

		/* Tiny sprites on a wide frame: a full-screen warp sampling at a
		 * bias, unless the boxes are over a page apart. */
		if (out->long_term && PGS_TP_FIELD(in->frame, 16, 6) >= 4 && uv[2] - uv[0] < 16 && uv[3] - uv[1] < 16 &&
		    bb[2] - bb[0] < 16 && bb[3] - bb[1] < 16)
		{
			const int x = pgs_tp_max(uv[0], bb[0]), y = pgs_tp_max(uv[1], bb[1]);
			const int z = pgs_tp_min(uv[2], bb[2]), w = pgs_tp_min(uv[3], bb[3]);
			out->long_term = z + 64 < x || w + 64 < y;

			/* 32 or more pixels clear of where it draws: a chain reading
			 * an earlier sprite's write (a downsample, a blur ping-pong),
			 * its pages checked; a warp keeps the copy from before */
			if (!out->long_term)
			{
				const int gap = pgs_tp_max(pgs_tp_max(uv[0] - bb[2], bb[0] - uv[2]),
				                           pgs_tp_max(uv[1] - bb[3], bb[1] - uv[3]));
				out->track_source_pages = gap >= 32;
			}
		}

		/* An in-place linear blur a few taps off: not cached (it looks
		 * broken otherwise, with super-sampled textures most) */
		if (out->long_term && PGS_TP_FIELD(tex1, 5, 1))
		{
			const int u_offset = abs(uv[0] - bb[0]), v_offset = abs(uv[1] - bb[1]);
			/* a linear filter's box is two texels wider, fewer on texel
			 * centres or the texture's edge */
			const int u_extra = (uv[2] - uv[0]) - (bb[2] - bb[0]);
			const int v_extra = (uv[3] - uv[1]) - (bb[3] - bb[1]);
			if (u_offset <= 4 && v_offset <= 4 && u_extra >= 0 && u_extra <= 2 && v_extra >= 0 && v_extra <= 2)
				out->long_term = 0;
		}
	}
	else if (PGS_TP_WMS(clamp) == PGS_TP_REGION_CLAMP && PGS_TP_WMT(clamp) == PGS_TP_REGION_CLAMP)
		/* the region clamped to: cached where it does not overlap the draw */
		out->long_term = pgs_tp_disjoint((int)PGS_TP_MINU(clamp), (int)PGS_TP_MINV(clamp), (int)PGS_TP_MAXU(clamp),
		                                 (int)PGS_TP_MAXV(clamp), bb);
	else if (in->parallelogram_candidate)
		/* sprites drawn as triangles: as for sprites, by the boxes */
		out->long_term = pgs_tp_disjoint(uv[0], uv[1], uv[2], uv[3], bb);
	else
		/* emulating the PS2 texture cache exactly is the alternative */
		out->long_term = 0;
}

void pgs_texture_cache_policy(const pgs_texture_policy_input *in, uint64_t *clamp_io, uint64_t *tex1_io,
	pgs_texture_policy *out)
{
	const uint64_t tex0 = in->tex0;
	const int32_t *uv = in->uv_bb;
	const uint32_t psm = PGS_TP_FIELD(tex0, 20, 6);
	const uint32_t tbw = PGS_TP_FIELD(tex0, 14, 6);
	const uint32_t width = 1u << PGS_TP_FIELD(tex0, 26, 4);
	const uint32_t height = 1u << PGS_TP_FIELD(tex0, 30, 4);
	uint64_t clamp = *clamp_io, tex1 = *tex1_io;
	uint32_t mmin;

	/* As a rule cached long term, so COPY hazards are tracked; where the
	 * draw reads what it draws, hazard tracking waits until reading and
	 * drawing are proven apart. */
	out->long_term = 1;
	out->track_source_pages = 0;
	if (in->feedback_mode == PGS_FB_FEEDBACK_SLICED)
		pgs_tp_sliced(in, clamp, tex1, out);
	else if (in->feedback_mode == PGS_FB_FEEDBACK_BYPASS_HAZARDS)
		/* held for the render pass only */
		out->long_term = 0;

	/* A texture wider than its stride that could straddle into a buffer:
	 * U clamped to the stride (a speculation, for performance, where the
	 * height makes the stride mean anything) */
	if (in->potential_feedback && width > tbw * PGS_BUFFER_WIDTH_SCALE && tbw != 0 &&
	    height > get_data_structure(psm).page_height)
	{
		const uint32_t limit = tbw * PGS_BUFFER_WIDTH_SCALE - 1;
		if (PGS_TP_WMS(clamp) == PGS_TP_CLAMP || PGS_TP_WMS(clamp) == PGS_TP_REPEAT)
		{
			clamp = PGS_TP_SET(clamp, 0, 2, PGS_TP_REGION_CLAMP);
			clamp = PGS_TP_SET(clamp, 4, 10, 0);
			clamp = PGS_TP_SET(clamp, 14, 10, limit);
		}
		else if (PGS_TP_WMS(clamp) == PGS_TP_REGION_CLAMP)
		{
			clamp = PGS_TP_SET(clamp, 4, 10, PGS_TP_MINU(clamp) < limit ? PGS_TP_MINU(clamp) : limit);
			clamp = PGS_TP_SET(clamp, 14, 10, PGS_TP_MAXU(clamp) < limit ? PGS_TP_MAXU(clamp) : limit);
		}
	}

	/* Sliced and cached: clamped to what is read, as no region repeats
	 * (repeat semantics kept where the box wraps) */
	if (in->feedback_mode == PGS_FB_FEEDBACK_SLICED && out->long_term &&
	    PGS_TP_WMS(clamp) != PGS_TP_REGION_REPEAT && PGS_TP_WMT(clamp) != PGS_TP_REGION_REPEAT)
	{
		if (PGS_TP_WMS(clamp) == PGS_TP_REGION_CLAMP)
		{
			const int minu = pgs_tp_max((int)PGS_TP_MINU(clamp), pgs_tp_min(uv[0], (int)PGS_TP_MAXU(clamp)));
			clamp = PGS_TP_SET(clamp, 4, 10, (uint32_t)minu);
			clamp = PGS_TP_SET(clamp, 14, 10, (uint32_t)pgs_tp_min((int)PGS_TP_MAXU(clamp), pgs_tp_max(uv[2], minu)));
		}
		else if (PGS_TP_WMS(clamp) == PGS_TP_CLAMP || (uv[2] < (int)width && uv[0] >= 0))
		{
			clamp = PGS_TP_SET(clamp, 0, 2, PGS_TP_REGION_CLAMP);
			clamp = PGS_TP_SET(clamp, 4, 10, (uint32_t)pgs_tp_max(0, uv[0]));
			clamp = PGS_TP_SET(clamp, 14, 10, (uint32_t)pgs_tp_min((int)width - 1, uv[2]));
		}

		if (PGS_TP_WMT(clamp) == PGS_TP_REGION_CLAMP)
		{
			const int minv = pgs_tp_max((int)PGS_TP_MINV(clamp), pgs_tp_min(uv[1], (int)PGS_TP_MAXV(clamp)));
			clamp = PGS_TP_SET(clamp, 24, 10, (uint32_t)minv);
			clamp = PGS_TP_SET(clamp, 34, 10, (uint32_t)pgs_tp_min((int)PGS_TP_MAXV(clamp), pgs_tp_max(uv[3], minv)));
		}
		else if (PGS_TP_WMT(clamp) == PGS_TP_CLAMP || (uv[3] < (int)height && uv[1] >= 0))
		{
			clamp = PGS_TP_SET(clamp, 2, 2, PGS_TP_REGION_CLAMP);
			clamp = PGS_TP_SET(clamp, 24, 10, (uint32_t)pgs_tp_max(0, uv[1]));
			clamp = PGS_TP_SET(clamp, 34, 10, (uint32_t)pgs_tp_min((int)height - 1, uv[3]));
		}
	}

	/* no region: the bounds read nothing, and one key for both modes */
	if (PGS_TP_WMS(clamp) < PGS_TP_REGION_CLAMP)
	{
		clamp = PGS_TP_SET(clamp, 4, 10, 0);
		clamp = PGS_TP_SET(clamp, 14, 10, 0);
		clamp = PGS_TP_SET(clamp, 0, 2, PGS_TP_CLAMP);
	}
	if (PGS_TP_WMT(clamp) < PGS_TP_REGION_CLAMP)
	{
		clamp = PGS_TP_SET(clamp, 24, 10, 0);
		clamp = PGS_TP_SET(clamp, 34, 10, 0);
		clamp = PGS_TP_SET(clamp, 2, 2, PGS_TP_CLAMP);
	}

	/* no levels uploaded that are never read */
	mmin = PGS_TP_FIELD(tex1, 6, 3);
	if (!(mmin > 1u && mmin <= 5u) || in->disable_mipmaps)
		tex1 = PGS_TP_SET(tex1, 2, 3, 0);

	*clamp_io = clamp;
	*tex1_io = tex1;
}
