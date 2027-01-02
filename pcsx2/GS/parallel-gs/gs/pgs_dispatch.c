/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The render passes' compute work (was GSRenderer::dispatch_*): see
 * pgs_dispatch.h. MSVC C89. */

#include <stdio.h>
#include <string.h>

#include "pgs_dispatch.h"
#include "pgs_util.h"
#include "pgs_scanout.h"
#include "pgs_backbuffer.h"
#include "pgs_clut.h"
#include "shaders/swizzle_utils.h"
#include "../Granite/vulkan/cmdbuf.h"
#include "../Granite/vulkan/command_record.h"
#include "../Granite/vulkan/buffer_create.h"
#include "../Granite/vulkan/image_make.h"
#include "../Granite/vulkan/object_cache.h"
#include "../Granite/vulkan/cmdbuf_handles.h"
#include "../Granite/vulkan/pipeline_build.h"
#include "../Granite/util/logging.h"

/* (the label colour the renderer's labels take) */
static const float pgs_dispatch_label_color[4] = { 1.0f, 0.8f, 0.8f, 1.0f };

/* a depth format's buckets: 1 for 16-bit, 2 for 24-bit, 3 for 32-bit; 0
 * for none known */
static uint32_t pgs_dispatch_depth_bucket(uint32_t depth_psm)
{
	switch (depth_psm)
	{
	case PSMZ16S:
	case PSMZ16:
		return 1;
	case PSMZ24:
		return 2;
	case PSMZ32:
		return 3;
	default:
		return 0;
	}
}

/* (if Z is not known, a 24-bit range is assumed: without a Z buffer
 * there are rarely proper 3D objects anyway) */
static uint32_t pgs_dispatch_instance_depth_psm(const pgs_render_pass_instance *inst)
{
	return inst->z_sensitive ? (pgs_zbuf_psm(inst->fb.zbuf) | PGS_ZBUF_PSM_MSB) : (uint32_t)PSMZ24;
}

static int pgs_dispatch_might_field_render(const pgs_render_pass *rp, uint32_t instance)
{
	return pgs_instance_might_field_render(rp->instances[instance].base_y, rp->instances[instance].coarse_tiles_height,
	                                       rp->coarse_tile_size_log2);
}

uint32_t pgs_dispatch_hierarchical_binning(const pgs_dispatch_ctx *ctx, uint32_t num_primitives,
	uint32_t coarse_tiles_width, uint32_t coarse_tiles_height)
{
#ifdef __APPLE__
	/* Broken Metal drivers cannot deal with the hierarchical binning. */
	(void)ctx;
	(void)num_primitives;
	(void)coarse_tiles_width;
	(void)coarse_tiles_height;
	return 1;
#else
	return pgs_hierarchical_binning(num_primitives, coarse_tiles_width, coarse_tiles_height, ctx->subgroup_size,
	                                ctx->max_workgroup_invocations);
#endif
}

void pgs_dispatch_triangle_setup(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	struct granite_program *program, uint32_t *opaque_fbmasks)
{
	struct
	{
		uint32_t num_primitives;
		uint32_t z_shift_to_bucket;
		uint32_t rp_is_blur_mask;
	} push;
	granite_cmdbuf *cmd = ctx->cmd;
	uint32_t sampling_rate_x_log2 = 0;
	uint32_t sampling_rate_y_log2 = 0;
	int allow_field_render = 0;
	uint32_t i;

	memset(&push, 0, sizeof(push));
	push.num_primitives = rp->num_primitives;

	for (i = 0; i < rp->num_instances; i++)
	{
		const pgs_render_pass_instance *inst = &rp->instances[i];
		const uint32_t bucket = pgs_dispatch_depth_bucket(pgs_dispatch_instance_depth_psm(inst));

		opaque_fbmasks[i] = inst->opaque_fbmask;
		if (bucket)
			push.z_shift_to_bucket |= bucket << (4 * i);
		else
			pgs_log(3, "Unexpected Z format: %u\n", pgs_zbuf_psm(inst->fb.zbuf));

		if (inst->sampling_rate_x_log2 > sampling_rate_x_log2)
			sampling_rate_x_log2 = inst->sampling_rate_x_log2;
		if (inst->sampling_rate_y_log2 > sampling_rate_y_log2)
			sampling_rate_y_log2 = inst->sampling_rate_y_log2;

		if (ctx->bound_texture_has_array &&
		    pgs_instance_is_deduced_blur(ctx->prim, ctx->pos, ctx->attr, rp->num_primitives, i))
		{
			push.rp_is_blur_mask |= 1u << i;
			if (ctx->debug_markers)
			{
				char label[64];
				sprintf(label, "Instance %u, deduced blur kernel", (unsigned)i);
				granite_cmdbuf_insert_label(cmd, label, pgs_dispatch_label_color);
			}
		}

		if (ctx->field_aware_super_sampling && pgs_dispatch_might_field_render(rp, i))
			allow_field_render = 1;
	}

	granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_program(cmd, program);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0x1f);
	granite_cmdbuf_set_spec_constant(cmd, 0, sampling_rate_x_log2);
	granite_cmdbuf_set_spec_constant(cmd, 1, sampling_rate_y_log2);
	granite_cmdbuf_set_spec_constant(cmd, 2, ctx->bound_texture_has_array != 0);
	granite_cmdbuf_set_spec_constant(cmd, 3, ctx->bound_texture_has_array && allow_field_render);
	granite_cmdbuf_set_spec_constant(cmd, 4, ctx->bound_texture_has_array && ctx->super_sampled_copies_only);

	granite_cmdbuf_dispatch(cmd, (rp->num_primitives + 63) / 64, 1, 1);
}

void pgs_dispatch_single_sample_heuristic(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	struct granite_program *program, VkBuffer indirect, VkDeviceSize indirect_offset)
{
	struct
	{
		uint32_t num_primitives;
		uint32_t z_shift_bucket;
		uint32_t z_shift;
		uint32_t z_max;
		uint32_t instance;
	} push;
	granite_cmdbuf *cmd = ctx->cmd;
	uint32_t i;

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_spec_constant_mask(cmd, 1);
	granite_cmdbuf_set_program(cmd, program);
	granite_cmdbuf_set_spec_constant(cmd, 0, ctx->max_workgroup_size_x < 512u ? ctx->max_workgroup_size_x : 512u);

	memset(&push, 0, sizeof(push));
	push.num_primitives = rp->num_primitives;

	for (i = 0; i < rp->num_instances; i++)
	{
		const pgs_render_pass_instance *inst = &rp->instances[i];
		push.instance = i;

		if (inst->sampling_rate_y_log2 == 0)
			continue;

		switch (pgs_dispatch_depth_bucket(pgs_dispatch_instance_depth_psm(inst)))
		{
		case 1:
			push.z_shift_bucket = 8;
			push.z_shift = 0;
			push.z_max = 0xffffu;
			break;
		case 2:
			push.z_shift_bucket = 16;
			push.z_shift = 0;
			push.z_max = 0xffffffu;
			break;
		case 3:
			push.z_shift_bucket = 16;
			push.z_shift = 8;
			push.z_max = UINT32_MAX;
			break;
		default:
			pgs_log(3, "Unexpected Z format: %u\n", pgs_zbuf_psm(inst->fb.zbuf));
			break;
		}

		granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
		granite_cmdbuf_dispatch_indirect(cmd, indirect, indirect_offset);
	}

	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
}

