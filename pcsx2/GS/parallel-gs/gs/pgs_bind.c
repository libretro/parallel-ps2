/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a render pass binds before its work is recorded: see pgs_bind.h.
 * MSVC C89. */

#include <string.h>

#include "pgs_bind.h"
#include "pgs_util.h"
#include "../Granite/vulkan/cmdbuf.h"
#include "../Granite/vulkan/buffer_create.h"
#include "../Granite/vulkan/image_make.h"
#include "../Granite/vulkan/descriptor_set.h"
#include "../Granite/util/logging.h"

static void pgs_bind_range(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const struct granite_buffer_handle *buffer, VkDeviceSize offset, VkDeviceSize size)
{
	granite_cmdbuf_set_buffer(cmd, set, binding, buffer->state.buffer, buffer->cookie, offset, size);
}

static void pgs_bind_constant_range(granite_cmdbuf *cmd, unsigned binding, const granite_constant_range *range)
{
	pgs_bind_range(cmd, 0, binding, range->buffer, range->offset, range->padded_size);
}

static void pgs_bind_texture(granite_cmdbuf *cmd, unsigned set, unsigned binding,
	const struct granite_image_handle *image)
{
	granite_cmdbuf_set_image(cmd, set, binding, image->views.view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, image->cookie);
}

void pgs_bind_textures(const pgs_bind_ctx *ctx, const pgs_render_pass *rp,
	granite_constant_range *tex_infos, uint8_t *has_array, uint32_t *bindless_base)
{
	granite_cmdbuf *cmd = ctx->dispatch->cmd;
	struct granite_bindless_pool *pool;
	TexInfo *infos;
	uint32_t i;

	/* The pass's texture descriptions written once, into the binning's
	 * constants (submitted before the shading, and where the texture
	 * analysis reads them), and the shading bound to the same range */
	granite_cmdbuf_allocate_constant_range(ctx->binning, 0, BINDING_TEXTURE_INFO,
	                                       (VkDeviceSize)(rp->num_textures ? rp->num_textures : 1) * sizeof(TexInfo),
	                                       tex_infos);
	infos = (TexInfo *)tex_infos->host;
	for (i = 0; i < rp->num_textures; i++)
		infos[i] = rp->textures[i].info;
	pgs_bind_constant_range(cmd, BINDING_TEXTURE_INFO, tex_infos);

	*has_array = 0;

	/* Without descriptor indexing: the pass's textures in the fixed array,
	 * the rest of it the blank texture. */
	if (!ctx->has_indexing)
	{
		for (i = 0; i < PGS_FIXED_TEXTURES; i++)
		{
			if (i < rp->num_textures)
			{
				pgs_bind_texture(cmd, DESCRIPTOR_SET_IMAGES, i, rp->textures[i].texture_image);
				if (rp->textures[i].info.arrayed)
					*has_array = 1;
			}
			else
				pgs_bind_texture(cmd, DESCRIPTOR_SET_IMAGES, i, ctx->blank_texture);
		}
		*bindless_base = 0;
		return;
	}

	pool = ctx->bindless_pool(ctx->user, 0);
	if (!pool)
	{
		pgs_log(3, "Failed to allocate bindless set.\n");
		return;
	}

	if (rp->num_textures == 0 && pool->set_valid)
	{
		/* the set as it is, nothing in it read */
		*bindless_base = pool->descriptor_base;
		granite_cmdbuf_set_bindless(cmd, DESCRIPTOR_SET_IMAGES, pool->set);
		return;
	}

	if (!granite_bindless_pool_allocate(pool, rp->num_textures ? rp->num_textures : 1))
	{
		pool = ctx->bindless_pool(ctx->user, 1);
		if (!pool || !granite_bindless_pool_allocate(pool, rp->num_textures ? rp->num_textures : 1))
		{
			pgs_log(3, "Failed to allocate descriptors from a fresh set.\n");
			return;
		}
	}

	for (i = 0; i < rp->num_textures; i++)
	{
		granite_bindless_pool_push_texture(pool, rp->textures[i].texture_image->views.view,
		                                   VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL);
		if (rp->textures[i].info.arrayed)
			*has_array = 1;
	}
	granite_bindless_pool_update(pool);
	*bindless_base = pool->descriptor_base;
	granite_cmdbuf_set_bindless(cmd, DESCRIPTOR_SET_IMAGES, pool->set);
}

