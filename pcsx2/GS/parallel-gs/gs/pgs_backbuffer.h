/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* Backbuffer promotion (pgs_backbuffer.c, was the heart of
 * GSInterface::promote_render_pass_to_backbuffer): whether a render pass
 * instance that wrote a frame buffer scanned out is a blit of one
 * texture, and the region of the texture it blits, to show in its
 * place. */

#ifndef PGS_BACKBUFFER_H_
#define PGS_BACKBUFFER_H_

#include <stdint.h>
#include "shaders/data_structures.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* The one texture instance @instance's primitives (of @num_prims in
 * @prims, their state vectors in @state_vectors) all sample, if they are
 * all textured sprites on one of the pass's @num_textures (no feedback);
 * UINT32_MAX if not, or if the instance drew nothing. */
uint32_t pgs_backbuffer_blit_texture(const PrimitiveAttribute *prims, uint32_t num_prims,
	const StateVector *state_vectors, uint32_t instance, uint32_t num_textures);

/* The texels those sprites read from a texture of @size (width, height
 * as floats; @attrs three per primitive), from their first two vertices'
 * UV or STQ: a crude heuristic, the box sampled. Returns zero if a Q
 * makes it uncomputable. */
int pgs_backbuffer_blit_region(const PrimitiveAttribute *prims, const VertexAttribute *attrs, uint32_t num_prims,
	uint32_t instance, const float *size, int32_t *lo, int32_t *hi);

/* The region @lo @hi snapped for a field blit (a top within two lines of
 * 0 is 0; a bottom within two of a doubled standard height is that
 * height), each corner clamped into the texture's @width @height.
 * Returns whether anything is left. */
int pgs_backbuffer_blit_snap(int32_t *lo, int32_t *hi, int32_t width, int32_t height);

#ifdef __cplusplus
}
}
#endif

#endif