void pgs_dispatch_binning_subgroup_config(const pgs_dispatch_ctx *ctx, uint32_t hier_factor)
{
	granite_cmdbuf *cmd = ctx->cmd;
	/* the hierarchical binner cannot take good advantage of wave64;
	 * otherwise large waves are preferred */
	uint32_t size_log2 = hier_factor != 1 ? 5 : 6;

	while (size_log2 >= 2)
	{
		if (granite_subgroup_size_supported(ctx->subgroup_caps, 1, size_log2, size_log2, VK_SHADER_STAGE_COMPUTE_BIT))
		{
			const uint32_t wg_size = ctx->subgroup_size < (1u << size_log2) ? ctx->subgroup_size : (1u << size_log2);
			granite_cmdbuf_set_subgroup_size_log2(cmd, 1, size_log2, size_log2);
			granite_cmdbuf_set_spec_constant(cmd, 0, wg_size * hier_factor * hier_factor);
			return;
		}
		size_log2--;
	}

	/* the fallback: whatever size there is */
	granite_cmdbuf_set_subgroup_size_log2(cmd, 1, 2, 7);
	granite_cmdbuf_set_spec_constant(cmd, 0, ctx->subgroup_size * hier_factor * hier_factor);
}

void pgs_dispatch_binning(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp, struct granite_program *program,
	uint32_t instance, uint32_t base_primitive, uint32_t num_primitives)
{
	const pgs_render_pass_instance *inst = &rp->instances[instance];
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t hier_binning =
		pgs_dispatch_hierarchical_binning(ctx, num_primitives, inst->coarse_tiles_width, inst->coarse_tiles_height);
	uint32_t blend_demote;
	uint32_t tiles_x, tiles_y;
	struct
	{
		uint32_t base_x, base_y;
		uint32_t base_primitive;
		uint32_t instance;
		uint32_t end_primitives;
		uint32_t num_samples;
		uint32_t force_super_sample;
		uint32_t allow_blend_demote;
	} push;

	granite_cmdbuf_enable_subgroup_size_control(cmd, 1);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0x1f);
	granite_cmdbuf_set_spec_constant(cmd, 1, 0u);
	granite_cmdbuf_set_spec_constant(cmd, 2, inst->sampling_rate_y_log2 != 0);
	granite_cmdbuf_set_spec_constant(cmd, 3, hier_binning);
	/* the shared memory in 1024-primitive units, and the blends it may
	 * demote (pgs_util.c) */
	granite_cmdbuf_set_spec_constant(cmd, 4, pgs_binning_shared_1024(hier_binning, num_primitives));
	blend_demote = pgs_binning_blend_demote(rp->allow_blend_demote, rp->states, rp->num_states);

	pgs_dispatch_binning_subgroup_config(ctx, hier_binning);

	push.base_x = inst->base_x;
	push.base_y = inst->base_y;
	push.base_primitive = base_primitive;
	push.instance = instance;
	push.end_primitives = base_primitive + num_primitives;
	push.num_samples = 1u << (inst->sampling_rate_x_log2 + inst->sampling_rate_y_log2);
	/* (technically this could decay to 2x SSAA and splat, but that is too
	 * complicated to support) */
	push.force_super_sample =
		(uint32_t)(ctx->field_aware_super_sampling && pgs_dispatch_might_field_render(rp, instance));
	push.allow_blend_demote = blend_demote;

	granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
	granite_cmdbuf_set_program(cmd, program);

	tiles_x = pgs_align_coarse_tiles(inst->coarse_tiles_width, hier_binning) / hier_binning;
	tiles_y = pgs_align_coarse_tiles(inst->coarse_tiles_height, hier_binning) / hier_binning;
	granite_cmdbuf_dispatch(cmd, tiles_x, tiles_y, 1);

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
}

void pgs_dispatch_cache_read_only_depth(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp, uint32_t depth_psm,
	uint32_t instance)
{
	const pgs_render_pass_instance *inst = &rp->instances[instance];
	granite_cmdbuf *cmd = ctx->cmd;
	const VkBuffer vram = ctx->vram->state.buffer;
	const uint32_t vram_size = ctx->vram_size;
	const pgs_page_rect z_rect = pgs_compute_page_rect(
		pgs_zbuf_page(inst->fb.zbuf, vram_size) * PGS_BLOCKS_PER_PAGE, inst->base_x, inst->base_y,
		inst->coarse_tiles_width << rp->coarse_tile_size_log2, inst->coarse_tiles_height << rp->coarse_tile_size_log2,
		pgs_frame_fbw(inst->fb.frame), depth_psm);
	const uint32_t sample_rate_log2 = inst->sampling_rate_y_log2 + inst->sampling_rate_x_log2;
	const uint32_t num_vram_slices = sample_rate_log2 > 0 ? 2u + (1u << sample_rate_log2) : 1u;
	/* the upper half of VRAM is kept for read-only caching */
	const VkDeviceSize read_only_offset = ctx->vram->state.info.size / 2;
	const uint32_t pages = z_rect.page_width * z_rect.page_height;
	pgs_range_merger merger;
	granite_copy_batch copies;
	uint32_t p;

	granite_cmdbuf_begin_region(cmd, "depth-read-only-cache", NULL);
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
	                       VK_ACCESS_TRANSFER_READ_BIT);

	/* (a range of each slice, every one of them in as few commands) */
	granite_copy_batch_init(&copies, vram, vram);
	pgs_range_merger_init(&merger);
	for (p = 0; p <= pages; p++)
	{
		VkDeviceSize offset, range;
		uint32_t slice;
		int more;
		if (p < pages)
		{
			const uint32_t y = p / z_rect.page_width;
			const uint32_t x = p % z_rect.page_width;
			const uint32_t page_index = z_rect.base_page + y * z_rect.page_stride + x;
			const uint32_t page_offset = (page_index * PGS_PAGE_ALIGNMENT_BYTES) & (vram_size - 1);
			more = pgs_range_merger_push(&merger, page_offset, PGS_PAGE_ALIGNMENT_BYTES, &offset, &range);
		}
		else
			more = pgs_range_merger_flush(&merger, &offset, &range);
		if (!more)
			continue;
		for (slice = 0; slice < num_vram_slices; slice++)
			granite_cmd_copy_batch_push(cmd->table, cmd->cmd, &copies,
			                            (VkDeviceSize)vram_size * slice + offset + read_only_offset,
			                            (VkDeviceSize)vram_size * slice + offset, range);
	}
	granite_cmd_copy_batch_flush(cmd->table, cmd->cmd, &copies);

	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
	                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
	granite_cmdbuf_end_region(cmd);
}

/* (a buffer bound whole as a storage buffer) */
static void pgs_dispatch_bind_storage(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const struct granite_buffer_handle *buffer)
{
	granite_cmdbuf_set_buffer(cmd, set, binding, buffer->state.buffer, buffer->cookie, 0, buffer->state.info.size);
}

static void pgs_dispatch_label(const pgs_dispatch_ctx *ctx, const char *label)
{
	if (ctx->debug_markers)
		granite_cmdbuf_insert_label(ctx->cmd, label, pgs_dispatch_label_color);
}

/* Before a shading dispatch: true, with the dynamic ubershader bound and
 * the variant it stands for pushed, when the dispatch's own variant is
 * not built (asked of the builder if it is not asked yet); the caller
 * binds the ubershader and the mask back after the dispatch. False, with
 * nothing changed, when the variant is there or there is no builder. */