void pgs_bind_frame_resources(const pgs_bind_ctx *ctx, const pgs_render_pass *rp, granite_constant_range *states)
{
	granite_cmdbuf *cmd = ctx->dispatch->cmd;
	const VkDeviceSize pos_size = (VkDeviceSize)rp->num_primitives * 3 * sizeof(VertexPosition);
	const VkDeviceSize attr_size = (VkDeviceSize)rp->num_primitives * 3 * sizeof(VertexAttribute);
	const VkDeviceSize prim_size = (VkDeviceSize)rp->num_primitives * sizeof(PrimitiveAttribute);

	/* The state vectors written once, into triangle setup's constants
	 * (submitted before the texture analysis and the shading), and those
	 * bound to the same range */
	granite_cmdbuf_allocate_constant_range(ctx->triangle_setup, 0, BINDING_STATE_VECTORS,
	                                       (VkDeviceSize)(rp->num_states ? rp->num_states : 1) * sizeof(StateVector),
	                                       states);
	memcpy(states->host, rp->states, rp->num_states * sizeof(StateVector));
	pgs_bind_constant_range(cmd, BINDING_STATE_VECTORS, states);

	pgs_bind_range(cmd, 0, BINDING_CLUT, ctx->dispatch->clut, 0, ctx->dispatch->clut->state.info.size);
	granite_cmdbuf_set_sampler(cmd, 0, BINDING_SAMPLER_NEAREST, GRANITE_STOCK_SAMPLER_NEAREST_WRAP);
	granite_cmdbuf_set_sampler(cmd, 0, BINDING_SAMPLER_LINEAR, GRANITE_STOCK_SAMPLER_LINEAR_WRAP);

	pgs_bind_range(cmd, 0, BINDING_VRAM, ctx->dispatch->vram, 0, ctx->dispatch->vram->state.info.size);

	/* (a uniform texel buffer's cookie: the view's, plus one) */
	granite_cmdbuf_set_buffer_view(ctx->triangle_setup, 0, BINDING_FIXED_RCP_LUT, ctx->fixed_rcp_lut->view,
	                               ctx->fixed_rcp_lut->cookie + 1);
	granite_cmdbuf_set_buffer_view(ctx->triangle_setup, 0, BINDING_FLOAT_RCP_LUT, ctx->float_rcp_lut->view,
	                               ctx->float_rcp_lut->cookie + 1);
	granite_cmdbuf_set_sampler(cmd, 0, BINDING_PHASE_LUT, GRANITE_STOCK_SAMPLER_NEAREST_CLAMP);
	pgs_bind_texture(cmd, 0, BINDING_PHASE_LUT, ctx->phase_lut);

	pgs_bind_range(ctx->triangle_setup, 0, BINDING_VERTEX_POSITION, ctx->pos.buffer, ctx->pos.offset, pos_size);
	if (ctx->heuristic)
		pgs_bind_range(ctx->heuristic, 0, BINDING_VERTEX_POSITION, ctx->pos.buffer, ctx->pos.offset, pos_size);

	pgs_bind_range(ctx->triangle_setup, 0, BINDING_VERTEX_ATTRIBUTES, ctx->attr.buffer, ctx->attr.offset, attr_size);

	pgs_bind_range(cmd, 0, BINDING_PRIMITIVE_ATTRIBUTES, ctx->prim.buffer, ctx->prim.offset, prim_size);
	pgs_bind_range(ctx->triangle_setup, 0, BINDING_PRIMITIVE_ATTRIBUTES, ctx->prim.buffer, ctx->prim.offset,
	               prim_size);
	if (ctx->heuristic)
		pgs_bind_range(ctx->heuristic, 0, BINDING_PRIMITIVE_ATTRIBUTES, ctx->prim.buffer, ctx->prim.offset,
		               prim_size);
	pgs_bind_range(ctx->binning, 0, BINDING_PRIMITIVE_ATTRIBUTES, ctx->prim.buffer, ctx->prim.offset, prim_size);
}

