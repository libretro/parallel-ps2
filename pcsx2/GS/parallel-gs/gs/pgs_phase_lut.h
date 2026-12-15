/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's phase LUT (pgs_phase_lut.c), for C and C++: per sub-pixel
 * position of a super-sampled pixel, the samples a resolve reads and
 * their weights, as the ubershader lays the samples out. */

#ifndef PGS_PHASE_LUT_H_
#define PGS_PHASE_LUT_H_

#include <stdint.h>

#define PGS_PHASE_LUT_GRID 64

#ifdef __cplusplus
extern "C" {
#endif

/* Fills the LUT's two levels, R32G32 texels in rows:
 *   lut      (PGS_PHASE_LUT_GRID square): .x the four nearest samples'
 *            IDs and their texel offsets, .y their weights in unorm8x4
 *            summing to 255;
 *   nearest  (half that square): .x the one nearest sample's ID.
 * Every texel of both is stored once and never read back, so they can be
 * an upload buffer's write-combined memory.
 * For sampling rates (log2) x and y, a resolve's at least two samples.
 * Every texel is written. */
void pgs_phase_lut_build(uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,
	uint32_t lut[PGS_PHASE_LUT_GRID][PGS_PHASE_LUT_GRID][2],
	uint32_t nearest[PGS_PHASE_LUT_GRID / 2][PGS_PHASE_LUT_GRID / 2][2]);

#ifdef __cplusplus
}
#endif

#endif