static int pgs_dispatch_use_dynamic_shading(const pgs_dispatch_ctx *ctx)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t *spec = cmd->pipeline_state.potential_static_state.spec_constants;
	ShadingVariant variant;

	if (!ctx->variant_missing || cmd->pipeline_state.program != ctx->ubershader)
		return 0;
	if (!ctx->variant_missing(ctx->user, cmd, 0))
		return 0;

	variant.fb_fmt        = spec[2];
	variant.zb_fmt        = spec[3];
	variant.flags         = spec[5];
	variant.feedback_psm  = spec[6];
	variant.feedback_cpsm = spec[7];
	granite_cmdbuf_set_program(cmd, ctx->ubershader_dynamic);
	granite_cmdbuf_set_spec_constant_mask(cmd, PGS_DYNAMIC_SPEC_MASK);
	granite_cmdbuf_push_constants(cmd, &variant, sizeof(ShadingDescriptor), sizeof(variant));
	return 1;
}

static uint32_t pgs_dispatch_shading_indirect(const pgs_dispatch_ctx *ctx, const struct granite_buffer_handle *buffer,
	VkDeviceSize offset)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t mask = cmd->pipeline_state.potential_static_state.spec_constant_mask;
	if (pgs_dispatch_use_dynamic_shading(ctx))
	{
		granite_cmdbuf_dispatch_indirect(cmd, buffer->state.buffer, offset);
		granite_cmdbuf_set_program(cmd, ctx->ubershader);
		granite_cmdbuf_set_spec_constant_mask(cmd, mask);
		return 1;
	}
	granite_cmdbuf_dispatch_indirect(cmd, buffer->state.buffer, offset);
	return 0;
}

/* The work lists' dispatches: the super-sampled one first, then the
 * single-sampled one. */
static uint32_t pgs_dispatch_shading_commands(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	uint32_t instance, int post_barrier, uint32_t num_primitives)
{
	const pgs_render_pass_instance *inst = &rp->instances[instance];
	granite_cmdbuf *cmd = ctx->cmd;
	uint32_t dynamic = 0;

	if (!num_primitives)
		return 0;

	if (inst->sampling_rate_y_log2 != 0)
	{
		const struct granite_buffer_handle *list = ctx->work_list_super_sample;
		granite_cmdbuf_set_spec_constant(cmd, 0, inst->sampling_rate_x_log2);
		granite_cmdbuf_set_spec_constant(cmd, 1, inst->sampling_rate_y_log2);
		granite_cmdbuf_set_buffer(cmd, DESCRIPTOR_SET_WORKGROUP_LIST, 0, list->state.buffer, list->cookie,
		                          ctx->work_list_super_sample_offset + 256, VK_WHOLE_SIZE);
		dynamic += pgs_dispatch_shading_indirect(ctx, list, ctx->work_list_super_sample_offset);
	}

	{
		const struct granite_buffer_handle *list = ctx->work_list_single_sample;
		granite_cmdbuf_set_spec_constant(cmd, 0, 0);
		granite_cmdbuf_set_spec_constant(cmd, 1, 0);
		granite_cmdbuf_set_buffer(cmd, DESCRIPTOR_SET_WORKGROUP_LIST, 0, list->state.buffer, list->cookie,
		                          ctx->work_list_single_sample_offset + 256, VK_WHOLE_SIZE);
		dynamic += pgs_dispatch_shading_indirect(ctx, list, ctx->work_list_single_sample_offset);
	}

	if (post_barrier)
	{
		granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
		                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
		                       VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
	}
	return dynamic;
}

#define PGS_DISPATCH_MAX(a, b) ((a) > (b) ? (a) : (b))
#define PGS_DISPATCH_MIN(a, b) ((a) < (b) ? (a) : (b))

/* With depth on the colour's pages: runs of primitives between the read-
 * only depth copies, a new run where a sprite testing or writing Z
 * overlaps what the run covers. */
static uint32_t pgs_dispatch_read_aliased_depth_passes(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	uint32_t instance, uint32_t depth_psm, ShadingDescriptor *push, uint32_t base_primitive,
	uint32_t next_lo_index, uint32_t num_primitives)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t half_gpu_size = (uint32_t)(ctx->vram->state.info.size / 2);
	int32_t bb[4];
	uint32_t dynamic = 0;
	uint32_t i;

	bb[0] = INT32_MAX;
	bb[1] = INT32_MAX;
	bb[2] = INT32_MIN;
	bb[3] = INT32_MIN;

	if (get_bits_per_pixel(depth_psm) == 16)
		push->fb_index_depth_offset = half_gpu_size / sizeof(uint16_t);
	else
		push->fb_index_depth_offset = half_gpu_size / sizeof(uint32_t);

	for (i = next_lo_index; i < num_primitives; i++)
	{
		const PrimitiveAttribute *prim = &ctx->prim[base_primitive + i];
		const uint32_t state = prim->state;
		const uint32_t prim_instance = (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
		                               ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);
		int32_t hazard[4];
		int overlap;

		/* Only sprites: with ordinary triangles, feedback on aliasing is
		 * doubtful (some kind of post effect if anything). */
		if (instance != prim_instance || (state & (1u << STATE_BIT_SPRITE)) == 0)
			continue;

		hazard[0] = PGS_DISPATCH_MAX(bb[0], (int32_t)prim->bb.x);
		hazard[1] = PGS_DISPATCH_MAX(bb[1], (int32_t)prim->bb.y);
		hazard[2] = PGS_DISPATCH_MIN(bb[2], (int32_t)prim->bb.z);
		hazard[3] = PGS_DISPATCH_MIN(bb[3], (int32_t)prim->bb.w);

		overlap = hazard[0] <= hazard[2] && hazard[1] <= hazard[3] &&
		          (state & ((1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE))) != 0;

		if (overlap)
		{
			push->lo_primitive_index = base_primitive + next_lo_index;
			push->hi_primitive_index = base_primitive + i - 1;
			granite_cmdbuf_push_constants(cmd, push, 0, sizeof(*push));
			pgs_dispatch_cache_read_only_depth(ctx, rp, depth_psm, instance);
			dynamic += pgs_dispatch_shading_commands(ctx, rp, instance, 1,
			                                         push->hi_primitive_index - push->lo_primitive_index + 1);

			next_lo_index = i;
			bb[0] = prim->bb.x;
			bb[1] = prim->bb.y;
			bb[2] = prim->bb.z;
			bb[3] = prim->bb.w;
		}
		else
		{
			/* the bounding box grown */
			bb[0] = PGS_DISPATCH_MIN(bb[0], (int32_t)prim->bb.x);
			bb[1] = PGS_DISPATCH_MIN(bb[1], (int32_t)prim->bb.y);
			bb[2] = PGS_DISPATCH_MAX(bb[2], (int32_t)prim->bb.z);
			bb[3] = PGS_DISPATCH_MAX(bb[3], (int32_t)prim->bb.w);
		}
	}

	if (next_lo_index < num_primitives)
	{
		push->lo_primitive_index = base_primitive + next_lo_index;
		push->hi_primitive_index = UINT32_MAX;
		granite_cmdbuf_push_constants(cmd, push, 0, sizeof(*push));
		pgs_dispatch_cache_read_only_depth(ctx, rp, depth_psm, instance);
		dynamic += pgs_dispatch_shading_commands(ctx, rp, instance, 0,
		                                         (num_primitives + base_primitive) - push->lo_primitive_index);
	}
	return dynamic;
}