void pgs_bind_frame_resources_instanced(const pgs_bind_ctx *ctx, const pgs_render_pass *rp, uint32_t instance,
	uint32_t num_primitives, uint32_t bindless_base)
{
	const pgs_render_pass_instance *inst = &rp->instances[instance];
	const uint32_t vram_size = ctx->dispatch->vram_size;
	const uint32_t hier_binning = pgs_dispatch_hierarchical_binning(ctx->dispatch, num_primitives,
	                                                                inst->coarse_tiles_width,
	                                                                inst->coarse_tiles_height);
	granite_constant_range range;
	GlobalConstants *constants;

	/* Written in place, once, into the binning's constants (submitted
	 * before the shading), and the shading bound to the same range */
	granite_cmdbuf_allocate_constant_range(ctx->binning, 0, BINDING_CONSTANTS, sizeof(GlobalConstants), &range);
	constants = (GlobalConstants *)range.host;
	memset(constants, 0, sizeof(*constants));
	constants->base_pixel.x = (int)inst->base_x;
	constants->base_pixel.y = (int)inst->base_y;
	constants->coarse_tile_size_log2 = (int)rp->coarse_tile_size_log2;
	constants->coarse_fb_width = (int)pgs_align_coarse_tiles(inst->coarse_tiles_width, hier_binning);
	constants->coarse_primitive_list_stride = (int)num_primitives;
	constants->fb_color_page = (int)pgs_frame_page(inst->fb.frame, vram_size);
	constants->fb_depth_page = (int)pgs_zbuf_page(inst->fb.zbuf, vram_size);
	constants->fb_page_stride = (int)pgs_frame_fbw(inst->fb.frame);
	constants->bindless_base = (int)bindless_base;

	pgs_bind_constant_range(ctx->dispatch->cmd, BINDING_CONSTANTS, &range);
}

/* @size bytes of scratch bound at @binding in each of @cmds (NULL ends) */
static VkDeviceSize pgs_bind_scratch_range(const pgs_bind_ctx *ctx, VkDeviceSize size, unsigned binding,
	granite_cmdbuf *const *cmds, const struct granite_buffer_handle **buffer)
{
	const VkDeviceSize offset = ctx->scratch_alloc(ctx->user, size, buffer);
	for (; *cmds; cmds++)
		pgs_bind_range(*cmds, 0, binding, *buffer, offset, size);
	return offset;
}

