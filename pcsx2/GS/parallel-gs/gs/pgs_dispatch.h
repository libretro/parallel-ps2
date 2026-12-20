/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The render passes' compute work as recorded into a command buffer
 * (pgs_dispatch.c, was GSRenderer's dispatch_* methods): triangle setup,
 * the single-sample heuristic, binning and its subgroup choice, the
 * read-only copy of a depth buffer, shading, and VRAM transfers. What
 * they read of the renderer comes in a pgs_dispatch_ctx filled by the
 * caller for the call. MSVC C89. */

#ifndef PGS_DISPATCH_H_
#define PGS_DISPATCH_H_

#include <stdint.h>
#include "../Granite/vulkan/vulkan_headers.h"
#include "shaders/data_structures.h"
#include "pgs_render_pass.h"
#include "pgs_copy.h"

/* The specialisation constants the dynamic ubershader keeps: the sampling
 * rate (0, 1) and the VRAM mask (4). */
#define PGS_DYNAMIC_SPEC_MASK ((1u << 0) | (1u << 1) | (1u << 4))

/* vram_copy's SOURCE_FMT (SOURCE_FMT_DYNAMIC there, no PSM) for a source
 * format read from the copy's descriptor. */
#define VRAM_COPY_SOURCE_DYNAMIC 0xffffffffu

struct granite_cmdbuf;
struct granite_program;
struct granite_buffer_handle;
struct granite_subgroup_caps;

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

typedef struct pgs_dispatch_ctx
{
	struct granite_cmdbuf *cmd;
	/* VRAM: its buffer (the upper half the read-only cache) and size */
	const struct granite_buffer_handle *vram;
	uint32_t vram_size;
	/* the pass's primitives, as the host wrote them */
	const PrimitiveAttribute *prim;
	const VertexPosition *pos;
	const VertexAttribute *attr;
	/* the device */
	const struct granite_subgroup_caps *subgroup_caps;
	uint32_t subgroup_size;
	uint32_t max_workgroup_size_x;
	uint32_t max_workgroup_invocations;
	/* the renderer's state */
	uint8_t bound_texture_has_array;
	uint8_t field_aware_super_sampling;
	uint8_t super_sampled_copies_only;
	uint8_t debug_markers;
	uint8_t can_super_sample; /* VRAM has room for the samples */

	/* shading: the ubershader, the dynamic one taken while a dispatch's
	 * own variant is not built, and the work lists (an indirect count,
	 * the list 256 bytes on) */
	struct granite_program *ubershader;
	struct granite_program *ubershader_dynamic;
	const struct granite_buffer_handle *work_list_single_sample;
	VkDeviceSize work_list_single_sample_offset;
	const struct granite_buffer_handle *work_list_super_sample;
	VkDeviceSize work_list_super_sample_offset;

	/* The variant builder (NULL when not running): true when the pipeline
	 * the command buffer's state stands for is not built yet, asked of the
	 * builder if it is not asked yet (and with @record listed for the
	 * next session). */
	int (*variant_missing)(void *user, struct granite_cmdbuf *cmd, int record);
	void *user;
} pgs_dispatch_ctx;

/* The hierarchical binning factor for @num_primitives over the coarse
 * tiles (1 on Apple, whose Metal drivers break with it). */
uint32_t pgs_dispatch_hierarchical_binning(const pgs_dispatch_ctx *ctx, uint32_t num_primitives,
	uint32_t coarse_tiles_width, uint32_t coarse_tiles_height);

/* Triangle setup over every primitive of @rp, its instances' opaque
 * frame masks written to @opaque_fbmasks (PGS_MAX_RENDER_PASS_INSTANCES,
 * bound by the caller). */
void pgs_dispatch_triangle_setup(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	struct granite_program *program, uint32_t *opaque_fbmasks);

/* For every super-sampled instance, the heuristic, dispatched by the
 * counts at @indirect + @indirect_offset. */
void pgs_dispatch_single_sample_heuristic(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	struct granite_program *program, VkBuffer indirect, VkDeviceSize indirect_offset);

/* The subgroup size binning with @hier_factor runs at, and its
 * workgroup size (specialisation constant 0). */
void pgs_dispatch_binning_subgroup_config(const pgs_dispatch_ctx *ctx, uint32_t hier_factor);

/* Binning of @instance's primitives [@base_primitive, + @num_primitives). */
void pgs_dispatch_binning(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp, struct granite_program *program,
	uint32_t instance, uint32_t base_primitive, uint32_t num_primitives);

/* @instance's depth buffer (as @depth_psm) copied, page runs at a time,
 * into the read-only upper half of VRAM, for every sample slice. */
void pgs_dispatch_cache_read_only_depth(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp, uint32_t depth_psm,
	uint32_t instance);

/* @instance's primitives [@base_primitive, + @num_primitives) shaded:
 * in order, a primitive at a time, or in runs between the read-only
 * depth copies, where depth and colour share pages. Returns the
 * dispatches that took the dynamic ubershader. */
uint32_t pgs_dispatch_shading(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp, uint32_t instance,
	uint32_t base_primitive, uint32_t num_primitives);

/* The transfers @dispatch_order[0, @num_dispatches) of @copies (each
 * @copy_stride bytes on from the last, a pgs_copy_descriptor at its
 * start), all of one pipeline key, dispatched with @program: their work
 * items written into constant data, a dispatch each time it fills. With
 * @prepare_only, the copies' first pass. @source is bound as the source
 * (NULL: read by address). Returns 1 when the source format is read at
 * run time (its pipeline not built), else 0. */
int pgs_dispatch_copy_vram(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const void *copies, size_t copy_stride, const uint32_t *dispatch_order, uint32_t num_dispatches,
	const struct granite_buffer_handle *source, const struct granite_buffer_handle *copy_atomics,
	const struct granite_buffer_handle *copy_payloads, int prepare_only);

#ifdef __cplusplus
}
}
#endif

#endif
