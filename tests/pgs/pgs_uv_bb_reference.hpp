// compute_uv_bb and deduce_color_feedback_mode as gs_interface.cpp had
// them at 3eb1ba8dd (the render pass's is_awkward_color_feedback test, which
// stays in C++, taken out), the reference pgs_uv_bb_equiv checks
// pgs_util.c against.
#pragma once
#include <stdint.h>
#include <algorithm>
#include "common.h"
#include "pgs_vertex_kernels.h"

namespace pgs_uv_bb_reference
{
struct ContextState
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEX1Bits> tex1;
	Reg64<CLAMPBits> clamp;
};
enum class FBFeedbackMode { None, Pixel, Sliced, BypassHazards };

#define PGS_UV_CLAMP(v) ((v) < INT32_MIN / 2 ? INT32_MIN / 2 : (v) > INT32_MAX / 2 ? INT32_MAX / 2 : (v))

template <bool quad, unsigned num_vertices, bool conservative>
static void compute_uv_bb(const VertexAttribute *attr, const ContextState &ctx, const PRIMBits &prim, ivec4 &uv_bb,
                          ivec2 *uvs, bool *needs_perspective)
{
	int width = 1 << int(ctx.tex0.desc.TW);
	int height = 1 << int(ctx.tex0.desc.TH);
	float fwidth = float(width * 16);
	float fheight = float(height * 16);
	ivec2 local_uvs[3];

	if (needs_perspective)
		*needs_perspective = false;
	if (!uvs)
		uvs = local_uvs;

	if (prim.FST)
	{
		uvs[0] = ivec2{ int32_t(attr[0].uv.x), int32_t(attr[0].uv.y) };
		uvs[1] = ivec2{ int32_t(attr[1].uv.x), int32_t(attr[1].uv.y) };
		if (!quad)
			uvs[2] = ivec2{ int32_t(attr[2].uv.x), int32_t(attr[2].uv.y) };
	}
	else
	{
		// If we have perspective, we cannot assume pixel correctness.
		// For sprite, Q is flat, and we only use Q0 anyway.
		if (!quad && needs_perspective)
			if (attr[0].q != attr[1].q || attr[1].q != attr[2].q)
				*needs_perspective = true;

		// No texel bound can be computed from a Q of zero or NaN, so
		// none is claimed. The widest box sends every consumer down its
		// conservative branch -- REGION_CLAMP is not promoted and pixel
		// feedback is refused -- which is the honest answer, and a
		// vertex with a degenerate Q is certainly not the flat-Q 1:1
		// mapping the feedback path is looking for.
		if (!pgs_q_is_usable(attr[0].q) || !pgs_q_is_usable(attr[1].q) ||
		    (!quad && !pgs_q_is_usable(attr[2].q)))
		{
			if (needs_perspective)
				*needs_perspective = true;
			uv_bb = ivec4{ INT32_MIN / 2, INT32_MIN / 2, INT32_MAX / 2, INT32_MAX / 2 };
			return;
		}

		// A usable Q still leaves S/Q free to land past what an int32
		// holds, so the conversions saturate, and then clamp to the range
		// the widest box above uses: what is added to them and taken from
		// them below stays inside an int32.
		float inv_q0 = 1.0f / attr[0].q;
		float inv_q1 = 1.0f / attr[1].q;
		uvs[0] = ivec2{ pgs_f32_to_i32_sat(fwidth * (attr[0].st.x * inv_q0)),
		                pgs_f32_to_i32_sat(fheight * (attr[0].st.y * inv_q0)) };
		uvs[1] = ivec2{ pgs_f32_to_i32_sat(fwidth * (attr[1].st.x * inv_q1)),
		                pgs_f32_to_i32_sat(fheight * (attr[1].st.y * inv_q1)) };

		if (!quad)
		{
			float inv_q2 = 1.0f / attr[2].q;
			uvs[2] = ivec2{ pgs_f32_to_i32_sat(fwidth * (attr[2].st.x * inv_q2)),
			                pgs_f32_to_i32_sat(fheight * (attr[2].st.y * inv_q2)) };
		}

		for (unsigned k = 0; k < (quad ? 2u : 3u); k++)
		{
			uvs[k].x = PGS_UV_CLAMP(uvs[k].x);
			uvs[k].y = PGS_UV_CLAMP(uvs[k].y);
		}
	}

	ivec2 uv_min, uv_max;
	pgs_pair_min2(&uvs[0], &uvs[1], &uv_min);
	pgs_pair_max2(&uvs[0], &uvs[1], &uv_max);
	if (!quad)
	{
		pgs_pair_min2(&uv_min, &uvs[2], &uv_min);
		pgs_pair_max2(&uv_max, &uvs[2], &uv_max);
	}

	if (conservative)
	{
		if (ctx.tex1.desc.MMAG != 0)
		{
			// Consider linear filtering if using that. Expand the BB appropriately.
			uv_min.x -= 1 << (PGS_SUBPIXEL_BITS - 1);
			uv_min.y -= 1 << (PGS_SUBPIXEL_BITS - 1);
			uv_max.x += (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
			uv_max.y += (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
		}
		else if (!prim.FST)
		{
			// Consider FP rounding errors.
			uv_min.x -= 1; uv_min.y -= 1;
			uv_max.x += 1; uv_max.y += 1;
		}
	}

	// This can safely become a REGION_CLAMP.
	uv_bb = ivec4{ uv_min.x >> PGS_SUBPIXEL_BITS, uv_min.y >> PGS_SUBPIXEL_BITS,
	               uv_max.x >> PGS_SUBPIXEL_BITS, uv_max.y >> PGS_SUBPIXEL_BITS };

	if (!conservative)
	{
		// The bottom-right pixels tend to be unused due to raster rules.
		// If there's only a one pixel overlap region, we can safely ignore that since
		// it's going to be a false positive in 99.999999% of cases ...
		uv_bb.z = std::max<int>(uv_bb.z - 1, 0);
		uv_bb.w = std::max<int>(uv_bb.w - 1, 0);
	}
}

template <bool quad, unsigned num_vertices>
static FBFeedbackMode
deduce_color_feedback_mode(const VertexPosition *pos, const VertexAttribute *attr,
                                        const ContextState &ctx, const PRIMBits &prim,
                                        ivec4 &uv_bb, const ivec4 &bb)
{
	// Sprite and triangle is fine. Line is not ok.
	constexpr bool can_feedback = num_vertices == 3 || (quad && num_vertices == 2);
	if (!can_feedback)
		return FBFeedbackMode::None;

	/* (is_awkward_color_feedback: the caller's, and left there) */

	int width = 1 << int(ctx.tex0.desc.TW);
	int height = 1 << int(ctx.tex0.desc.TH);
	bool needs_perspective = false;

	ivec2 uvs[3] = {};
	compute_uv_bb<quad, num_vertices, true>(attr, ctx, prim, uv_bb, uvs, &needs_perspective);

	// Check if we're sampling outside the texture's range. In this case we get clamp or repeat,
	// and we cannot assume 1:1 pixel mapping.
	// We'll allow equal, since bottom-right pixels won't get rendered usually.
	// Any line with linear filtering is probably not pixel feedback.
	// Anything with perspective won't work with Pixel mode either.
	if (needs_perspective)
		return FBFeedbackMode::Sliced;

	// Based on the primitive BB, if the region clamp contains the full primitive BB, we cannot observe clamping,
	// so ignore the effect.
	if (uint32_t(ctx.clamp.desc.WMS) == CLAMPBits::REGION_CLAMP)
	{
		int minu = int(ctx.clamp.desc.MINU);
		int maxu = int(ctx.clamp.desc.MAXU);
		if (bb.x < minu || bb.z > maxu)
			return FBFeedbackMode::Sliced;
	}
	else if (bb.z >= width)
		return FBFeedbackMode::Sliced;

	if (uint32_t(ctx.clamp.desc.WMT) == CLAMPBits::REGION_CLAMP)
	{
		int minv = int(ctx.clamp.desc.MINV);
		int maxv = int(ctx.clamp.desc.MAXV);
		if (bb.y < minv || bb.w > maxv)
			return FBFeedbackMode::Sliced;
	}
	else if (bb.w >= height)
		return FBFeedbackMode::Sliced;

	ivec2 uv0_delta = { uvs[0].x - pos[0].pos.x, uvs[0].y - pos[0].pos.y };
	ivec2 uv1_delta = { uvs[1].x - pos[1].pos.x, uvs[1].y - pos[1].pos.y };
	ivec2 min_delta, max_delta;
	pgs_pair_min2(&uv0_delta, &uv1_delta, &min_delta);
	pgs_pair_max2(&uv0_delta, &uv1_delta, &max_delta);

	if (!quad)
	{
		ivec2 uv2_delta = { uvs[2].x - pos[2].pos.x, uvs[2].y - pos[2].pos.y };
		pgs_pair_min2(&min_delta, &uv2_delta, &min_delta);
		pgs_pair_max2(&max_delta, &uv2_delta, &max_delta);
	}

	int min_delta2 = std::min(min_delta.x, min_delta.y);
	int max_delta2 = std::max(max_delta.x, max_delta.y);

	if (ctx.tex1.desc.MMAG == TEX1Bits::LINEAR)
	{
		// Must land on pixel center for LINEAR to work.
		if (min_delta2 != (1 << (PGS_SUBPIXEL_BITS - 1)) || max_delta2 != (1 << (PGS_SUBPIXEL_BITS - 1)))
			return FBFeedbackMode::Sliced;
	}
	else
	{
		// The UV offset must be in range of [0, 2^SUBPIXEL_BITS - 1]. This guarantees snapping with NEAREST.
		// 8 is ideal. That means pixel centers during interpolation will land exactly in the center of the texel.
		if (min_delta2 < 0 || max_delta2 >= (1 << PGS_SUBPIXEL_BITS))
			return FBFeedbackMode::Sliced;
	}

	// Perf go brrrrrrr.
	return FBFeedbackMode::Pixel;
}

}
