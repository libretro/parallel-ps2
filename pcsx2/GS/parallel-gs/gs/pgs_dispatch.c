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
#include "shaders/swizzle_utils.h"
#include "../Granite/vulkan/cmdbuf.h"
#include "../Granite/vulkan/command_record.h"
#include "../Granite/vulkan/buffer_create.h"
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
	uint32_t p;

	granite_cmdbuf_begin_region(cmd, "depth-read-only-cache", NULL);
	granite_cmdbuf_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
	                       VK_ACCESS_TRANSFER_READ_BIT);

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
			granite_cmd_copy_buffer(cmd->table, cmd->cmd, vram, (VkDeviceSize)vram_size * slice + offset + read_only_offset,
			                        vram, (VkDeviceSize)vram_size * slice + offset, range);
	}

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