uint32_t pgs_dispatch_shading(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp, uint32_t instance,
	uint32_t base_primitive, uint32_t num_primitives)
{
	const pgs_render_pass_instance *inst = &rp->instances[instance];
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t vram_size = ctx->vram_size;
	const uint32_t minimum_subgroup_size_log2 = inst->sampling_rate_x_log2 + inst->sampling_rate_y_log2;
	const uint32_t color_psm = pgs_frame_psm(inst->fb.frame);
	uint32_t depth_psm = pgs_zbuf_psm(inst->fb.zbuf) | PGS_ZBUF_PSM_MSB;
	pgs_alias_scan scan;
	ShadingDescriptor push;
	uint32_t variant_flags;
	uint32_t dynamic = 0;
	int fb_z_alias;

	granite_cmdbuf_begin_region(cmd, "shading", NULL);

	/* The shading runs at a workgroup size of 64: it can take several
	 * subgroups, but prefers large waves for all its scalar work. */
	granite_cmdbuf_set_spec_constant_mask(cmd, 0xff);
	granite_cmdbuf_enable_subgroup_size_control(cmd, 1);

	/* Wave64 if it can be had */
	if (granite_subgroup_size_supported(ctx->subgroup_caps, 1, 6, 6, VK_SHADER_STAGE_COMPUTE_BIT))
		granite_cmdbuf_set_subgroup_size_log2(cmd, 1, 6, 6);
	else if (granite_subgroup_size_supported(ctx->subgroup_caps, 1, minimum_subgroup_size_log2, 6,
	                                         VK_SHADER_STAGE_COMPUTE_BIT))
		granite_cmdbuf_set_subgroup_size_log2(cmd, 1, minimum_subgroup_size_log2, 6);

	if (inst->z_sensitive)
	{
		depth_psm = pgs_effective_z_psm(color_psm, depth_psm);
#ifdef PARALELL_GS_DEBUG
		if (depth_psm != (pgs_zbuf_psm(rp->fb.zbuf) | PGS_ZBUF_PSM_MSB))
			pgs_log(2, "Invalid Z format detected, changed PSM %s to %s.\n",
			        pgs_psm_name(pgs_zbuf_psm(rp->fb.zbuf) | PGS_ZBUF_PSM_MSB), pgs_psm_name(depth_psm));
#endif
	}

	granite_cmdbuf_set_spec_constant(cmd, 2, color_psm);
	granite_cmdbuf_set_spec_constant(cmd, 3, inst->z_sensitive ? depth_psm : UINT32_MAX);
	granite_cmdbuf_set_spec_constant(cmd, 4, vram_size - 1);

	/* With depth on the frame buffer's pages, where depth and colour
	 * fight (pgs_backbuffer.c). */
	fb_z_alias = inst->z_sensitive &&
	             pgs_frame_page(inst->fb.frame, vram_size) == pgs_zbuf_page(inst->fb.zbuf, vram_size);
	scan.first_z_sensitive = UINT32_MAX;
	scan.last_z_sensitive = 0;
	scan.last_single_step = 0;
	scan.single_step = 0;
	if (fb_z_alias)
		pgs_shading_alias_scan(ctx->prim + base_primitive, num_primitives, instance, &scan);

	if (rp->feedback_mode != PGS_RENDER_PASS_FEEDBACK_NONE)
	{
		granite_cmdbuf_set_spec_constant(cmd, 6, rp->feedback_texture_psm);
		granite_cmdbuf_set_spec_constant(cmd, 7, rp->feedback_texture_cpsm);
	}
	else
	{
		granite_cmdbuf_set_spec_constant(cmd, 6, 0);
		granite_cmdbuf_set_spec_constant(cmd, 7, 0);
	}

	variant_flags = pgs_shading_variant_flags(
		rp->has_aa1, rp->has_scanmsk, scan.first_z_sensitive != UINT32_MAX,
		rp->feedback_mode == PGS_RENDER_PASS_FEEDBACK_NONE ? 0 :
		rp->feedback_mode == PGS_RENDER_PASS_FEEDBACK_DEPTH ? 2 : 1,
		ctx->can_super_sample, ctx->bound_texture_has_array);
	granite_cmdbuf_set_spec_constant(cmd, 5, variant_flags);

	granite_cmdbuf_set_program(cmd, ctx->ubershader);

	/* single-sampled raster snapped to half a texel instead where a
	 * field may be rendered */
	push.snap_raster_mask.x = -(1 << inst->sampling_rate_y_log2);
	push.snap_raster_mask.y = -(1 << inst->sampling_rate_y_log2);
	if (inst->sampling_rate_y_log2 && ctx->field_aware_super_sampling && pgs_dispatch_might_field_render(rp, instance))
		push.snap_raster_mask.y >>= 1;

	/* A channel shuffle while super-sampling must never resolve (that
	 * makes no sense): demoted to single samples, the super samples
	 * declared still valid until they are forced to decay. */
	push.color_preserve_samples = (uint32_t)(inst->channel_shuffle && inst->sampling_rate_y_log2 != 0);
	push.lo_primitive_index = base_primitive;
	push.hi_primitive_index = base_primitive + num_primitives - 1;
	push.fb_index_depth_offset = 0; /* (filled in later) */

	/* First, any work that does not depend on Z at all. */
	if (fb_z_alias && scan.first_z_sensitive != 0)
	{
		push.lo_primitive_index = base_primitive;
		push.hi_primitive_index = base_primitive + scan.first_z_sensitive - 1;
		granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
		dynamic += pgs_dispatch_shading_commands(ctx, rp, instance, 1, scan.first_z_sensitive);
	}

	if (scan.single_step)
	{
		uint32_t i;
		/* The game relies on non-local feedback through Z swizzling: a
		 * primitive at a time. (The alternative, two tiles in step in one
		 * workgroup exchanging colour and depth after every primitive, is
		 * for content that hammers this much harder.) */
		for (i = scan.first_z_sensitive; i <= scan.last_single_step; i++)
		{
			push.lo_primitive_index = base_primitive + i;
			push.hi_primitive_index = base_primitive + i;
			granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
			dynamic += pgs_dispatch_shading_commands(ctx, rp, instance, 1, 1);
		}

		if (scan.last_single_step + 1 < num_primitives)
		{
			if (scan.last_z_sensitive > scan.last_single_step)
			{
				/* what is left only reads depth: from the cached copy */
				dynamic += pgs_dispatch_read_aliased_depth_passes(ctx, rp, instance, depth_psm, &push,
				                                                  base_primitive, scan.last_single_step + 1,
				                                                  num_primitives);
			}
			else
			{
				/* nothing after reads depth: shaded without it */
				granite_cmdbuf_set_spec_constant(cmd, 3, UINT32_MAX);
				push.lo_primitive_index = base_primitive + scan.last_single_step + 1;
				push.hi_primitive_index = UINT32_MAX;
				granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
				dynamic += pgs_dispatch_shading_commands(ctx, rp, instance, 0,
				                                         (base_primitive + num_primitives) - push.lo_primitive_index);
			}
		}
	}
	else if (fb_z_alias)
	{
		dynamic += pgs_dispatch_read_aliased_depth_passes(ctx, rp, instance, depth_psm, &push,
		                                                  base_primitive, scan.first_z_sensitive, num_primitives);
	}
	else
	{
		granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
		dynamic += pgs_dispatch_shading_commands(ctx, rp, instance, 0, num_primitives);
	}

	granite_cmdbuf_end_region(cmd);
	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	return dynamic;
}

#define PGS_DISPATCH_MAX_COPY_WORKGROUPS 4096u

static const pgs_copy_descriptor *pgs_dispatch_copy_at(const void *copies, size_t stride, uint32_t index)
{
	return (const pgs_copy_descriptor *)((const uint8_t *)copies + stride * index);
}

