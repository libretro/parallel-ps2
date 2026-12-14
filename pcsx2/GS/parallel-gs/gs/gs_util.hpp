// SPDX-FileCopyrightText: 2024 Arntzen Software AS
// SPDX-FileContributor: Hans-Kristian Arntzen
// SPDX-FileContributor: Runar Heyer
// SPDX-License-Identifier: LGPL-3.0+

#pragma once

#include "page_tracker.hpp"
#include "gs_registers.hpp"
#include <stdint.h>
#include "shaders/data_structures.h"
#include "shaders/swizzle_utils.h"
#include "pgs_util.h"
#include <string.h>

namespace ParallelGS
{
/* (in C: pgs_util.c; these forward to it, a register as its 64 bits) */
typedef pgs_prim_order PrimOrder;
typedef pgs_extent1d Extent1D;

template <typename T>
static inline uint64_t pgs_reg_bits(const T &reg)
{
	static_assert(sizeof(T) == sizeof(uint64_t), "a register is 64 bits");
	uint64_t bits;
	memcpy(&bits, &reg, sizeof(bits));
	return bits;
}

/* Convert common addressing modes from copies and uploads. base is
 * addr / 256 (64 words, i.e. block aligned); row_length_64 is
 * effectively page stride. */
static inline PageRect compute_page_rect(uint32_t base_256, uint32_t x, uint32_t y,
                                         uint32_t width, uint32_t height,
                                         uint32_t row_length_64, uint32_t psm)
{
	return pgs_compute_page_rect(base_256, x, y, width, height, row_length_64, psm);
}

static inline uint32_t psm_word_write_mask(uint32_t psm) { return pgs_psm_word_write_mask(psm); }

static inline bool triangle_is_parallelogram_candidate(const VertexPosition *pos, const VertexAttribute *attr,
                                                       const int32_t *lo, const int32_t *hi, const PRIMBits &prim,
                                                       PrimOrder &parallelogram_order)
{
	return pgs_triangle_is_parallelogram_candidate(pos, attr, lo, hi, pgs_reg_bits(prim), &parallelogram_order) != 0;
}

static inline bool triangles_form_parallelogram(const VertexPosition *pos, const VertexAttribute *attr,
                                                const PrimOrder &order,
                                                const VertexPosition *last_pos, const VertexAttribute *last_attr,
                                                const PrimOrder &last_order, const PRIMBits &prim)
{
	return pgs_triangles_form_parallelogram(pos, attr, &order, last_pos, last_attr, &last_order, pgs_reg_bits(prim)) != 0;
}

static inline void compute_has_potential_feedback(const TEX0Bits &tex0, const CLAMPBits &clamp,
                                                  const FRAMEBits &frame, const ZBUFBits &z,
                                                  uint32_t pages_in_vram, bool &color_feedback, bool &depth_feedback,
                                                  uint32_t physical_texture_base = ~0u)
{
	int c, d;
	pgs_compute_has_potential_feedback(pgs_reg_bits(tex0), pgs_reg_bits(clamp), pgs_reg_bits(frame), pgs_reg_bits(z),
		pages_in_vram, &c, &d, physical_texture_base);
	color_feedback = c != 0;
	depth_feedback = d != 0;
}

static inline Extent1D compute_effective_texture_extent(uint32_t extent, uint32_t wrap_mode,
                                                       uint32_t lo, uint32_t hi,
                                                       uint32_t levels)
{
	return pgs_compute_effective_texture_extent(extent, wrap_mode, lo, hi, levels);
}
}
