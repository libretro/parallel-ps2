/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* Backbuffer promotion (pgs_backbuffer.c, was the heart of
 * GSInterface::promote_render_pass_to_backbuffer): whether a render pass
 * instance that wrote a frame buffer scanned out is a blit of one
 * texture, and the region of the texture it blits, to show in its
 * place; and the ubershader's per-pass choices, beside it in GSRenderer. */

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

/* Where a render pass instance whose depth buffer aliases its frame
 * buffer's pages needs care (of @num_prims primitives @prims, those of
 * instance @instance): the first and last primitives that test or write
 * depth (UINT32_MAX and 0 for none), and the last that writes it
 * (@single_step: any does, so depth and colour fight and primitives are
 * shaded one at a time up to it). Indices count from @prims. */
typedef struct pgs_alias_scan
{
	uint32_t first_z_sensitive, last_z_sensitive, last_single_step;
	int single_step;
} pgs_alias_scan;

void pgs_shading_alias_scan(const PrimitiveAttribute *prims, uint32_t num_prims, uint32_t instance,
	pgs_alias_scan *scan);

/* The ubershader variant flags (VARIANT_FLAG_*) of a pass: @feedback 0
 * for none, 1 for colour, 2 for depth. */
uint32_t pgs_shading_variant_flags(int has_aa1, int has_scanmsk, int has_primitive_range, int feedback,
	int super_sample_reference, int texture_array);

/* A render pass's instances run together until a primitive's instance
 * collides with one already running (@hazard_mask[i]: a bit for each
 * instance i collides with): the run from primitive *@cursor of the
 * @num_prims @prims, @count long, of the instances set in @active.
 * Returns 0 when there are no more; between two runs, the second waits
 * for the first. */
int pgs_instance_next_run(const PrimitiveAttribute *prims, uint32_t num_prims, const uint8_t *hazard_mask,
	uint32_t *cursor, uint32_t *base, uint32_t *count, uint32_t *active);

/* Each of @num_instances instances' first and last primitive of the
 * @num_prims @prims (@lo UINT32_MAX for one with none). */
void pgs_instance_ranges(const PrimitiveAttribute *prims, uint32_t num_prims, uint32_t num_instances, uint32_t *lo,
	uint32_t *hi);

#ifdef __cplusplus
}
}
#endif

#endif
