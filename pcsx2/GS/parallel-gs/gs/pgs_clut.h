/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a TEX0 write does to the CLUT (pgs_clut.c, was the front of
 * GSInterface::handle_clut_upload and rewrite_forwarded_clut_upload):
 * whether it loads one, what the load is, and whether it can be read from
 * the texture two lines just drew it from. Registers are their 64 bits. */

#ifndef PGS_CLUT_H_
#define PGS_CLUT_H_

#include <stdint.h>
#include "pgs_palette_memo.h"
#include "shaders/data_structures.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* A CLUT load: the TEX0 it is described by (CPSM's PSMCT24 taken as
 * PSMCT32, CSA to the lower bank for 32-bit colour, the fields a palette
 * does not read cleared), its size in entries, and the CLUT entries it
 * writes. */
typedef struct pgs_clut_load
{
	uint64_t tex0;
	uint32_t width, height;
	uint32_t csa_mask;
} pgs_clut_load;

/* Whether a TEX0 write (@tex0) loads the CLUT: a palette format, and CLD
 * asking for it (comparing against, or setting, @cached_cbp as CLD says;
 * nothing is touched for another format). The load into @load. */
int pgs_clut_load_check(uint64_t tex0, uint32_t cached_cbp[2], pgs_clut_load *load);

/* What a forwarded CLUT reads. */
typedef struct pgs_clut_forward_state
{
	uint64_t tex0;           /* the context's TEX0 */
	uint64_t frame;          /* the render pass instance's FRAME */
	uint32_t color_write_mask;
	uint32_t vram_size;
	uint64_t draw_tex1;      /* TEX1 of the context PRIM draws with */
	PrimitiveAttribute *prims; /* the pass's (a forwarded pair's bbs cleared) */
	uint32_t primitive_count;
	uint32_t current_instance;
	const StateVector *state_vectors;
	const uint64_t *tex_sources; /* TEX0 and CLAMP of each */
	uint32_t num_tex_sources;
	const VertexPosition *positions;
	const VertexAttribute *attributes;
	const int32_t *scissor_lo, *scissor_hi;
} pgs_clut_forward_state;

/* A palette the last two primitives drew into the frame as two lines of
 * eight pixels (DECAL from a 32-bit texture, point sampled, every RGB
 * written) and loaded straight after is read from the lines' texture: each
 * entry from the texel the line put there. Without this every such palette
 * ends the render pass. @upload and @width/@height become that read where
 * it can be done; then the pair before, if nothing of the frame was drawn
 * since, need not be drawn (its bbs emptied), and @forwarded_lines is the
 * pair's first. 1 where it was. */
int pgs_clut_forward(const pgs_clut_forward_state *state, pgs_palette_upload *upload, uint32_t *width,
	uint32_t *height, uint32_t *forwarded_lines);

#ifdef __cplusplus
}
}
#endif

#endif
