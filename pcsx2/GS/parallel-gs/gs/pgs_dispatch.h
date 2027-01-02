/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The render passes' compute work as recorded into a command buffer
 * (pgs_dispatch.c, was GSRenderer's dispatch_* methods): triangle setup,
 * the single-sample heuristic, binning and its subgroup choice, the
 * read-only copy of a depth buffer, shading, VRAM transfers, the CPU
 * and GPU VRAM copies, texture analysis and uploads, the CRTC circuits'
 * sampling and the weave of fields, the palette writes and the queued
 * qword clears. What
 * they read of the renderer comes in a pgs_dispatch_ctx filled by the
 * caller for the call. MSVC C89. */

#ifndef PGS_DISPATCH_H_
#define PGS_DISPATCH_H_

#include <stdint.h>
#include "../Granite/vulkan/vulkan_headers.h"
#include "shaders/data_structures.h"
#include "pgs_render_pass.h"
#include "pgs_copy.h"
#include "pgs_scanout.h"
#include "pgs_palette_memo.h"

/* The specialisation constants the dynamic ubershader keeps: the sampling
 * rate (0, 1) and the VRAM mask (4). */
#define PGS_DYNAMIC_SPEC_MASK ((1u << 0) | (1u << 1) | (1u << 4))

/* vram_copy's SOURCE_FMT (SOURCE_FMT_DYNAMIC there, no PSM) for a source
 * format read from the copy's descriptor. */
#define VRAM_COPY_SOURCE_DYNAMIC 0xffffffffu

struct granite_cmdbuf;
struct granite_image_handle;
struct granite_object_caches;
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

	/* texture uploads: the CLUT; render passes: their cache */
	const struct granite_buffer_handle *clut;
	struct granite_object_caches *caches;
} pgs_dispatch_ctx;

/* A qword of a buffer to clear (without buffer device addresses: by
 * fills), the buffer's reference held by the queue. */
typedef struct pgs_qword_fill
{
	const struct granite_buffer_handle *buffer;
	VkDeviceSize offset;
} pgs_qword_fill;

/* A texture's analysis for sampler feedback, as sampler_feedback.comp
 * reads it (std140). */
#define PGS_TEXTURE_ANALYSIS_ENABLED_BIT 1u
/* (without buffer device addresses, offsets: the first in the buffer of
 * the dispatches, the others in that of the lists) */
typedef struct pgs_texture_analysis
{
	VkDeviceAddress indirect_dispatch_va;
	VkDeviceAddress indirect_workgroups_va;
	VkDeviceAddress indirect_bitmask_va;
	uvec2 size_minus_1;
	uint32_t base_xy;
	uint32_t block_stride_layers;
	uint32_t flags;
	uint32_t padding;
} pgs_texture_analysis;

/* A buffer range a pass reads (bound as it is). */
typedef struct pgs_buffer_range
{
	const struct granite_buffer_handle *buffer;
	VkDeviceSize offset;
	VkDeviceSize size;
} pgs_buffer_range;

/* A texture upload: the image and its registers' bits, where the texture
 * starts (@base0, in blocks), its source (a CPU scratch copy of its page,
 * or VRAM when that buffer is NULL) and, with sampler feedback, the
 * indirection (the blocks to upload, dispatched from @indirect). */
typedef struct pgs_texture_upload_source
{
	const struct granite_image_handle *image;
	uint64_t tex0, texa, clamp, miptbp1_3, miptbp4_6;
	uint32_t rect_x, rect_y;
	uint32_t rect_width, rect_height;
	uint32_t base0;
	uint32_t palette_bank, latest_palette_bank;
	uint32_t samples;
	uint64_t hash;
	pgs_buffer_range scratch;
	pgs_buffer_range indirection;
	const struct granite_buffer_handle *indirect;
	VkDeviceSize indirect_offset;
} pgs_texture_upload_source;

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

/* The blocks set in @masks[@first_word, @num_words) (each word cleared)
 * copied from @src to @dst, @block_size bytes each, runs that touch
 * merged; with @invalidate_super_sampling, their super-sampling state
 * (VRAM size on) cleared. */
void pgs_dispatch_copy_blocks(const pgs_dispatch_ctx *ctx, const struct granite_buffer_handle *dst,
	const struct granite_buffer_handle *src, uint32_t *masks, size_t first_word, size_t num_words,
	int invalidate_super_sampling, uint32_t block_size);

/* Sampler feedback over @rp's primitives: the @num analyses written into
 * constant data, the pass's state vectors and texture descriptions bound
 * as triangle setup has them. @dispatches and @lists: what the analyses'
 * offsets are in, NULL where they are addresses. */
void pgs_dispatch_texture_analysis(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	struct granite_program *program, const pgs_texture_analysis *analysis, uint32_t num,
	const pgs_buffer_range *states, const pgs_buffer_range *tex_infos,
	const pgs_buffer_range *dispatches, const pgs_buffer_range *lists);

/* A texture's levels uploaded with @program (the super-sampled one for
 * more than one sample). 0, with nothing dispatched, for a CPU scratch
 * upload with super-sampling, which should never happen. */
int pgs_dispatch_upload_texture(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const pgs_texture_upload_source *upload);

/* A CRTC circuit sampled into @image (an attachment) from DISPFB
 * @dispfb's frame buffer in VRAM, or from @promoted, with @program (and
 * @promoted_program): @rect from pgs_circuit_rect, @super_samples, the
 * scanout's scale and its tent filter. */
void pgs_dispatch_sample_crtc_circuit(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	struct granite_program *promoted_program, const struct granite_image_handle *image, uint64_t dispfb,
	const pgs_sampling_rect *rect, uint32_t super_samples, uint32_t scale_x_log2, uint32_t scale_y_log2,
	int filtered, const struct granite_image_handle *promoted);
void pgs_dispatch_sample_crtc_circuit_gpu24(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const struct granite_image_handle *image, uint64_t dispfb, const pgs_sampling_rect *rect, uint32_t super_samples,
	uint32_t scale_x_log2, uint32_t scale_y_log2);

/* The four @fields woven into @image at field @phase with @method, left
 * in @dst_layout for @dst_stage / @dst_access. */
void pgs_dispatch_weave(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const struct granite_image_handle *image, const struct granite_image_handle *const *fields, uint32_t phase,
	uint32_t method, VkImageLayout dst_layout, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access);

/* The @count palette @uploads written into the CLUT with @program, on
 * instances from @base_instance + 1 on (mod @instances): their
 * descriptors into constant data, a dispatch per batch (pgs_clut.c). */
void pgs_dispatch_palette_upload(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const pgs_palette_upload *uploads, uint32_t count, uint32_t base_instance, uint32_t instances);

/* The @count queued qword clears as fills, neighbouring qwords of one
 * buffer as one. */
void pgs_dispatch_qword_fills(const pgs_dispatch_ctx *ctx, const pgs_qword_fill *fills, size_t count);

/* @count qword clears by address (the addresses at @offset of @list),
 * with @program; @max_groups_x the device's workgroup count limit. */
void pgs_dispatch_qword_clears(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const struct granite_buffer_handle *list, VkDeviceSize offset, uint32_t count, uint32_t max_groups_x);

#ifdef __cplusplus
}
}
#endif

#endif
