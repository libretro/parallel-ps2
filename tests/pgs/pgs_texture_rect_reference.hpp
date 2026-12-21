/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::compute_effective_texture_rect before
 * pgs_compute_effective_texture_rect (gs/gs_renderer.cpp, cut from git),
 * around stand-ins for what it reads. tests/pgs/pgs_texture_rect_equiv
 * holds the C to it. */
#pragma once
#include <stdint.h>
#include <algorithm>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "pgs_util.h"

namespace RefTexRect
{
using namespace ParallelGS;
struct TexRect { uint32_t x, y, width, height; uint32_t levels; };
struct TextureDescriptor { Reg64<TEX0Bits> tex0; Reg64<TEX1Bits> tex1; Reg64<CLAMPBits> clamp; };
typedef pgs_extent1d Extent1D;
static inline Extent1D compute_effective_texture_extent(uint32_t extent, uint32_t wrap_mode, uint32_t lo, uint32_t hi,
                                                        uint32_t levels)
{
	return pgs_compute_effective_texture_extent(extent, wrap_mode, lo, hi, levels);
}

static TexRect compute_effective_texture_rect(const TextureDescriptor &desc)
{
	uint32_t width_log2 = std::min<uint32_t>(desc.tex0.desc.TW, TEX0Bits::MAX_SIZE_LOG2);
	uint32_t height_log2 = std::min<uint32_t>(desc.tex0.desc.TH, TEX0Bits::MAX_SIZE_LOG2);
	uint32_t width = 1u << width_log2;
	uint32_t height = 1u << height_log2;

	uint32_t max_levels = std::min<uint32_t>(TEX0Bits::MAX_LEVELS, std::min<uint32_t>(width_log2, height_log2) + 1);
	uint32_t levels = std::min<uint32_t>(uint32_t(desc.tex1.desc.MXL) + 1, max_levels);

	TexRect rect = { 0, 0, width, height, levels };

	Extent1D effective_u = compute_effective_texture_extent(
			width,
			uint32_t(desc.clamp.desc.WMS),
			uint32_t(desc.clamp.desc.MINU),
			uint32_t(desc.clamp.desc.MAXU), levels);

	Extent1D effective_v = compute_effective_texture_extent(
			height,
			uint32_t(desc.clamp.desc.WMT),
			uint32_t(desc.clamp.desc.MINV),
			uint32_t(desc.clamp.desc.MAXV), levels);

	rect.x = effective_u.base;
	rect.y = effective_v.base;
	rect.width = effective_u.extent;
	rect.height = effective_v.extent;

	return rect;
}
}
