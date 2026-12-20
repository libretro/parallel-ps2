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