static void pgs_dispatch_copy_labels(const pgs_dispatch_ctx *ctx, const pgs_copy_descriptor *desc, uint32_t index,
	int host)
{
	char label[256];
	if (host)
	{
		sprintf(label, "VRAMUpload #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)", index,
		        (unsigned)(desc->bitbltbuf.desc.DBP * PGS_BLOCK_ALIGNMENT_BYTES), pgs_psm_name(desc->bitbltbuf.desc.DPSM),
		        (unsigned)desc->trxreg.desc.RRW, (unsigned)desc->trxreg.desc.RRH,
		        (unsigned)(desc->bitbltbuf.desc.DBW * PGS_BUFFER_WIDTH_SCALE),
		        (unsigned)desc->trxpos.desc.DSAX, (unsigned)desc->trxpos.desc.DSAY);
		pgs_dispatch_label(ctx, label);
		if (desc->host_data_size < desc->host_data_size_required || desc->host_data_size_offset)
		{
			sprintf(label, "  Partial %lu / %lu + %lu", (unsigned long)desc->host_data_size,
			        (unsigned long)desc->host_data_size_required, (unsigned long)desc->host_data_size_offset);
			pgs_dispatch_label(ctx, label);
		}
	}
	else if (desc->trxdir.desc.XDIR == LOCAL_TO_LOCAL)
	{
		sprintf(label, "LocalCopyDst #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)", index,
		        (unsigned)(desc->bitbltbuf.desc.DBP * PGS_BLOCK_ALIGNMENT_BYTES), pgs_psm_name(desc->bitbltbuf.desc.DPSM),
		        (unsigned)desc->trxreg.desc.RRW, (unsigned)desc->trxreg.desc.RRH,
		        (unsigned)(desc->bitbltbuf.desc.DBW * PGS_BUFFER_WIDTH_SCALE),
		        (unsigned)desc->trxpos.desc.DSAX, (unsigned)desc->trxpos.desc.DSAY);
		pgs_dispatch_label(ctx, label);
		sprintf(label, "LocalCopySrc #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)", index,
		        (unsigned)(desc->bitbltbuf.desc.SBP * PGS_BLOCK_ALIGNMENT_BYTES), pgs_psm_name(desc->bitbltbuf.desc.SPSM),
		        (unsigned)desc->trxreg.desc.RRW, (unsigned)desc->trxreg.desc.RRH,
		        (unsigned)(desc->bitbltbuf.desc.SBW * PGS_BUFFER_WIDTH_SCALE),
		        (unsigned)desc->trxpos.desc.SSAX, (unsigned)desc->trxpos.desc.SSAY);
		pgs_dispatch_label(ctx, label);
	}
}

int pgs_dispatch_copy_vram(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const void *copies, size_t copy_stride, const uint32_t *dispatch_order, uint32_t num_dispatches,
	const struct granite_buffer_handle *source, const struct granite_buffer_handle *copy_atomics,
	const struct granite_buffer_handle *copy_payloads, int prepare_only)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const pgs_copy_descriptor *base_desc = pgs_dispatch_copy_at(copies, copy_stride, dispatch_order[0]);
	const uint32_t xdir = base_desc->trxdir.desc.XDIR;
	const uint32_t spsm = base_desc->bitbltbuf.desc.SPSM;
	const uint32_t dpsm = base_desc->bitbltbuf.desc.DPSM;
	/* in PSMT4 fused mode a thread writes two values */
	const int is_fused_nibble = pgs_copy_is_fused_nibble(base_desc->bitbltbuf.bits, base_desc->trxpos.bits,
	                                                     base_desc->trxreg.bits, base_desc->trxdir.bits);
	uint32_t max_wgs = 0, num_wgs = 0, i;
	uint32_t *work_items;
	int dynamic = 0;

	granite_cmdbuf_set_program(cmd, program);
	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0x7f);
	granite_cmdbuf_set_spec_constant(cmd, 0, is_fused_nibble ? 32u : 64u);
	/* A host transfer and a copy's first pass read no source format (a
	 * host transfer's SPSM is whatever was left in BITBLTBUF): keyed on
	 * the destination's, as built ahead. */
	granite_cmdbuf_set_spec_constant(cmd, 1, xdir == HOST_TO_LOCAL || prepare_only ? dpsm : spsm);
	granite_cmdbuf_set_spec_constant(cmd, 2, dpsm);
	granite_cmdbuf_set_spec_constant(cmd, 3, ctx->vram_size - 1);
	granite_cmdbuf_set_spec_constant(cmd, 4, xdir);
	granite_cmdbuf_set_spec_constant(cmd, 5, ctx->can_super_sample ? 1u : 0u);
	granite_cmdbuf_set_spec_constant(cmd, 6, prepare_only ? 1u : 0u);
	/* Between two formats: the source format the descriptor's while the
	 * pair's own pipeline is built, and listed for the next session
	 * (without a builder, always). */
	if (!prepare_only && xdir == LOCAL_TO_LOCAL && spsm != dpsm &&
	    (!ctx->variant_missing || ctx->variant_missing(ctx->user, cmd, 1)))
	{
		granite_cmdbuf_set_spec_constant(cmd, 1, VRAM_COPY_SOURCE_DYNAMIC);
		dynamic = 1;
	}

	pgs_dispatch_bind_storage(cmd, 0, 0, ctx->vram);
	pgs_dispatch_bind_storage(cmd, 0, 1, copy_atomics);
	pgs_dispatch_bind_storage(cmd, 0, 2, copy_payloads);
	if (source)
		pgs_dispatch_bind_storage(cmd, 0, 5, source);

	for (i = 0; i < num_dispatches; i++)
		max_wgs += pgs_copy_workgroups(pgs_dispatch_copy_at(copies, copy_stride, dispatch_order[i])->trxreg.bits);

	work_items = (uint32_t *)granite_cmdbuf_allocate_constant_data(
		cmd, 1, 0, 16u * PGS_DISPATCH_MIN(PGS_DISPATCH_MAX_COPY_WORKGROUPS, max_wgs));

	for (i = 0; i < num_dispatches; i++)
	{
		const pgs_copy_descriptor *desc = pgs_dispatch_copy_at(copies, copy_stride, dispatch_order[i]);
		uint32_t total, cursor = 0;

		if (ctx->debug_markers)
			pgs_dispatch_copy_labels(ctx, desc, dispatch_order[i], xdir == HOST_TO_LOCAL);

		/* its workgroups' items written straight into the dispatch's
		 * constant data, a dispatch each time it fills (pgs_util.c) */
		total = pgs_copy_workgroups(desc->trxreg.bits);
		while (cursor < total)
		{
			if (num_wgs == PGS_DISPATCH_MAX_COPY_WORKGROUPS)
			{
				granite_cmdbuf_dispatch(cmd, num_wgs, 1, 1);
				max_wgs -= num_wgs;
				work_items = (uint32_t *)granite_cmdbuf_allocate_constant_data(
					cmd, 1, 0, 16u * PGS_DISPATCH_MIN(PGS_DISPATCH_MAX_COPY_WORKGROUPS, max_wgs));
				num_wgs = 0;
			}
			num_wgs += pgs_copy_work_items(desc->trxreg.bits, dispatch_order[i], &cursor, work_items + 4u * num_wgs,
			                               PGS_DISPATCH_MAX_COPY_WORKGROUPS - num_wgs);
		}
	}

	if (num_wgs)
		granite_cmdbuf_dispatch(cmd, num_wgs, 1, 1);
	return dynamic;
}