void pgs_bind_scratch(const pgs_bind_ctx *ctx, const pgs_render_pass *rp, pgs_buffer_range *heuristic)
{
	granite_cmdbuf *all[4];
	granite_cmdbuf *setup[2];
	const struct granite_buffer_handle *buffer;
	VkDeviceSize offset, q;
	uint32_t i;

	all[0] = ctx->dispatch->cmd;
	all[1] = ctx->triangle_setup;
	all[2] = ctx->binning;
	all[3] = NULL;
	pgs_bind_scratch_range(ctx, sizeof(PrimitiveSetup) * (VkDeviceSize)rp->num_primitives, BINDING_PRIMITIVE_SETUP,
	                       all, &buffer);
	pgs_bind_scratch_range(ctx, sizeof(TransformedAttributes) * (VkDeviceSize)rp->num_primitives,
	                       BINDING_TRANSFORMED_ATTRIBUTES, all, &buffer);

	setup[0] = ctx->triangle_setup;
	setup[1] = NULL;
	offset = pgs_bind_scratch_range(ctx, sizeof(SingleSampleHeuristic), BINDING_SINGLE_SAMPLE_HEURISTIC, setup,
	                                &buffer);

	for (i = 0; i < rp->num_instances; i++)
	{
		if (rp->instances[i].sampling_rate_y_log2 != 0)
		{
			pgs_bind_range(ctx->heuristic, 0, BINDING_SINGLE_SAMPLE_HEURISTIC, buffer, offset,
			               sizeof(SingleSampleHeuristic));
			for (q = 0; q < sizeof(SingleSampleHeuristic); q += 16)
				ctx->qword_clear(ctx->user, buffer, offset + q);
			heuristic->buffer = buffer;
			heuristic->offset = offset;
			heuristic->size = sizeof(SingleSampleHeuristic);
			break;
		}
	}
}

void pgs_bind_scratch_instanced(const pgs_bind_ctx *ctx, const pgs_render_pass *rp, uint32_t instance,
	uint32_t num_primitives, pgs_buffer_range *single_sample, pgs_buffer_range *super_sample)
{
	const pgs_render_pass_instance *inst = &rp->instances[instance];
	const uint32_t hier_binning = pgs_dispatch_hierarchical_binning(ctx->dispatch, num_primitives,
	                                                                inst->coarse_tiles_width,
	                                                                inst->coarse_tiles_height);
	const uint32_t aligned_width = pgs_align_coarse_tiles(inst->coarse_tiles_width, hier_binning);
	const uint32_t aligned_height = pgs_align_coarse_tiles(inst->coarse_tiles_height, hier_binning);
	const VkDeviceSize num_coarse_tiles = (VkDeviceSize)aligned_width * aligned_height;
	/* without 16-bit storage an entry is a word */
	const VkDeviceSize list_size = num_coarse_tiles * num_primitives * (ctx->has_16bit ? 2u : 4u);
	const VkDeviceSize work_list_size = 256 + num_coarse_tiles * sizeof(uvec2);
	const struct granite_buffer_handle *buffer;
	granite_cmdbuf *both[3];
	VkDeviceSize work_list;

	both[0] = ctx->dispatch->cmd;
	both[1] = ctx->binning;
	both[2] = NULL;
	pgs_bind_scratch_range(ctx, num_coarse_tiles * sizeof(uint32_t), BINDING_COARSE_PRIMITIVE_COUNT, both, &buffer);
	pgs_bind_scratch_range(ctx, list_size, BINDING_COARSE_TILE_LIST, both, &buffer);

	work_list = ctx->scratch_alloc(ctx->user, work_list_size, &buffer);
	ctx->qword_clear(ctx->user, buffer, work_list);
	pgs_bind_range(ctx->binning, 1, 0, buffer, work_list, work_list_size);
	single_sample->buffer = buffer;
	single_sample->offset = work_list;
	single_sample->size = work_list_size;

	if (inst->sampling_rate_y_log2 != 0)
	{
		work_list = ctx->scratch_alloc(ctx->user, work_list_size, &buffer);
		ctx->qword_clear(ctx->user, buffer, work_list);
		super_sample->buffer = buffer;
		super_sample->offset = work_list;
		super_sample->size = work_list_size;
	}
	pgs_bind_range(ctx->binning, 1, 1, buffer, work_list, work_list_size);
}

void pgs_buffer_range_hold(struct granite_buffer_handle **held, const pgs_buffer_range *range)
{
	granite_buffer_handle *buffer = (granite_buffer_handle *)range->buffer;
	/* retained first: @held may be @range's buffer already */
	if (buffer)
		granite_buffer_retain(buffer);
	if (*held)
		granite_buffer_release(*held);
	*held = buffer;
}
