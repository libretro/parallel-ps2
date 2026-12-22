/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a render pass binds before its work is recorded (pgs_bind.c, was
 * GSRenderer's bind_* and allocate_scratch_buffers*): its textures and
 * their descriptions, the frame's resources and state vectors, each
 * instance's constants, and the device scratch its passes work in,
 * across the four command buffers a pass records into. Every range is
 * written once and bound where it is by the command buffers after it.
 * MSVC C89. */

#ifndef PGS_BIND_H_
#define PGS_BIND_H_

#include <stdint.h>
#include "pgs_dispatch.h"

struct granite_bindless_pool;
struct granite_buffer_view;
struct granite_block_allocation;

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

typedef struct pgs_bind_ctx
{
	/* the renderer as the passes read it; its cmd is the shading's */
	const pgs_dispatch_ctx *dispatch;
	/* the command buffers recorded before it (heuristic NULL when no
	 * instance super-samples) */
	struct granite_cmdbuf *triangle_setup;
	struct granite_cmdbuf *heuristic;
	struct granite_cmdbuf *binning;
	uint8_t has_16bit;      /* primitive list entries of 16 bits */
	uint8_t has_indexing;   /* bindless textures, else a fixed array */

	/* @size bytes of the renderer's device scratch: their offset, the
	 * buffer in *@buffer */
	VkDeviceSize (*scratch_alloc)(void *user, VkDeviceSize size, const struct granite_buffer_handle **buffer);
	/* The same of a buffer that holds nothing but what is dispatched
	 * from, and read by those dispatches: no buffer they write, which
	 * D3D12 asks of indirect arguments. */
	VkDeviceSize (*indirect_alloc)(void *user, VkDeviceSize size, const struct granite_buffer_handle **buffer);
	/* the 16 bytes at @offset of @buffer cleared before the frame's work */
	void (*qword_clear)(void *user, const struct granite_buffer_handle *buffer, VkDeviceSize offset);
	/* The bindless pool: the current one (one taken if there is none),
	 * or with @fresh, the current one retired and a new one taken. NULL
	 * when there is none to be had. */
	struct granite_bindless_pool *(*bindless_pool)(void *user, int fresh);
	void *user;

	/* the frame's resources */
	const struct granite_buffer_view *fixed_rcp_lut;
	const struct granite_buffer_view *float_rcp_lut;
	const struct granite_image_handle *phase_lut;
	const struct granite_image_handle *blank_texture;
	/* the primitives' attributes as uploaded */
	pgs_buffer_range pos, attr, prim;
} pgs_bind_ctx;

/* @rp's texture descriptions (into the binning's constants, *@tex_infos)
 * and its textures bound. Whether one is an array in *@has_array, the
 * first descriptor the shading indexes from in *@bindless_base. */
void pgs_bind_textures(const pgs_bind_ctx *ctx, const pgs_render_pass *rp,
	struct granite_block_allocation *tex_infos, uint8_t *has_array, uint32_t *bindless_base);

/* The state vectors (into triangle setup's constants, *@states) and the
 * frame's resources bound. */
void pgs_bind_frame_resources(const pgs_bind_ctx *ctx, const pgs_render_pass *rp,
	struct granite_block_allocation *states);

/* @instance's constants (into the binning's constants). */
void pgs_bind_frame_resources_instanced(const pgs_bind_ctx *ctx, const pgs_render_pass *rp, uint32_t instance,
	uint32_t num_primitives, uint32_t bindless_base);

/* The pass's primitive setup, transformed attributes and single-sample
 * heuristic in device scratch; the heuristic's range in *@heuristic
 * where an instance super-samples (else left). */
void pgs_bind_scratch(const pgs_bind_ctx *ctx, const pgs_render_pass *rp, pgs_buffer_range *heuristic);

/* @instance's coarse tile counts and lists and its work lists in device
 * scratch; the work lists' ranges in *@single_sample and, where it
 * super-samples, *@super_sample (else left). */
void pgs_bind_scratch_instanced(const pgs_bind_ctx *ctx, const pgs_render_pass *rp, uint32_t instance,
	uint32_t num_primitives, pgs_buffer_range *single_sample, pgs_buffer_range *super_sample);

/* A reference to @range's own buffer in *@held (the one held before
 * dropped). The range's buffer, not the scratch's current one: a later
 * allocation may have filled the arena and moved the scratch on, leaving
 * an earlier range's offset in the buffer it was cut from. */
void pgs_buffer_range_hold(struct granite_buffer_handle **held, const pgs_buffer_range *range);

#ifdef __cplusplus
}
}
#endif

#endif
