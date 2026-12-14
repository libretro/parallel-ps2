/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's addressing and primitive helpers (pgs_util.c), for C and
 * C++. A register is passed as its 64 bits, as the GS has it. */

#ifndef PGS_UTIL_H_
#define PGS_UTIL_H_

#include <stdint.h>
#include "shaders/data_structures.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* The pages a rect of a buffer covers: base_page and a page_width by
 * page_height block of pages page_stride apart, and, for a rect inside
 * one page, which of its blocks (block_mask, all ones otherwise). */
typedef struct pgs_page_rect
{
	uint32_t base_page;
	uint32_t page_width;
	uint32_t page_height;
	uint32_t page_stride;
	uint32_t block_mask;
	uint32_t write_mask;
} pgs_page_rect;

/* A texture axis as sampled: from base, extent texels */
typedef struct pgs_extent1d
{
	uint32_t base;
	uint32_t extent;
} pgs_extent1d;

/* Which of a triangle's three vertices is the provoking corner (x), and
 * which two span the diagonal (y, z). Three plain indices. */
typedef struct pgs_prim_order
{
	int32_t x, y, z;
} pgs_prim_order;

/* The bits of a word a write in psm changes */
uint32_t pgs_psm_word_write_mask(uint32_t psm);

/* The pages and blocks a copy's or upload's rect touches. base_256 is the
 * address / 256 (block aligned); row_length_64 the buffer width. */
pgs_page_rect pgs_compute_page_rect(uint32_t base_256, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
	uint32_t row_length_64, uint32_t psm);

/* An axis of extent texels as wrap_mode (CLAMP's WMS or WMT) with lo, hi
 * (its MIN, MAX) samples it, over levels mip levels */
pgs_extent1d pgs_compute_effective_texture_extent(uint32_t extent, uint32_t wrap_mode, uint32_t lo, uint32_t hi,
	uint32_t levels);

/* Whether the texture (TEX0, CLAMP) may read the colour (FRAME) or depth
 * (ZBUF) buffer the draw writes. physical_texture_base: the block the
 * texture is at, ~0u for TEX0's TBP0. */
void pgs_compute_has_potential_feedback(uint64_t tex0, uint64_t clamp, uint64_t frame, uint64_t zbuf,
	uint32_t pages_in_vram, int *color_feedback, int *depth_feedback, uint32_t physical_texture_base);

/* Whether a triangle, flat in Q, Z, fog and colour and right angled with
 * its bounding box [lo, hi] as area, can be half of a parallelogram; its
 * corners' order then */
int pgs_triangle_is_parallelogram_candidate(const VertexPosition *pos, const VertexAttribute *attr,
	const int32_t *lo, const int32_t *hi, uint64_t prim, pgs_prim_order *out_order);

/* Whether a candidate (pos, attr in order) and the last one together
 * make the parallelogram, texture coordinates included */
int pgs_triangles_form_parallelogram(const VertexPosition *pos, const VertexAttribute *attr,
	const pgs_prim_order *order, const VertexPosition *last_pos, const VertexAttribute *last_attr,
	const pgs_prim_order *last_order, uint64_t prim);

/* A local transfer's pixels (width by height at x, y of a buffer at
 * base_256 with page_stride, in format psm) copied out of the GS memory
 * into packed rows (readback) or from packed rows into it (upload):
 * 24-bit pixels three bytes, 4-bit two to a byte, the first in the low
 * nibble. 0 for a format with no copy (nothing written). */
int pgs_vram_readback(void *readback_data, const void *host_data, uint32_t psm, uint32_t base_256,
	uint32_t page_stride, uint32_t src_x, uint32_t src_y, uint32_t width, uint32_t height, uint32_t vram_mask);
int pgs_vram_upload(void *vram_data, const void *upload_data, uint32_t psm, uint32_t base_256,
	uint32_t page_stride, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height, uint32_t vram_mask);

#ifdef __cplusplus
}
}
#endif

#endif
