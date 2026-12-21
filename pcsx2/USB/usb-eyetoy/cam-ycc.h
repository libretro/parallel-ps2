/* SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team */
/* SPDX-License-Identifier: GPL-3.0+ */

#pragma once

#include "common/Pcsx2Defs.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The largest picture the device asks for, each way */
#define EYETOY_YCC_MAX_DIM 640

/* A camera frame as the frontend's planar 4:2:0 YCbCr (NV12, NV21 or
 * I420), read where it lies while the frame callback runs: the encoders
 * take their samples from it at the device's size, nearest neighbour,
 * mirrored and turned upright as the frame asks, with no picture made of
 * it first.
 *
 * Destination pixel (x, y) reads luma column col_x[x] + col_y[y] and row
 * row_x[x] + row_y[y], which covers the four rotations; chroma is the same
 * position halved. */
typedef struct eyetoy_ycc_picture
{
	const u8* planes[3];
	size_t strides[3];
	size_t chroma_step;
	/* To full range: y = ky * (Y - y0), cb = kc * (Cb - 128) and cr
	 * likewise; then, for BT.709, the 601 from the 709 */
	float ky, y0, kc;
	int bt709;
	int col_x[EYETOY_YCC_MAX_DIM], row_x[EYETOY_YCC_MAX_DIM];
	int col_y[EYETOY_YCC_MAX_DIM], row_y[EYETOY_YCC_MAX_DIM];
} eyetoy_ycc_picture;

/* The sample at (x, y) as full range BT.601: luma 0..255, chroma centred
 * on 0, as an RGB picture's would come to */
static PCSX2_INLINE void eyetoy_ycc_sample(const eyetoy_ycc_picture* p, int x, int y, float* yo, float* cbo, float* cro)
{
	const int col = p->col_x[x] + p->col_y[y];
	const int row = p->row_x[x] + p->row_y[y];
	const size_t c = (size_t)(row >> 1) * p->strides[1] + (size_t)(col >> 1) * p->chroma_step;
	const size_t d = (size_t)(row >> 1) * p->strides[2] + (size_t)(col >> 1) * p->chroma_step;
	float yy = p->ky * ((float)p->planes[0][(size_t)row * p->strides[0] + (size_t)col] - p->y0);
	float cb = p->kc * ((float)p->planes[1][c] - 128.0f);
	float cr = p->kc * ((float)p->planes[2][d] - 128.0f);
	if (p->bt709)
	{
		/* (709 to RGB to 601, folded into one matrix) */
		const float y601 = yy + 0.10158f * cb + 0.19608f * cr;
		const float cb601 = 0.98985f * cb - 0.11065f * cr;
		const float cr601 = -0.07245f * cb + 0.98340f * cr;
		yy = y601;
		cb = cb601;
		cr = cr601;
	}
	*yo = yy;
	*cbo = cb;
	*cro = cr;
}

/* Fills p for a dst_w x dst_h picture from a src_w x src_h frame that
 * turns `rotation` degrees clockwise to stand upright. Returns false for a
 * frame it cannot read (no planes, no size, an unknown rotation). */
bool eyetoy_ycc_setup(eyetoy_ycc_picture* p, const u8* const planes[3], const size_t strides[3], size_t chroma_step,
	int src_w, int src_h, unsigned rotation, bool full_range, bool bt709, int dst_w, int dst_h, bool mirror);

#ifdef __cplusplus
}
#endif
