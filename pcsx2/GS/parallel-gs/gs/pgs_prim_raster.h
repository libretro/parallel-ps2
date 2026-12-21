/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* Where a primitive lands (for the middle of the drawing kick,
 * pgs_gs_kick.inc): the scissor a context's registers
 * give, the pixel box a primitive covers inside it, its shape's state
 * bits, the shift that wraps it past the frame buffer's edge, and the
 * render pass box it grows. Inline, as they run for every primitive. MSVC
 * C89; positions are int32 pairs (VertexPosition's first 8 bytes). */

#ifndef PGS_PRIM_RASTER_H_
#define PGS_PRIM_RASTER_H_

#include <stdint.h>
#include "shaders/data_structures.h"
#include "pgs_vertex_kernels.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* The scissor of SCISSOR @scissor ({ SCAX0, SCAY0 } to { SCAX1, SCAY1 }),
 * its right edge cut to the width FRAME's FBW @fbw gives (FBW 0 taken as
 * 1: no reason to draw past one page's width, and duplicated page writes
 * would wreak havoc), and whether that cut makes writes wrap to the next
 * page row. */
static PGS_KICK_INLINE void pgs_scissor_derive(uint64_t scissor, uint32_t fbw, int32_t *lo, int32_t *hi,
	int32_t *hi_x_fb, int *can_wrap)
{
	const int32_t fb_width = (int32_t)(fbw ? fbw : 1u) * PGS_BUFFER_WIDTH_SCALE;
	lo[0] = (int32_t)(scissor & 2047u);
	lo[1] = (int32_t)((scissor >> 32) & 2047u);
	hi[0] = (int32_t)((scissor >> 16) & 2047u);
	hi[1] = (int32_t)((scissor >> 48) & 2047u);
	*hi_x_fb = hi[0] < fb_width - 1 ? hi[0] : fb_width - 1;
	*can_wrap = fbw != 0 && *hi_x_fb < hi[0];
}

/* The pixels the primitive @p0 @p1 (and @p2 when @use_p2) covers, in
 * @bb { x0, y0, x1, y1 } inside the scissor @sci_lo @sci_hi: the
 * subpixel box tightened by top-left rules (@snap added to its low
 * corner, 0 where rendering is field aware), and a pixel wider all round
 * where @expand (lines, and AA1's feathered edges). @pre_lo @pre_hi get
 * the subpixel box. Returns zero when nothing is left (the scissor clips
 * it away). */
static PGS_KICK_INLINE int pgs_prim_bb(const void *p0, const void *p1, const void *p2, int use_p2, int32_t snap,
	int expand, const int32_t *sci_lo, const int32_t *sci_hi, int32_t *pre_lo, int32_t *pre_hi, int32_t *bb)
{
	int32_t lo[2], hi[2];
	pgs_pair_min_max3(p0, p1, p2, use_p2, lo, hi);
	pre_lo[0] = lo[0]; pre_lo[1] = lo[1];
	pre_hi[0] = hi[0]; pre_hi[1] = hi[1];

	lo[0] = (lo[0] + snap) >> PGS_SUBPIXEL_BITS;
	lo[1] = (lo[1] + snap) >> PGS_SUBPIXEL_BITS;
	hi[0] = (hi[0] - 1) >> PGS_SUBPIXEL_BITS;
	hi[1] = (hi[1] - 1) >> PGS_SUBPIXEL_BITS;
	if (expand)
	{
		lo[0] -= 1; lo[1] -= 1;
		hi[0] += 1; hi[1] += 1;
	}

	pgs_pair_clamp(sci_lo, sci_hi, lo, hi);
	bb[0] = lo[0]; bb[1] = lo[1];
	bb[2] = hi[0]; bb[3] = hi[1];
	return bb[2] >= bb[0] && bb[3] >= bb[1];
}

/* A primitive's state word @state with its shape's bits: sprites (and
 * points and lines drawn as sprites) are snapped, unsampled
 * parallelograms; lines are parallelograms that, with AA1 coverage,
 * never write Z; points interpolate nothing and stay snapped (games can
 * rely on the rounding for an exact pixel). @instance is the render pass
 * instance it draws to. */
static PGS_KICK_INLINE uint32_t pgs_prim_shape_state(uint32_t state, int sprite, int line, int point,
	uint32_t instance)
{
	if (sprite)
	{
		state |= (1u << STATE_BIT_PARALLELOGRAM) | (1u << STATE_BIT_SPRITE) |
		         (1u << STATE_BIT_SNAP_RASTER) | (1u << STATE_BIT_SNAP_ATTRIBUTE);
		state &= ~(1u << STATE_BIT_MULTISAMPLE);
	}
	else if (line)
	{
		state |= (1u << STATE_BIT_PARALLELOGRAM) | (1u << STATE_BIT_LINE);
		if ((state & (1u << STATE_BIT_MULTISAMPLE)) != 0)
			state &= ~(1u << STATE_BIT_Z_WRITE);
	}

	if (point)
		state |= (1u << STATE_BIT_FIX) | (1u << STATE_BIT_SNAP_RASTER) | (1u << STATE_BIT_SNAP_ATTRIBUTE);

	return state | instance << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
}

/* A primitive drawn past the frame buffer's width (@bb starting beyond
 * @hi_x_fb) shows on the next page row: @bb moved a page row down and
 * the frame buffer's width (@x_offset, negative) left until it starts
 * inside, the pixels it moved returned in @shift_x @shift_y (0 when it
 * did not), then cut to the width. Not right where only part of it
 * wraps, which nothing known does. Returns zero when nothing is left. */
static PGS_KICK_INLINE int pgs_prim_fb_wrap(int32_t *bb, int32_t hi_x_fb, int32_t x_offset, int32_t y_offset,
	int32_t *shift_x, int32_t *shift_y)
{
	*shift_x = 0;
	*shift_y = 0;
	/* overwhelmingly once round, so no division */
	while (bb[0] > hi_x_fb)
	{
		bb[0] += x_offset; bb[2] += x_offset;
		bb[1] += y_offset; bb[3] += y_offset;
		*shift_x += x_offset;
		*shift_y += y_offset;
	}
	if (bb[2] > hi_x_fb)
		bb[2] = hi_x_fb;
	if (bb[0] < 0)
		bb[0] = 0;
	return bb[2] >= bb[0];
}

/* Grow the render pass instance's box @current to hold @bb; nonzero if
 * it grew (its pages are damaged again). */
static PGS_KICK_INLINE int pgs_bb_grow(int32_t *current, const int32_t *bb)
{
	int grew = 0;
	if (bb[0] < current[0]) { current[0] = bb[0]; grew = 1; }
	if (bb[1] < current[1]) { current[1] = bb[1]; grew = 1; }
	if (bb[2] > current[2]) { current[2] = bb[2]; grew = 1; }
	if (bb[3] > current[3]) { current[3] = bb[3]; grew = 1; }
	return grew;
}

#ifdef __cplusplus
}
}
#endif

#endif