/* (the fills are of what no copy writes: before or after them is one) */
static void pgs_dispatch_copy_block_range(granite_cmdbuf *cmd, granite_copy_batch *copies, uint64_t offset,
	uint64_t range, VkDeviceSize super_sampling_offset)
{
	granite_cmd_copy_batch_push(cmd->table, cmd->cmd, copies, offset, offset, range);
	if (super_sampling_offset)
		granite_cmd_fill_buffer(cmd->table, cmd->cmd, copies->dst, offset + super_sampling_offset, range, 0);
}

void pgs_dispatch_copy_blocks(const pgs_dispatch_ctx *ctx, const struct granite_buffer_handle *dst,
	const struct granite_buffer_handle *src, uint32_t *masks, size_t first_word, size_t num_words,
	int invalidate_super_sampling, uint32_t block_size)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const VkDeviceSize super_sampling_offset = invalidate_super_sampling ? ctx->vram_size : 0;
	pgs_range_merger merger;
	granite_copy_batch copies;
	uint64_t offset, range;
	uint32_t bits;
	unsigned bit = 0, run = 0;
	size_t i;

	granite_copy_batch_init(&copies, dst->state.buffer, src->state.buffer);
	/* The masks walked in order, run by run of set bits, so a linear
	 * merger joins what touches; each word cleared once walked. A range
	 * the merger hands out is copied, and its super-sampling state, which
	 * the CPU's pixels clobber, invalidated. */
	pgs_range_merger_init(&merger);
	for (i = first_word; i < num_words; i++)
	{
		bits = masks[i];
		masks[i] = 0;
		for (; bits; bits &= ~(run == 32 ? UINT32_MAX : ((1u << run) - 1u) << bit))
		{
			run = pgs_bits_lowest_run(bits, &bit);
			if (pgs_range_merger_push(&merger, (uint64_t)(i * 32 + bit) * block_size, (uint64_t)run * block_size,
			                          &offset, &range))
				pgs_dispatch_copy_block_range(cmd, &copies, offset, range, super_sampling_offset);
		}
	}
	if (pgs_range_merger_flush(&merger, &offset, &range))
		pgs_dispatch_copy_block_range(cmd, &copies, offset, range, super_sampling_offset);
	granite_cmd_copy_batch_flush(cmd->table, cmd->cmd, &copies);
}

void pgs_dispatch_texture_analysis(const pgs_dispatch_ctx *ctx, const pgs_render_pass *rp,
	struct granite_program *program, const pgs_texture_analysis *analysis, uint32_t num,
	const pgs_buffer_range *states, const pgs_buffer_range *tex_infos,
	const pgs_buffer_range *dispatches, const pgs_buffer_range *lists)
{
	granite_cmdbuf *cmd = ctx->cmd;
	uint32_t ssaa_sample_offset = 0;
	uint32_t i;
	struct
	{
		uint32_t num_primitives;
		uint32_t num_textures;
		uint32_t ssaa_sample_offset;
	} push;

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	granite_cmdbuf_set_program(cmd, program);
	memcpy(granite_cmdbuf_allocate_constant_data(cmd, 1, 0, (VkDeviceSize)num * sizeof(*analysis)), analysis,
	       (size_t)num * sizeof(*analysis));

	/* The pass's state vectors and texture descriptions as triangle setup
	 * and the shading have them, not copied again */
	granite_cmdbuf_set_buffer(cmd, 0, BINDING_STATE_VECTORS, states->buffer->state.buffer, states->buffer->cookie,
	                          states->offset, states->size);
	granite_cmdbuf_set_buffer(cmd, 0, BINDING_TEXTURE_INFO, tex_infos->buffer->state.buffer, tex_infos->buffer->cookie,
	                          tex_infos->offset, tex_infos->size);
	if (dispatches)
	{
		granite_cmdbuf_set_buffer(cmd, 0, BINDING_ANALYSIS_DISPATCHES, dispatches->buffer->state.buffer,
		                          dispatches->buffer->cookie, dispatches->offset, dispatches->size);
		granite_cmdbuf_set_buffer(cmd, 0, BINDING_ANALYSIS_LISTS, lists->buffer->state.buffer, lists->buffer->cookie,
		                          lists->offset, lists->size);
	}

	for (i = 0; i < rp->num_instances; i++)
	{
		uint32_t max_local_coord = (1u << rp->instances[i].sampling_rate_y_log2) - 1u;
		max_local_coord <<= (PGS_RASTER_SUBSAMPLE_BITS - rp->instances[i].sampling_rate_y_log2);
		if (max_local_coord > ssaa_sample_offset)
			ssaa_sample_offset = max_local_coord;
	}

	push.num_primitives = rp->num_primitives;
	push.num_textures = num;
	push.ssaa_sample_offset = ssaa_sample_offset;
	granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));
	granite_cmdbuf_dispatch(cmd, (rp->num_primitives + 255) / 256, 1, 1);
}

/* (TEX0's PSM, CPSM and CSA) */
#define PGS_TEX0_PSM(tex0) ((uint32_t)((tex0) >> 20) & 63u)
#define PGS_TEX0_CPSM(tex0) ((uint32_t)((tex0) >> 51) & 15u)
#define PGS_TEX0_CSA(tex0) ((uint32_t)((tex0) >> 56) & 31u)

static void pgs_dispatch_bind_range(granite_cmdbuf *cmd, unsigned binding, const pgs_buffer_range *range,
	const struct granite_buffer_handle *fallback)
{
	if (range->buffer)
		granite_cmdbuf_set_buffer(cmd, 0, binding, range->buffer->state.buffer, range->buffer->cookie, range->offset,
		                          range->size);
	else
		pgs_dispatch_bind_storage(cmd, 0, binding, fallback);
}

