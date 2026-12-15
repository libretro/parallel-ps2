/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* Whether a draw's texture is its frame or depth buffer, read back while
 * written (pgs_feedback.c, was GSInterface::update_color_feedback_state).
 * Registers are passed as their 64 bits, as the GS has them. */

#ifndef PGS_FEEDBACK_H_
#define PGS_FEEDBACK_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What the state of a draw is, for the check. */
typedef struct pgs_feedback_input
{
	/* the context's */
	uint64_t prim, tex0, tex1, clamp, frame, zbuf;
	/* the texture's base block (RR5's render texture base where the game
	 * draws to a field) */
	uint32_t texture_base;
	/* the render pass instance's frame and depth buffer, and whether it
	 * writes and reads depth */
	uint64_t pass_frame, pass_zbuf;
	int pass_z_write, pass_z_sensitive;
	/* whether this draw reads or writes depth */
	int z_sensitive;
	int disable_mipmaps;
	uint32_t vram_size;
} pgs_feedback_input;

/* Where a texture could straddle into a buffer it does not start at: the
 * pages from its base that are safe to read. */
typedef struct pgs_potential_feedback
{
	uint32_t base_page;
	uint32_t page_width_log2;
	uint32_t page_height_log2;
	uint32_t page_stride;
	uint32_t width_bias;
	uint32_t max_safe_page;
} pgs_potential_feedback;

typedef struct pgs_feedback_result
{
	int color;     /* the texture is the frame buffer */
	int depth;     /* the texture is the depth buffer */
	int awkward;   /* the frame buffer, swizzled differently: no caching */
	int potential; /* it might straddle into either (in @potential) */
	int potential_channel_shuffle;
	/* the state must be checked again every draw (true feedback depends
	 * on each primitive's UVs) */
	int recheck_every_draw;
} pgs_feedback_result;

/* @potential is written only when the result has potential set. */
void pgs_feedback_check(const pgs_feedback_input *in, pgs_feedback_result *out, pgs_potential_feedback *potential);

#ifdef __cplusplus
}
#endif

#endif
