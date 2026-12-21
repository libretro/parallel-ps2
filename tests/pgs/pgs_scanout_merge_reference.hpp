/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::vsync's circuit viewport and EXTWRITE push constants as
 * they were before pgs_scanout_viewport and pgs_extwrite_setup
 * (gs/gs_renderer.cpp, cut from git), on stand-ins for the registers.
 * tests/pgs/pgs_scanout_merge_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include <algorithm>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"

namespace RefScanoutMerge
{
using namespace ParallelGS;
struct VkOffset2D { int32_t x, y; };
struct VkExtent2D { uint32_t width, height; };
struct VkRect2D { VkOffset2D offset; VkExtent2D extent; };
struct VkViewport { float x, y, width, height, minDepth, maxDepth; };
struct PrivRegisterState { EXTBUFBits extbuf; EXTDATABits extdata; };
struct VSyncInfo { uint32_t phase; };

/* the viewport set, or false where none is */
static bool viewport(const VkRect2D *crtc_rects, uint32_t high_resolution_scanout, uint32_t scanout_scale_x_log2,
                     uint32_t scanout_scale_y_log2, bool field_aware_rendering, const VSyncInfo &info, VkViewport &out)
{
		if (crtc_rects[1].extent.width && crtc_rects[1].extent.height)
		{
			VkViewport vp = {};
			vp.x = float(crtc_rects[1].offset.x);
			vp.y = float(crtc_rects[1].offset.y);
			vp.width = float(crtc_rects[1].extent.width);
			vp.height = float(crtc_rects[1].extent.height);
			vp.minDepth = 0.0f;
			vp.maxDepth = 1.0f;

			if (high_resolution_scanout)
			{
				const float hrs_scale_x = float(1u << scanout_scale_x_log2);
				const float hrs_scale_y = float(1u << scanout_scale_y_log2);
				vp.x *= hrs_scale_x;
				vp.y *= hrs_scale_y;
				vp.width *= hrs_scale_x;
				vp.height *= hrs_scale_y;

				if (field_aware_rendering && !info.phase)
					vp.y -= float(1u << (scanout_scale_y_log2 - 1));
			}

			out = vp;
			return true;
		}
	return false;
}

struct Push
{
	uint32_t resolution[2], wdx, wdy;
	float uv_base[2], uv_scale[2];
	uint32_t exbp, exbw, wffmd, emoda, emodc;
};

static Push extwrite(const PrivRegisterState &priv, uint32_t scanout_width, uint32_t scanout_height,
                     uint32_t clock_divider)
{
		struct Registers
		{
			uvec2 resolution;
			uint wdx;
			uint wdy;
			vec2 uv_base;
			vec2 uv_scale;
			uint exbp;
			uint exbw;
			uint wffmd;
			uint emoda;
			uint emodc;
		} push = {};

		// It seems like we should not use clock divider here ... ?
		push.resolution.x = priv.extdata.WW + 1;
		push.resolution.y = priv.extdata.WH + 1;
		push.wdx = priv.extbuf.WDX;
		push.wdy = priv.extbuf.WDY;
		push.exbp = priv.extbuf.EXBP;
		push.exbw = priv.extbuf.EXBW;
		push.wffmd = priv.extbuf.WFFMD;
		push.emoda = priv.extbuf.EMODA;
		push.emodc = priv.extbuf.EMODC;

		// When WFFMD is 0, it seems like we should treat it as number of lines to write
		// in an interlaced fashion. Just doubling the output resolution to fill in the blanks should work?
		if (!priv.extbuf.WFFMD)
			push.resolution.y *= 2;

		{
			uint32_t max_feedback_width =
					(scanout_width * clock_divider + priv.extdata.SMPH) / (priv.extdata.SMPH + 1);
			uint32_t max_feedback_height =
					(scanout_height + priv.extdata.SMPV) / (priv.extdata.SMPV + 1);

			push.resolution.x = std::min<uint32_t>(push.resolution.x, max_feedback_width);
			push.resolution.y = std::min<uint32_t>(push.resolution.y, max_feedback_height);

			// TODO: Consider SX, SY.
			push.uv_base = vec2{ 0.5f / float(push.resolution.x),
			                     0.5f / float(push.resolution.y) };
			push.uv_scale.x = float(priv.extdata.SMPH + 1) / float(scanout_width * clock_divider);
			push.uv_scale.y = float(priv.extdata.SMPV + 1) / float(scanout_height);
		}
		Push p;
		p.resolution[0] = push.resolution.x; p.resolution[1] = push.resolution.y;
		p.wdx = push.wdx; p.wdy = push.wdy;
		p.uv_base[0] = push.uv_base.x; p.uv_base[1] = push.uv_base.y;
		p.uv_scale[0] = push.uv_scale.x; p.uv_scale[1] = push.uv_scale.y;
		p.exbp = push.exbp; p.exbw = push.exbw; p.wffmd = push.wffmd; p.emoda = push.emoda; p.emodc = push.emodc;
		return p;
}
}