int pgs_dispatch_upload_texture(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const pgs_texture_upload_source *upload)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const struct granite_image_handle *img = upload->image;
	const uint32_t levels = img->state.info.levels;
	const uint32_t psm = PGS_TEX0_PSM(upload->tex0);
	const uint32_t cpsm = PGS_TEX0_CPSM(upload->tex0);
	pgs_upload_info info;
	uint32_t level;

	granite_cmdbuf_set_program(cmd, program);
	pgs_dispatch_bind_range(cmd, 0, &upload->scratch, ctx->vram);
	pgs_dispatch_bind_storage(cmd, 0, BINDING_CLUT, ctx->clut);

	if (upload->samples > 1 && upload->scratch.buffer)
	{
		pgs_log(3, "CPU scratch upload with super-sampling should never happen ...\n");
		return 0;
	}

	pgs_dispatch_bind_range(cmd, 2, &upload->indirection, ctx->vram);

	/* the upload shader's registers (pgs_util.c) */
	pgs_upload_info_init(upload->rect_x, upload->rect_y, upload->tex0, upload->texa, upload->clamp,
	                     upload->palette_bank, &info);

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0xf);
	granite_cmdbuf_set_spec_constant(cmd, 0, psm);
	granite_cmdbuf_set_spec_constant(cmd, 2, pgs_clut_upload_format(psm, cpsm));
	granite_cmdbuf_set_spec_constant(cmd, 3, upload->indirection.buffer ? 1u : 0u);
	/* (REGION_CLAMP touching one page at an offset: read within the page) */
	granite_cmdbuf_set_spec_constant(cmd, 1, upload->scratch.buffer ? PGS_PAGE_ALIGNMENT_BYTES - 1u : ctx->vram_size - 1);

	for (level = 0; level < levels; level++)
	{
		pgs_upload_level_source(level, upload->base0, upload->tex0, upload->miptbp1_3, upload->miptbp4_6,
		                        &info.addr_block, &info.stride_block);
		info.width = granite_image_width(img, level);
		info.height = granite_image_height(img, level);

		if (ctx->debug_markers)
		{
			char label[256];
			sprintf(label, "%s mip %u%s - 0x%x - %s - %u x %u (stride %u) + (%u, %u) - CPSM %s - CSA %u - bank %u / %u - "
			        "%08lx%08lx",
			        upload->scratch.buffer ? "CPU" : "GPU", (unsigned)level, upload->samples > 1 ? " (SSAA)" : "",
			        (unsigned)(info.addr_block * PGS_BLOCK_ALIGNMENT_BYTES), pgs_psm_name(psm),
			        (unsigned)info.width, (unsigned)info.height,
			        (unsigned)(info.stride_block * PGS_BUFFER_WIDTH_SCALE), (unsigned)info.off_x, (unsigned)info.off_y,
			        pgs_psm_name(cpsm), (unsigned)PGS_TEX0_CSA(upload->tex0),
			        (unsigned)upload->palette_bank, (unsigned)upload->latest_palette_bank,
			        (unsigned long)(upload->hash >> 32), (unsigned long)(upload->hash & 0xffffffffu));
			granite_cmdbuf_insert_label(cmd, label, pgs_dispatch_label_color);
			sprintf(label, "  AEM: %u, TA0: 0x%x, TA1: 0x%x", (unsigned)info.aem, (unsigned)info.ta0, (unsigned)info.ta1);
			granite_cmdbuf_insert_label(cmd, label, pgs_dispatch_label_color);
		}

		/* (a level's own view: its cookie the image's, marked per level) */
		granite_cmdbuf_set_image(cmd, 0, 1, granite_image_mip_view(img, level), VK_IMAGE_LAYOUT_GENERAL,
		                         img->cookie | (1u << 4) | level);
		granite_cmdbuf_push_constants(cmd, &info, 0, sizeof(info));

		if (upload->indirection.buffer)
			granite_cmdbuf_dispatch_indirect(cmd, upload->indirect->state.buffer, upload->indirect_offset);
		else
			granite_cmdbuf_dispatch(cmd, (info.width + 7) / 8, (info.height + 7) / 8, img->state.info.layers);

		if (levels > 1)
			pgs_upload_info_next_level(&info, upload->clamp);
	}

	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	return 1;
}

/* Into @image, its only colour attachment, stored; cleared with
 * @clear_mask. */
static void pgs_dispatch_begin_image_pass(const pgs_dispatch_ctx *ctx, const struct granite_image_handle *image,
	uint32_t clear_mask)
{
	VkClearColorValue clear;
	memset(&clear, 0, sizeof(clear));
	granite_cmdbuf_begin_image_pass(ctx->cmd, ctx->caches, image, clear_mask, 0, 1u, &clear);
}

static void pgs_dispatch_image_barrier(granite_cmdbuf *cmd, const struct granite_image_handle *image,
	VkImageLayout old_layout, VkImageLayout new_layout, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
	VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
	granite_cmdbuf_image_barrier(cmd, image->state.image, image->state.info.levels, image->state.info.layers,
	                             old_layout, new_layout, src_stage, src_access, dst_stage, dst_access);
}

static void pgs_dispatch_set_texture(granite_cmdbuf *cmd, unsigned binding, const struct granite_image_handle *image)
{
	granite_cmdbuf_set_image(cmd, 0, binding, image->views.view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, image->cookie);
}

void pgs_dispatch_sample_crtc_circuit(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	struct granite_program *promoted_program, const struct granite_image_handle *image, uint64_t dispfb,
	const pgs_sampling_rect *rect, uint32_t super_samples, uint32_t scale_x_log2, uint32_t scale_y_log2,
	int filtered, const struct granite_image_handle *promoted)
{
	granite_cmdbuf *cmd = ctx->cmd;
	VkRect2D scissor;
	struct
	{
		uint32_t fbp;
		uint32_t fbw;
		uint32_t dbx;
		uint32_t dby;
		uint32_t phase;
		uint32_t phase_stride;
	} push;

	/* a kept image was sampled by the previous merge: that read ordered
	 * before this write */
	pgs_dispatch_image_barrier(cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
	                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

	pgs_dispatch_begin_image_pass(ctx, image,
	                              rect->valid_width != rect->image_width || rect->valid_height != rect->image_height ?
	                              1u : 0u);

	granite_cmdbuf_set_opaque_sprite_state(cmd);
	granite_cmdbuf_set_program(cmd, promoted ? promoted_program : program);
	if (promoted)
		pgs_dispatch_set_texture(cmd, 0, promoted);
	else
		pgs_dispatch_bind_storage(cmd, 0, 0, ctx->vram);

	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent.width = rect->valid_width;
	scissor.extent.height = rect->valid_height;
	if (super_samples > 1)
	{
		scissor.extent.width <<= scale_x_log2;
		scissor.extent.height <<= scale_y_log2;
	}
	granite_cmdbuf_set_scissor(cmd, &scissor);

	granite_cmdbuf_set_spec_constant_mask(cmd, 0x7);
	granite_cmdbuf_set_spec_constant(cmd, 0, (uint32_t)(dispfb >> 15) & 31u);
	granite_cmdbuf_set_spec_constant(cmd, 1, ctx->vram_size - 1);
	granite_cmdbuf_set_spec_constant(cmd, 2, super_samples);

	push.fbp = gs_display_page_decode((uint32_t)dispfb, ctx->vram_size);
	push.fbw = (uint32_t)(dispfb >> 9) & 63u;
	push.dbx = (uint32_t)(dispfb >> 32) & 0x7ffu;
	push.dby = (uint32_t)(dispfb >> 43) & 0x7ffu;
	push.phase = rect->phase_offset;
	/* The upper half of phase_stride carries the scanout scale log2s (X
	 * in bits 16..19, Y in 20..23) and the tent filter flag (bit 24), so
	 * the push layout (and its serialized reflection) stays as it was. */
	push.phase_stride = rect->phase_stride | (scale_x_log2 << 16) | (scale_y_log2 << 20) |
	                    ((filtered ? 1u : 0u) << 24);
	granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));

	granite_cmdbuf_draw(cmd, 3, 1, 0, 0);
	granite_cmdbuf_end_render_pass(cmd);
}

/* The same for a circuit in PSGPU24: its own shader, which takes the
 * memory's size pushed and has no constants to specialise, so one
 * pipeline draws it at any scale. */
void pgs_dispatch_sample_crtc_circuit_gpu24(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const struct granite_image_handle *image, uint64_t dispfb, const pgs_sampling_rect *rect, uint32_t super_samples,
	uint32_t scale_x_log2, uint32_t scale_y_log2)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t scaled = super_samples >= 4 ? 1u : 0u;
	VkRect2D scissor;
	struct
	{
		uint32_t fbp;
		uint32_t fbw;
		uint32_t dbx;
		uint32_t dby;
		uint32_t phase;
		uint32_t phase_stride;
		uint32_t vram_mask;
	} push;

	pgs_dispatch_image_barrier(cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
	                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
	                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

	pgs_dispatch_begin_image_pass(ctx, image,
	                              rect->valid_width != rect->image_width || rect->valid_height != rect->image_height ?
	                              1u : 0u);

	granite_cmdbuf_set_opaque_sprite_state(cmd);
	granite_cmdbuf_set_program(cmd, program);
	pgs_dispatch_bind_storage(cmd, 0, 0, ctx->vram);

	scissor.offset.x = 0;
	scissor.offset.y = 0;
	scissor.extent.width = rect->valid_width;
	scissor.extent.height = rect->valid_height;
	if (super_samples > 1)
	{
		scissor.extent.width <<= scale_x_log2;
		scissor.extent.height <<= scale_y_log2;
	}
	granite_cmdbuf_set_scissor(cmd, &scissor);

	granite_cmdbuf_set_spec_constant_mask(cmd, 0);

	push.fbp = gs_display_page_decode((uint32_t)dispfb, ctx->vram_size);
	push.fbw = (uint32_t)(dispfb >> 9) & 63u;
	push.dbx = (uint32_t)(dispfb >> 32) & 0x7ffu;
	push.dby = (uint32_t)(dispfb >> 43) & 0x7ffu;
	push.phase = rect->phase_offset;
	push.phase_stride = rect->phase_stride | (scale_x_log2 << 16) | (scale_y_log2 << 20) | (scaled << 25);
	push.vram_mask = ctx->vram_size - 1;
	granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));

	granite_cmdbuf_draw(cmd, 3, 1, 0, 0);
	granite_cmdbuf_end_render_pass(cmd);
}

