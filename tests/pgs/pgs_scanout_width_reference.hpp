/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::vsync's sampling rate, horizontal resolution adaptation and
 * raw circuit choice as they were before pgs_scanout.c's
 * pgs_scanout_sampling_rate, pgs_scanout_adapt_width and
 * pgs_scanout_raw_circuit (gs/gs_renderer.cpp, cut from git), on
 * stand-ins for the registers and the circuits' images.
 * tests/pgs/pgs_scanout_width_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include <math.h>
#include <cmath>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"

namespace RefScanoutWidth
{
using namespace ParallelGS;
struct VkOffset2D { int32_t x, y; };
struct VkExtent2D { uint32_t width, height; };
struct VkRect2D { VkOffset2D offset; VkExtent2D extent; };
struct Image { uint32_t w, h; uint32_t get_width() const { return w; } uint32_t get_height() const { return h; } };
struct PrivRegisterState { DISPLAYBits display1, display2; };
struct VSyncInfo { bool adapt_to_internal_horizontal_resolution; };
struct Out { float sampling_rate_mhz; uint32_t mode_width; VkRect2D crtc_rects[2]; int raw; };

static Out run(const PrivRegisterState &priv, const VSyncInfo &info, const Image *circuit1, const Image *circuit2,
               uint32_t clock_divider, bool is_interlaced, uint32_t high_resolution_scanout,
               uint32_t scanout_scale_x_log2, uint32_t mode_width, const VkRect2D *rects,
               uint32_t MMOD, uint32_t ALP, uint32_t SLBG, uint32_t effective_mode_width,
               uint32_t effective_mode_height)
{
	Out out = {};
	VkRect2D crtc_rects[2] = { rects[0], rects[1] };
	float sampling_rate_mhz = 54.0f / float(clock_divider);

	if (clock_divider == SMODE1Bits::CLOCK_DIVIDER_COMPOSITE && !is_interlaced)
		sampling_rate_mhz *= 2.0f;

	if (info.adapt_to_internal_horizontal_resolution)
	{
		uint32_t horiz_resolution0 = circuit1 ? circuit1->get_width() : 0;
		uint32_t horiz_resolution1 = circuit2 ? circuit2->get_width() : 0;

		// Need to do all the CRTC offset math in single sampled domain to avoid lots of confusing cases later.
		if (high_resolution_scanout)
		{
			horiz_resolution0 >>= scanout_scale_x_log2;
			horiz_resolution1 >>= scanout_scale_x_log2;
		}

		uint32_t magh1 = priv.display1.MAGH + 1;
		uint32_t magh2 = priv.display2.MAGH + 1;

		if (horiz_resolution0 == 0)
		{
			horiz_resolution0 = horiz_resolution1;
			magh1 = magh2;
		}

		if (horiz_resolution1 == 0)
		{
			horiz_resolution1 = horiz_resolution0;
			magh2 = magh1;
		}

		if (horiz_resolution0 && horiz_resolution0 == horiz_resolution1)
		{
			float width_scaling = float(clock_divider) / float(magh1);
			sampling_rate_mhz *= width_scaling;

			crtc_rects[0].offset.x = int32_t(std::round(float(crtc_rects[0].offset.x) * width_scaling));
			crtc_rects[1].offset.x = int32_t(std::round(float(crtc_rects[1].offset.x) * width_scaling));
			crtc_rects[0].extent.width = uint32_t(std::round(float(crtc_rects[0].extent.width) * width_scaling));
			crtc_rects[1].extent.width = uint32_t(std::round(float(crtc_rects[1].extent.width) * width_scaling));
			mode_width = uint32_t(std::round(float(mode_width) * width_scaling));
		}
	}


	{
		bool is_raw_circuit1 =
				circuit1 && !circuit2 && MMOD == PMODEBits::MMOD_ALPHA_ALP && ALP == 0xff &&
				circuit1->get_width() <= effective_mode_width && circuit1->get_height() <= effective_mode_height;
		bool is_raw_circuit2 =
				circuit2 && !circuit1 && SLBG == PMODEBits::SLBG_ALPHA_BLEND_CIRCUIT2 &&
				circuit2->get_width() <= effective_mode_width && circuit2->get_height() <= effective_mode_height;

		if (is_raw_circuit1)
		{
			out.raw = 1;

		}
		else if (is_raw_circuit2)
		{
			out.raw = 2;

		}

	}
	out.sampling_rate_mhz = sampling_rate_mhz;
	out.mode_width = mode_width;
	out.crtc_rects[0] = crtc_rects[0];
	out.crtc_rects[1] = crtc_rects[1];
	return out;
}
}