void pgs_dispatch_weave(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const struct granite_image_handle *image, const struct granite_image_handle *const *fields, uint32_t phase,
	uint32_t method, VkImageLayout dst_layout, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
	granite_cmdbuf *cmd = ctx->cmd;
	unsigned i;
	struct
	{
		uint32_t phase;
		uint32_t height_minus_1;
		uint32_t method;
	} push;

	pgs_dispatch_image_barrier(cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, 0, 0,
	                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

	granite_cmdbuf_begin_region(cmd, "deinterlace", NULL);

	pgs_dispatch_begin_image_pass(ctx, image, 0);
	granite_cmdbuf_set_opaque_sprite_state(cmd);
	granite_cmdbuf_set_program(cmd, program);

	push.phase = phase;
	push.height_minus_1 = granite_image_height(image, 0) - 1;
	push.method = method;
	granite_cmdbuf_push_constants(cmd, &push, 0, sizeof(push));

	for (i = 0; i < 4; i++)
		pgs_dispatch_set_texture(cmd, i, fields[i]);

	granite_cmdbuf_draw(cmd, 3, 1, 0, 0);
	granite_cmdbuf_end_render_pass(cmd);

	pgs_dispatch_image_barrier(cmd, image, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, dst_layout,
	                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
	                           dst_stage, dst_access);

	granite_cmdbuf_end_region(cmd);
}

void pgs_dispatch_palette_upload(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const pgs_palette_upload *uploads, uint32_t count, uint32_t base_instance, uint32_t instances)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t first_instance = (base_instance + 1) % instances;
	pgs_clut_batch_cursor cursor;
	pgs_clut_batch batch;
	char label[256];
	uint32_t i;

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_program(cmd, program);
	granite_cmdbuf_set_spec_constant_mask(cmd, 1);
	granite_cmdbuf_set_spec_constant(cmd, 0, ctx->vram_size - 1);

	pgs_dispatch_bind_storage(cmd, 0, 0, ctx->vram);
	pgs_dispatch_bind_storage(cmd, 0, BINDING_CLUT, ctx->clut);
	/* the descriptors written straight into the constant data */
	pgs_clut_descriptors(uploads, count, first_instance, instances,
	                     (CLUTDescriptor *)granite_cmdbuf_allocate_constant_data(
	                         cmd, 0, 1, (VkDeviceSize)count * sizeof(CLUTDescriptor)));

	granite_cmdbuf_begin_region(cmd, "flush-palette-upload", NULL);

	if (ctx->debug_markers)
	{
		for (i = 0; i < count; i++)
		{
			const uint64_t tex0 = uploads[i].tex0, texclut = uploads[i].texclut;
			const uint32_t psm = (uint32_t)(tex0 >> 20) & 63u;
			sprintf(label, "Bank %u - 0x%x - %s - %u colors - CSA %u - CSM %u - COU/V %u, %u - bias %u, incoming %u",
			        (unsigned)((base_instance + 1 + i) % instances),
			        (unsigned)(((uint32_t)(tex0 >> 37) & 0x3fffu) * PGS_BLOCK_ALIGNMENT_BYTES),
			        pgs_psm_name((uint32_t)(tex0 >> 51) & 15u),
			        (psm == (uint32_t)PSMT8 || psm == (uint32_t)PSMT8H) ? 256u : 16u,
			        (unsigned)((uint32_t)(tex0 >> 56) & 31u), (unsigned)((uint32_t)(tex0 >> 55) & 1u),
			        (unsigned)(((uint32_t)(texclut >> 6) & 63u) * 16u), (unsigned)((uint32_t)(texclut >> 12) & 0x3ffu),
			        (unsigned)uploads[i].csm2_x_bias, (unsigned)uploads[i].incoming_clut_instance);
			granite_cmdbuf_insert_label(cmd, label, pgs_dispatch_label_color);
		}
	}

	/* dispatches split where an upload replaces the whole CLUT or reads
	 * out of order (pgs_clut.c) */
	pgs_clut_batches_begin(&cursor, uploads, first_instance, instances);
	while (pgs_clut_next_batch(&cursor, uploads, count, first_instance, instances, &batch))
	{
		if (batch.hazard)
		{
			sprintf(label, "Hazard - incoming %u", (unsigned)batch.read_index);
			pgs_dispatch_label(ctx, label);
		}
		/* (the push constants lead the batch) */
		granite_cmdbuf_push_constants(cmd, &batch, 0, 3 * sizeof(uint32_t));
		if (ctx->debug_markers)
		{
			sprintf(label, "Split [%u, %u)", (unsigned)batch.wg_offset, (unsigned)(batch.wg_offset + batch.count));
			pgs_dispatch_label(ctx, label);
		}
		granite_cmdbuf_dispatch(cmd, 1, 1, 1);
		if (batch.barrier_after)
		{
			granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
			                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
		}
	}

	granite_cmdbuf_end_region(cmd);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
}

void pgs_dispatch_qword_fills(const pgs_dispatch_ctx *ctx, const pgs_qword_fill *fills, size_t count)
{
	granite_cmdbuf *cmd = ctx->cmd;
	size_t i = 0;

	/* neighbouring qwords of one buffer go as one fill */
	while (i < count)
	{
		const struct granite_buffer_handle *buffer = fills[i].buffer;
		const VkDeviceSize offset = fills[i].offset;
		VkDeviceSize size = 16;
		for (i++; i < count && fills[i].buffer == buffer && fills[i].offset == offset + size; i++)
			size += 16;
		granite_cmd_fill_buffer(cmd->table, cmd->cmd, buffer->state.buffer, offset, size, 0);
	}
}

void pgs_dispatch_qword_clears(const pgs_dispatch_ctx *ctx, struct granite_program *program,
	const struct granite_buffer_handle *list, VkDeviceSize offset, uint32_t count, uint32_t max_groups_x)
{
	granite_cmdbuf *cmd = ctx->cmd;
	const uint32_t wgx = (count + 63) / 64;

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	granite_cmdbuf_set_program(cmd, program);
	granite_cmdbuf_set_buffer(cmd, 0, 0, list->state.buffer, list->cookie, offset,
	                          (VkDeviceSize)count * sizeof(VkDeviceAddress));
	granite_cmdbuf_push_constants(cmd, &count, 0, sizeof(count));

	if (wgx <= max_groups_x)
		granite_cmdbuf_dispatch(cmd, wgx, 1, 1);
	else /* (should not happen: the extra threads eaten) */
		granite_cmdbuf_dispatch(cmd, 0xffff, (wgx + 0xfffe) / 0xffff, 1);
}
