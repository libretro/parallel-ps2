/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The GS (pgs_gs.h): its life, flushes, transfers, local memory, the CLUT
 * and vsync. MSVC C89. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>

#include "pgs_gs.h"
#include "pgs_clut.h"
#include "pgs_backbuffer.h"
#include "shaders/swizzle_utils.h"
#include "../Granite/util/logging.h"
#include "../../GSMipTable.h"

/* --- the GS as the page tracker's host (pgs_page_tracker.h) ------------- */

static void pgs_gs_flush_flags(pgs_gs *gs, uint32_t flags, pgs_flush_reason reason);
static void pgs_gs_flush_render_pass(pgs_gs *gs, pgs_flush_reason reason);

static void pgs_gs_host_flush(void *ctx, uint32_t flags, pgs_flush_reason reason)
{
	pgs_gs_flush_flags((pgs_gs *)ctx, flags, reason);
}

static void pgs_gs_host_sync_host_vram_page(void *ctx, uint32_t page, uint32_t block_mask)
{
	((pgs_gs *)ctx)->sync_host_vram_blocks[page] |= block_mask;
}

static void pgs_gs_host_sync_vram_host_page(void *ctx, uint32_t page)
{
	((pgs_gs *)ctx)->sync_vram_host_pages[page / 32] |= 1u << (page & 31);
}

static void pgs_gs_host_sync_shadow_page(void *ctx, uint32_t page)
{
	pgs_renderer_mark_shadow_page_sync(&((pgs_gs *)ctx)->renderer, page);
}

static void pgs_gs_host_invalidate_texture_hash(void *ctx, uint64_t hash, int clut)
{
	pgs_gs_invalidate_texture_hash((pgs_gs *)ctx, hash, clut);
}

static void pgs_gs_host_forget_in_render_pass_memoization(void *ctx)
{
	pgs_gs *gs = (pgs_gs *)ctx;
	/* any palette memoization forgotten */
	pgs_palette_memo_reset(&gs->render_pass.memoized_palettes);
	pgs_gs_mark_texture_state_dirty(gs);
}

/* (an image crosses holding one reference) */
static void pgs_gs_host_recycle_image(void *ctx, void *image)
{
	if (image)
		pgs_renderer_recycle_image(&((pgs_gs *)ctx)->renderer, (granite_image_handle *)image);
}

static void pgs_gs_host_release_image(void *ctx, void *image)
{
	(void)ctx;
	if (image)
		granite_image_release((granite_image_handle *)image);
}

static void pgs_gs_host_forget_short_term_textures(void *ctx)
{
	pgs_gs_forget_short_term_textures((pgs_gs *)ctx);
}

static uint64_t pgs_gs_host_query_timeline(void *ctx)
{
	return pgs_renderer_query_timeline(&((pgs_gs *)ctx)->renderer);
}

static void pgs_gs_host_mark_texture_state_dirty_with_flush(void *ctx)
{
	pgs_gs *gs = (pgs_gs *)ctx;
	pgs_gs_mark_texture_state_dirty(gs);
	gs->state_tracker.texflush_counter++;
}

/* --- life -------------------------------------------------------------------- */

/* an instance as a new one is: no box yet */
static void pgs_gs_instance_reset(pgs_gs_instance *inst)
{
	memset(inst, 0, sizeof(*inst));
	inst->bb.x = INT32_MAX;
	inst->bb.y = INT32_MAX;
	inst->bb.z = INT32_MIN;
	inst->bb.w = INT32_MIN;
}

static void pgs_gs_reset_context_state_registers(pgs_gs *gs)
{
	memset(&gs->registers, 0, sizeof(gs->registers));
	gs->registers.internal_q = 1.0f;
	memset(gs->paths, 0, sizeof(gs->paths));
	pgs_gs_reset_vertex_queue(gs);
	pgs_gs_clobber_register_state(gs);
}

int pgs_gs_create(pgs_gs *gs)
{
	pgs_page_tracker_host host;
	unsigned i;
	int ok;

	memset(gs, 0, sizeof(*gs));
	host.ctx = gs;
	host.flush = pgs_gs_host_flush;
	host.sync_host_vram_page = pgs_gs_host_sync_host_vram_page;
	host.sync_vram_host_page = pgs_gs_host_sync_vram_host_page;
	host.sync_shadow_page = pgs_gs_host_sync_shadow_page;
	host.invalidate_texture_hash = pgs_gs_host_invalidate_texture_hash;
	host.forget_in_render_pass_memoization = pgs_gs_host_forget_in_render_pass_memoization;
	host.recycle_image = pgs_gs_host_recycle_image;
	host.release_image = pgs_gs_host_release_image;
	host.forget_short_term_textures = pgs_gs_host_forget_short_term_textures;
	host.query_timeline = pgs_gs_host_query_timeline;
	host.mark_texture_state_dirty_with_flush = pgs_gs_host_mark_texture_state_dirty_with_flush;
	pgs_page_tracker_init(&gs->tracker, &host);
	ok = pgs_renderer_create(&gs->renderer, &gs->tracker);

	gs->field_mirror_epoch[0] = UINT64_MAX;
	gs->field_mirror_epoch[1] = UINT64_MAX;
	gs->field_native_depth_epoch = UINT64_MAX;

	granite_flat_map_init(&gs->render_pass.state_vector_map, sizeof(pgs_gs_state_vector_index));
	granite_flat_map_init(&gs->render_pass.texture_map, sizeof(pgs_gs_texture_index));
	gs->render_pass.forwarded_palette_lines = UINT32_MAX;
	gs->render_pass.feedback_mode = PGS_RENDER_PASS_FEEDBACK_NONE;
	for (i = 0; i < PGS_MAX_RENDER_PASS_INSTANCES; i++)
		pgs_gs_instance_reset(&gs->render_pass.instances[i]);
	gs->render_pass.num_instances = 1;

	gs->state_tracker.dirty_flags = PGS_DIRTY_ALL_BITS;
	gs->state_tracker.texflush_counter = 1;
	gs->state_tracker.last_transfer_dbp = UINT32_MAX;
	gs->state_tracker.last_cpu_compatible_cache_tbp0 = UINT32_MAX;

	pgs_palette_memo_reset(&gs->render_pass.memoized_palettes);
	pgs_gs_setup_handlers(gs);
	pgs_gs_reset_context_state_registers(gs);

	/* the default states trigger a dirty flag */
	gs->render_pass.instances[0].frame.desc.PSM = 0x3f;
	gs->render_pass.instances[0].zbuf.desc.PSM = 0x7;
	return ok;
}

static void pgs_gs_release_pass_images(pgs_gs *gs)
{
	uint32_t i;
	for (i = 0; i < gs->render_pass.num_textures; i++)
		pgs_release_image(&gs->render_pass.held_images[i]);
	gs->render_pass.num_textures = 0;
}

static void pgs_gs_release_promoted(pgs_promoted_backbuffer *b)
{
	pgs_release_image(&b->img);
	pgs_release_image(&b->kept);
}

void pgs_gs_destroy(pgs_gs *gs)
{
	unsigned i;
	rr5_render_cache_destroy(gs->field_context_cache);
	gs->field_context_cache = NULL;
	memalign_free(gs->transfer_state.fifo_readback);
	gs->transfer_state.fifo_readback = NULL;

	/* (what the pass and the scanout hold, before the renderer goes) */
	for (i = 0; i < PGS_GS_PROMOTED_BACKBUFFERS; i++)
		pgs_gs_release_promoted(&gs->promoted_backbuffers[i]);
	if (gs->render_pass.held_images)
		pgs_gs_release_pass_images(gs);
	granite_flat_map_free(&gs->render_pass.texture_map);
	granite_flat_map_free(&gs->render_pass.state_vector_map);
	free(gs->render_pass.state_vectors);
	free(gs->render_pass.held_images);
	free(gs->render_pass.tex_infos);
	free(gs->render_pass.tex_sources);
	free(gs->transfer_state.payload);
	free(gs->sync_host_vram_blocks);
	free(gs->sync_vram_host_pages);
	free(gs->field_context_views);

	pgs_renderer_destroy(&gs->renderer);
	pgs_page_tracker_free(&gs->tracker);
	memset(gs, 0, sizeof(*gs));
}

void pgs_gs_reset_context_state(pgs_gs *gs)
{
	pgs_gs_flush(gs);
	pgs_gs_reset_context_state_registers(gs);
}

void pgs_gs_stop_compilation_tasks(pgs_gs *gs)
{
	pgs_renderer_stop_compilation_tasks(&gs->renderer);
}

static void pgs_gs_take_primitive_buffers(pgs_gs *gs)
{
	pgs_renderer_reserve_primitive_buffers(&gs->renderer, PGS_MAX_PRIMITIVES_PER_FLUSH);
	gs->render_pass.positions = pgs_renderer_vertex_positions(&gs->renderer);
	gs->render_pass.attributes = pgs_renderer_vertex_attributes(&gs->renderer);
	gs->render_pass.prim = pgs_renderer_primitive_attributes(&gs->renderer);
}

int pgs_gs_init(pgs_gs *gs, granite_device *device, const pgs_gs_options *options)
{
	pgs_renderer_options renderer_options;
	uint32_t num_pages;
	const size_t max_textures = PGS_MAX_TEXTURES + PGS_GS_PASS_SLACK;

	gs->vram_size = options->vram_size;
	gs->field_display_width = options->field_display_width;
	gs->field_display_mode = options->field_display_mode;

	if (gs->field_display_width || gs->field_display_mode)
	{
		if (gs->vram_size != 8388608u || (gs->field_display_width != 640 && gs->field_display_width != 720) ||
		    (gs->field_display_mode != 1 && gs->field_display_mode != 2))
			return 0;
		gs->field_context_cache = rr5_render_cache_create(gs->field_display_width, gs->field_display_mode);
		if (!gs->field_context_cache)
			return 0;
		gs->field_context_views = (ContextState *)calloc(2, sizeof(ContextState));
		if (!gs->field_context_views)
			return 0;
		gs->field_context_cache->view[0] = &gs->field_context_views[0];
		gs->field_context_cache->view[1] = &gs->field_context_views[1];
	}
	num_pages = gs->vram_size / PGS_PAGE_SIZE;
	if (!pgs_page_tracker_set_num_pages(&gs->tracker, num_pages, PGS_MAX_TEXTURES))
		return 0;

	/* (a block or a page each, at most every block of local memory) */
	free(gs->sync_host_vram_blocks);
	free(gs->sync_vram_host_pages);
	gs->num_sync_host_vram_blocks = num_pages * PGS_BLOCKS_PER_PAGE / 32;
	gs->num_sync_vram_host_pages = (num_pages + 31) / 32;
	gs->sync_host_vram_blocks = (uint32_t *)calloc(gs->num_sync_host_vram_blocks, sizeof(uint32_t));
	gs->sync_vram_host_pages = (uint32_t *)calloc(gs->num_sync_vram_host_pages, sizeof(uint32_t));
	if (!gs->sync_host_vram_blocks || !gs->sync_vram_host_pages)
		return 0;

	/* (a render pass takes at most PGS_MAX_STATE_VECTORS, and at most
	 * PGS_MAX_TEXTURES textures) */
	if (!gs->render_pass.state_vectors)
	{
		gs->render_pass.state_vectors =
			(StateVector *)malloc((PGS_MAX_STATE_VECTORS + PGS_GS_PASS_SLACK) * sizeof(StateVector));
		gs->render_pass.held_images = (granite_image_handle **)calloc(max_textures, sizeof(granite_image_handle *));
		gs->render_pass.tex_infos = (pgs_texture_info *)malloc(max_textures * sizeof(pgs_texture_info));
		gs->render_pass.tex_sources = (pgs_gs_texture_source *)malloc(max_textures * sizeof(pgs_gs_texture_source));
	}
	if (!gs->render_pass.state_vectors || !gs->render_pass.held_images || !gs->render_pass.tex_infos ||
	    !gs->render_pass.tex_sources ||
	    !granite_flat_map_reserve(&gs->render_pass.state_vector_map, PGS_MAX_STATE_VECTORS) ||
	    !granite_flat_map_reserve(&gs->render_pass.texture_map, PGS_MAX_TEXTURES))
		return 0;

	/* (a transfer's packets, gathered until it is whole: room for all of
	 * local memory's) */
	if (gs->transfer_state.payload_capacity < gs->vram_size / sizeof(uint64_t))
	{
		uint64_t *grown = (uint64_t *)realloc(gs->transfer_state.payload, gs->vram_size);
		if (!grown)
			return 0;
		gs->transfer_state.payload = grown;
		gs->transfer_state.payload_capacity = gs->vram_size / sizeof(uint64_t);
	}
	/* (a readback read in parts, held until it is read: at most the
	 * selected VRAM size) */
	memalign_free(gs->transfer_state.fifo_readback);
	gs->transfer_state.fifo_readback = (uint8_t *)memalign_alloc(64, gs->vram_size);
	if (!gs->transfer_state.fifo_readback)
		return 0;

	memset(&renderer_options, 0, sizeof(renderer_options));
	renderer_options.super_sampling = options->super_sampling;
	renderer_options.vram_size = options->vram_size;
	renderer_options.field_display_width = options->field_display_width;
	renderer_options.dynamic_super_sampling = options->dynamic_super_sampling;
	renderer_options.temporal_upscaler = options->temporal_upscaler;
	renderer_options.variants_on_demand = options->variants_on_demand;
	renderer_options.prebuild = options->prebuild;
	renderer_options.num_prebuild = options->num_prebuild;
	renderer_options.prebuild_graphics = options->prebuild_graphics;
	renderer_options.num_prebuild_graphics = options->num_prebuild_graphics;
	if (!pgs_renderer_init(&gs->renderer, device, &renderer_options))
		return 0;

	pgs_gs_set_super_sampling_rate(gs, options->super_sampling, options->ordered_super_sampling,
	                               options->super_sampled_textures);
	pgs_renderer_kick_compilation_tasks(&gs->renderer, &renderer_options, gs->sampling_rate_x_log2,
	                                    gs->sampling_rate_y_log2);

	pgs_gs_take_primitive_buffers(gs);
	return 1;
}

/* The grid of @super_sampling samples, no more than the device takes */
static void pgs_gs_sampling_grid(const pgs_gs *gs, uint32_t super_sampling, int ordered_grid, uint32_t *x_log2,
	uint32_t *y_log2)
{
	const uint32_t max_samples = pgs_renderer_max_super_sampling(&gs->renderer);
	if (super_sampling > max_samples)
		super_sampling = max_samples;
	*x_log2 = *y_log2 = 0;

	switch (super_sampling)
	{
	case 2:
		*y_log2 = 1;
		break;

	case 4:
		*x_log2 = ordered_grid ? 1 : 0;
		*y_log2 = ordered_grid ? 1 : 2;
		break;

	case 8:
		*x_log2 = 1;
		*y_log2 = 2;
		break;

	case 16:
		*x_log2 = ordered_grid ? 2 : 1;
		*y_log2 = ordered_grid ? 2 : 3;
		break;

	case 32:
		/* Ordered 4x8: four columns of samples across, eight rows down.
		 * Feeds a 4x scanout of a field-rendered game at the full field
		 * height, and a 4x scanout of a progressive one with two rows of
		 * samples per output row. */
		*x_log2 = 2;
		*y_log2 = 3;
		break;

	default:
		break;
	}
}

int pgs_gs_prepare_super_sampling_rate(pgs_gs *gs, uint32_t super_sampling, int ordered_grid, int loading)
{
	uint32_t x_log2, y_log2;
	pgs_gs_sampling_grid(gs, super_sampling, ordered_grid, &x_log2, &y_log2);
	if (loading)
		pgs_renderer_wait_sampling_rate(&gs->renderer, x_log2, y_log2);
	return loading || pgs_renderer_prepare_sampling_rate(&gs->renderer, x_log2, y_log2);
}

void pgs_gs_set_super_sampling_rate(pgs_gs *gs, uint32_t super_sampling, int ordered_grid,
	int super_sampled_textures)
{
	pgs_gs_sampling_grid(gs, super_sampling, ordered_grid, &gs->sampling_rate_x_log2, &gs->sampling_rate_y_log2);
	gs->super_sampled_textures = super_sampled_textures && gs->sampling_rate_y_log2 != 0;

	gs->super_sampled_copies = gs->sampling_rate_y_log2 != 0 && !gs->super_sampled_textures;
	pgs_renderer_invalidate_super_sampling_state(&gs->renderer, gs->sampling_rate_x_log2, gs->sampling_rate_y_log2,
	                                             gs->super_sampled_copies);
}

/* --- flushes ------------------------------------------------------------------ */

static void pgs_gs_flush_render_pass(pgs_gs *gs, pgs_flush_reason reason)
{
	pgs_gs_render_pass *rpass = &gs->render_pass;
	pgs_gs_instance instance, *inst;
	pgs_render_pass rp;
	uint32_t i;

	memset(&rp, 0, sizeof(rp));
	if (rpass->primitive_count)
	{
		rp.num_primitives = rpass->primitive_count;
		rp.states = rpass->state_vectors;
		rp.num_states = rpass->num_state_vectors;
		rp.allow_blend_demote = gs->hacks.allow_blend_demote;
		rp.textures = rpass->tex_infos;
		rp.num_textures = rpass->num_textures;

		/* The last instance may have been added with no primitives yet, as
		 * the pass flushed before its box grew: its box is still the empty
		 * one, and no size is taken from it. */
		rp.num_instances = rpass->num_instances;
		if (rpass->instances[rp.num_instances - 1].bb.z < 0)
			rp.num_instances--;
		assert(rp.num_instances);

		rp.coarse_tile_size_log2 = pgs_coarse_tile_size_log2(&rpass->instances[0].bb, sizeof(rpass->instances[0]),
		                                                     rp.num_instances, rp.num_primitives,
		                                                     gs->sampling_rate_y_log2);

		for (i = 0; i < rp.num_instances; i++)
		{
			const pgs_gs_instance *in = &rpass->instances[i];
			pgs_render_pass_instance *pass = &rp.instances[i];

			assert(in->bb.x <= in->bb.z && in->bb.y <= in->bb.w);
			assert(in->bb.x >= 0 && in->bb.y >= 0);
			assert(in->bb.z < 2048 && in->bb.w < 2048);

			pass->fb.frame = in->frame.bits;
			pass->fb.zbuf = in->zbuf.bits;

			pass->base_x = in->bb.x;
			pass->base_y = in->bb.y;
			pass->coarse_tiles_width = ((in->bb.z - in->bb.x) >> rp.coarse_tile_size_log2) + 1;
			pass->coarse_tiles_height = ((in->bb.w - in->bb.y) >> rp.coarse_tile_size_log2) + 1;

			pass->sampling_rate_x_log2 = gs->sampling_rate_x_log2;
			pass->sampling_rate_y_log2 = gs->sampling_rate_y_log2;

			/* Any FBMASK masking more than the global mask is not opaque. */
			pass->opaque_fbmask = ~in->color_write_mask;
			pass->channel_shuffle = in->has_channel_shuffle ||
			                        pgs_write_mask_is_16bit_channel_slice(in->frame.desc.PSM, in->color_write_mask);

			/* Without super-sampled textures, channel shuffles, Z feedback
			 * and colour/Z aliasing are drawn single-sampled. */
			pgs_instance_sampling_rate(rpass->field_aware_rendering ||
			                           (gs->super_sampled_textures && rpass->tex_infos_has_super_samples),
			                           pass->channel_shuffle, in->z_feedback,
			                           in->z_write && pgs_zbuf_bits_page(&in->zbuf.desc, gs->vram_size) ==
			                                          pgs_frame_bits_page(&in->frame.desc, gs->vram_size),
			                           &pass->sampling_rate_x_log2, &pass->sampling_rate_y_log2);

			pass->z_sensitive = in->z_sensitive;
			pass->z_write = in->z_write;
		}

		rp.feedback_mode = rpass->feedback_mode;
		rp.feedback_texture_psm = rpass->feedback_psm;
		rp.feedback_texture_cpsm = rpass->feedback_cpsm;

		/* (shader variants) */
		rp.has_aa1 = rpass->has_aa1;
		rp.has_scanmsk = rpass->has_scanmsk;

		rp.label_key = rpass->label_key++;
		rp.flush_reason = reason;

		pgs_renderer_flush_rendering(&gs->renderer, &rp);

		/* (after the flush: the images are cached by then) */
		pgs_gs_promote_render_pass_to_backbuffer(gs, &rp);
	}

	/* A pass that memoized the CLUT and ended on an old instance: the
	 * renderer reads the current index for what comes next. */
	pgs_renderer_rewind_clut_instance(&gs->renderer, rpass->clut_instance);
	rpass->latest_clut_instance = rpass->clut_instance;

	pgs_gs_release_pass_images(gs);
	granite_flat_map_clear(&rpass->texture_map);
	rpass->tex_infos_has_super_samples = 0;
	rpass->forwarded_palette_lines = UINT32_MAX;
	granite_flat_map_clear(&rpass->state_vector_map);
	rpass->num_state_vectors = 0;
	rpass->primitive_count = 0;
	rpass->pending_palette_updates = 0;

	instance = rpass->instances[rpass->current_instance];

	pgs_gs_instance_reset(&rpass->instances[0]);
	rpass->num_instances = 1;
	rpass->current_instance = 0;
	inst = &rpass->instances[0];
	inst->frame = instance.frame;
	inst->zbuf = instance.zbuf;
	inst->fb_page_width_log2 = instance.fb_page_width_log2;
	inst->fb_page_height_log2 = instance.fb_page_height_log2;
	inst->z_page_width_log2 = instance.z_page_width_log2;
	inst->z_page_height_log2 = instance.z_page_height_log2;

	rpass->last_triangle_is_parallelogram_candidate = 0;
	rpass->feedback_mode = PGS_RENDER_PASS_FEEDBACK_NONE;
	rpass->has_aa1 = 0;
	rpass->has_scanmsk = 0;
	rpass->has_hazardous_short_term_texture_caching = 0;
	rpass->has_optimized_short_term_texture_caching = 0;
	gs->state_tracker.dirty_flags = PGS_DIRTY_ALL_BITS;

	pgs_gs_take_primitive_buffers(gs);
}

static void pgs_gs_flush_flags(pgs_gs *gs, uint32_t flags, pgs_flush_reason reason)
{
	if ((flags & PGS_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT) != 0)
	{
		/* (lent to the renderer, which walks the blocks set and clears them) */
		pgs_renderer_flush_host_vram_copy(&gs->renderer, gs->sync_host_vram_blocks, gs->num_sync_host_vram_blocks);
	}

	/* (copies alone: a WAW hazard resolved internally) */
	if ((flags & PGS_TRACKER_FLUSH_COPY_BIT) != 0)
		pgs_renderer_flush_transfer(&gs->renderer);

	if ((flags & PGS_TRACKER_FLUSH_CACHE_BIT) != 0)
	{
		pgs_renderer_flush_cache_upload(&gs->renderer);
		/* VRAM may have changed: the memoization starts over. */
		pgs_palette_memo_reset(&gs->render_pass.memoized_palettes);
	}

	if ((flags & PGS_TRACKER_FLUSH_FB_BIT) != 0)
		pgs_gs_flush_render_pass(gs, reason);

	if ((flags & PGS_TRACKER_FLUSH_WRITE_BACK_BIT) != 0)
		pgs_renderer_flush_readback(&gs->renderer, gs->sync_vram_host_pages, gs->num_sync_vram_host_pages);

	/* a pressure flush kicks the GPU */
	if (reason == PGS_FLUSH_REASON_PRESSURE_FLUSH)
	{
		const uint64_t value = pgs_page_tracker_mark_submission_timeline(&gs->tracker,
		                                                                  PGS_FLUSH_REASON_SUBMISSION_FLUSH);
		pgs_renderer_flush_submit(&gs->renderer, value);
	}
}

void pgs_gs_flush(pgs_gs *gs)
{
	uint64_t value;
	pgs_gs_restore_rr5_wrapped_depth(gs);
	pgs_gs_flush_pending_transfer(gs, 1);
	value = pgs_page_tracker_mark_submission_timeline(&gs->tracker, PGS_FLUSH_REASON_SUBMISSION_FLUSH);
	pgs_renderer_flush_submit(&gs->renderer, value);
}

void pgs_gs_set_hacks(pgs_gs *gs, const pgs_gs_hacks *hacks)
{
	unsigned i;
	gs->hacks = *hacks;
	if (!gs->hacks.backbuffer_promotion)
	{
		for (i = 0; i < PGS_GS_PROMOTED_BACKBUFFERS; i++)
		{
			pgs_gs_release_promoted(&gs->promoted_backbuffers[i]);
			gs->promoted_backbuffers[i].fbp = 0;
		}
		gs->num_promoted_backbuffers = 0;
	}
}

/* --- the CLUT ----------------------------------------------------------------------- */

/* (pgs_clut.c) */
static void pgs_gs_rewrite_forwarded_clut_upload(pgs_gs *gs, const ContextState *ctx, pgs_palette_upload *upload,
	uint32_t *palette_width, uint32_t *palette_height)
{
	const pgs_gs_instance *fb_instance = &gs->render_pass.instances[gs->render_pass.current_instance];
	pgs_clut_forward_state state;
	state.tex0 = ctx->tex0.bits;
	state.frame = fb_instance->frame.bits;
	state.color_write_mask = fb_instance->color_write_mask;
	state.vram_size = gs->vram_size;
	state.draw_tex1 = gs->registers.ctx[gs->registers.prim.desc.CTXT].tex1.bits;
	state.prims = gs->render_pass.prim;
	state.primitive_count = gs->render_pass.primitive_count;
	state.current_instance = gs->render_pass.current_instance;
	state.state_vectors = gs->render_pass.state_vectors;
	state.tex_sources = (const uint64_t *)gs->render_pass.tex_sources;
	state.num_tex_sources = gs->render_pass.num_textures;
	state.positions = gs->render_pass.positions;
	state.attributes = gs->render_pass.attributes;
	state.scissor_lo = &gs->render_pass.scissor_lo.x;
	state.scissor_hi = &gs->render_pass.scissor_hi.x;
	pgs_clut_forward(&state, upload, palette_width, palette_height, &gs->render_pass.forwarded_palette_lines);
}

void pgs_gs_handle_clut_upload(pgs_gs *gs, uint32_t ctx_index)
{
	const ContextState *ctx = &gs->registers.ctx[ctx_index];
	pgs_clut_load load;
	pgs_page_rect_clut page;
	pgs_page_rect clut_page;
	pgs_palette_upload upload;
	TEX0Reg palette_tex0;
	TEXCLUTReg palette_texclut;
	uint32_t palette_width, palette_height, cpsm, x_offset, y_offset, memoized;
	int csm2, replacing_clut;

	/* whether it loads, and what (pgs_clut.c) */
	if (!pgs_clut_load_check(ctx->tex0.bits, gs->registers.cached_cbp, &load))
		return;

	/* A partial transfer in flight is flushed: the write happens as soon
	 * as HWREG is written, and the CLUT may read it. */
	if (gs->transfer_state.host_to_local_active &&
	    pgs_gs_transfer_payload_qwords(gs) > gs->transfer_state.last_flushed_qwords)
		pgs_gs_flush_pending_transfer(gs, 1);

	memset(&page, 0, sizeof(page));
	palette_width = load.width;
	palette_height = load.height;
	page.csa_mask = load.csa_mask;

	/* the palette upload queued */
	memset(&upload, 0, sizeof(upload));
	upload.tex0 = load.tex0;
	upload.texclut = gs->registers.texclut.bits;

	pgs_gs_rewrite_forwarded_clut_upload(gs, ctx, &upload, &palette_width, &palette_height);

	palette_tex0.bits = upload.tex0;
	palette_texclut.bits = upload.texclut;
	cpsm = (uint32_t)palette_tex0.desc.CPSM;
	csm2 = palette_tex0.desc.CSM == PGS_TEX0_CSM_LAYOUT_LINE;
	x_offset = csm2 ? palette_texclut.desc.COU * PGS_TEX0_COU_SCALE : 0;
	y_offset = csm2 ? palette_texclut.desc.COV : 0;
	x_offset += upload.csm2_x_bias;

	clut_page = pgs_compute_page_rect((uint32_t)palette_tex0.desc.CBP, x_offset, y_offset, palette_width,
	                                  palette_height, palette_texclut.desc.CBW, cpsm);

	page.rect.base_page = clut_page.base_page;
	page.rect.page_width = clut_page.page_width;
	page.rect.page_height = clut_page.page_height;
	page.rect.page_stride = clut_page.page_stride;
	page.rect.block_mask = clut_page.block_mask;
	page.rect.write_mask = clut_page.write_mask;

	pgs_page_tracker_mark_texture_read(&gs->tracker, &page.rect);
	pgs_page_tracker_register_cached_clut_clobber(&gs->tracker, &page);

	/* A memoized palette, as games upload the CLUT redundantly all the
	 * time: this one matters a lot. */
	upload.incoming_clut_instance = gs->render_pass.clut_instance;
	memoized = pgs_palette_memo_find(&gs->render_pass.memoized_palettes, &upload, page.csa_mask);
	if (memoized != UINT32_MAX)
	{
		if (memoized != gs->render_pass.clut_instance)
			pgs_gs_mark_texture_state_dirty(gs);
		gs->render_pass.clut_instance = memoized;
		return;
	}

	gs->render_pass.clut_instance = pgs_renderer_update_palette_cache(&gs->renderer, &upload);
	replacing_clut = gs->render_pass.latest_clut_instance == gs->render_pass.clut_instance;
	gs->render_pass.latest_clut_instance = gs->render_pass.clut_instance;
	pgs_gs_mark_texture_state_dirty(gs);

	pgs_palette_memo_add(&gs->render_pass.memoized_palettes, &upload, page.csa_mask, gs->render_pass.clut_instance,
	                     replacing_clut);

	if (!replacing_clut)
	{
		gs->render_pass.pending_palette_updates++;
		if (gs->render_pass.pending_palette_updates >= PGS_CLUT_INSTANCES)
			pgs_page_tracker_flush_render_pass(&gs->tracker, PGS_FLUSH_REASON_OVERFLOW);
	}
}

/* --- transfers ------------------------------------------------------------------------ */

size_t pgs_gs_transfer_payload_qwords(const pgs_gs *gs)
{
	return gs->transfer_state.ring ? gs->transfer_state.ring_qwords : gs->transfer_state.payload_qwords;
}

/* A transfer's packets gathered: into the upload ring the copies read when
 * it has room for the whole transfer (what follows the transfer's last
 * word is not taken), else into the payload. */
void pgs_gs_transfer_append(pgs_gs *gs, const uint64_t *payload, size_t count)
{
	pgs_gs_transfer *t = &gs->transfer_state;
	if (!t->ring && !t->payload_qwords)
		t->ring = (uint64_t *)pgs_renderer_upload_ring_begin(&gs->renderer,
		                                                     (size_t)t->required_qwords * sizeof(uint64_t));
	if (t->ring)
	{
		const size_t room = t->required_qwords - t->ring_qwords;
		const size_t n = count < room ? count : room;
		memcpy(t->ring + t->ring_qwords, payload, n * sizeof(uint64_t));
		t->ring_qwords += (uint32_t)n;
		return;
	}
	if (t->payload_qwords + count > t->payload_capacity)
	{
		/* (past all of local memory: a transfer larger than it, grown as
		 * it comes) */
		size_t n = t->payload_capacity ? t->payload_capacity : 1024;
		uint64_t *grown;
		while (n < t->payload_qwords + count)
			n *= 2;
		grown = (uint64_t *)realloc(t->payload, n * sizeof(uint64_t));
		if (!grown)
			return;
		t->payload = grown;
		t->payload_capacity = n;
	}
	memcpy(t->payload + t->payload_qwords, payload, count * sizeof(uint64_t));
	t->payload_qwords += count;
}

void pgs_gs_flush_pending_transfer(pgs_gs *gs, int keep_alive)
{
	pgs_gs_transfer *t = &gs->transfer_state;
	const uint64_t *payload = t->direct ? t->direct : t->ring ? t->ring : t->payload;
	const size_t payload_qwords = t->direct ? t->direct_qwords : pgs_gs_transfer_payload_qwords(gs);

	if (t->host_to_local_active && payload_qwords > t->last_flushed_qwords)
	{
		const pgs_page_rect dst_rect = pgs_compute_page_rect(t->copy.bitbltbuf.desc.DBP, t->copy.trxpos.desc.DSAX,
		                                                     t->copy.trxpos.desc.DSAY, t->copy.trxreg.desc.RRW,
		                                                     t->copy.trxreg.desc.RRH, t->copy.bitbltbuf.desc.DBW,
		                                                     t->copy.bitbltbuf.desc.DPSM);
		int copy_cpu = 0, cpu_candidate;
		uint32_t hazard;

		t->copy.host_data = payload;
		t->copy.host_data_size = payload_qwords * sizeof(uint64_t);
		t->copy.host_data_size_offset = t->last_flushed_qwords * sizeof(uint64_t);
		t->copy.host_data_size_required = t->required_qwords * sizeof(uint64_t);

		/* On the CPU timeline? Only the simple cases, known to fix hazards:
		 * one whole page. Repeated copy -> cache -> copy -> cache into one
		 * page makes us stall for CPU uploads instead (pgs_util.c). */
		cpu_candidate = dst_rect.page_width == 1 && dst_rect.page_height == 1 && t->copy.host_data_size_offset == 0 &&
		                t->copy.host_data_size == t->copy.host_data_size_required;
		hazard = pgs_copy_cache_hazard(cpu_candidate,
		                               t->copy.bitbltbuf.desc.DBP == gs->state_tracker.last_cpu_compatible_cache_tbp0,
		                               &gs->state_tracker.current_copy_cache_hazard_counter,
		                               &gs->state_tracker.max_copy_cache_hazard_counter);
		if (hazard & PGS_COPY_CACHE_HAZARD_SEEN)
			pgs_log(1, "Detected bad copy -> cache -> copy -> cache pattern. Injecting CPU wait workaround.\n");

		if (cpu_candidate)
		{
			/* a non-blocking write tried */
			copy_cpu = pgs_page_tracker_acquire_host_write(&gs->tracker, &dst_rect,
			                                              pgs_renderer_query_timeline(&gs->renderer));

			if (!copy_cpu && (hazard & PGS_COPY_CACHE_HAZARD_FORCE_WAIT) != 0)
			{
				if (!pgs_page_tracker_page_is_copy_cached_sensitive(&gs->tracker, &dst_rect))
				{
					/* No real race: the work just goes out of order. */
					const uint64_t host_timeline =
						pgs_page_tracker_get_submitted_host_write_timeline(&gs->tracker, &dst_rect);
					pgs_renderer_wait_timeline(&gs->renderer, host_timeline);

					/* Speculative: if the only concern is a stray FB write,
					 * its ordering against this does not matter, as the
					 * value is overwritten anyway. Avoids some extremely
					 * bad feedback loops which do not seem relevant. */
					copy_cpu = 1;

					/* (unsynced, but the promotion algorithms may ignore
					 * hazards) */
					pgs_page_tracker_commit_punchthrough_host_write(&gs->tracker, &dst_rect);
				}
				else
				{
					/* The same upload -> cache pattern over and over: a
					 * stall and CPU forwarded uploads instead. */
					uint64_t host_timeline = pgs_page_tracker_get_host_write_timeline(&gs->tracker, &dst_rect);
					if (host_timeline == UINT64_MAX)
					{
						host_timeline = pgs_page_tracker_mark_submission_timeline(&gs->tracker,
						                                                          PGS_FLUSH_REASON_HOST_ACCESS);
						pgs_renderer_flush_submit(&gs->renderer, host_timeline);
					}
					pgs_renderer_wait_timeline(&gs->renderer, host_timeline);
					copy_cpu = pgs_page_tracker_acquire_host_write(&gs->tracker, &dst_rect,
					                                              pgs_renderer_query_timeline(&gs->renderer));
				}

				assert(copy_cpu);
			}
		}

		if (copy_cpu)
		{
			void *mapped = pgs_renderer_begin_host_vram_access(&gs->renderer);
			copy_cpu = pgs_vram_upload(mapped, t->copy.host_data, t->copy.bitbltbuf.desc.DPSM,
			                           t->copy.bitbltbuf.desc.DBP, t->copy.bitbltbuf.desc.DBW,
			                           t->copy.trxpos.desc.DSAX, t->copy.trxpos.desc.DSAY, t->copy.trxreg.desc.RRW,
			                           t->copy.trxreg.desc.RRH, gs->vram_size - 1) != 0;
			if (copy_cpu)
				pgs_page_tracker_commit_host_write(&gs->tracker, &dst_rect);
		}

		if (!copy_cpu)
		{
			pgs_page_tracker_mark_transfer_write(&gs->tracker, &dst_rect);
			pgs_renderer_copy_vram(&gs->renderer, &t->copy, &dst_rect);
		}

		/* (the game may send no more until it kicks a new transfer) */
		t->last_flushed_qwords = (uint32_t)payload_qwords;
		pgs_page_tracker_invalidate_texture_cache(&gs->tracker, gs->render_pass.clut_instance);
		pgs_gs_invalidate_promoted_backbuffer(gs, t->copy.bitbltbuf.desc.DBP / PGS_BLOCKS_PER_PAGE);
	}

	if (!keep_alive)
	{
		t->payload_qwords = 0;
		if (t->ring)
		{
			pgs_renderer_upload_ring_end(&gs->renderer);
			t->ring = NULL;
			t->ring_qwords = 0;
		}
		t->last_flushed_qwords = 0;
		t->host_to_local_active = 0;
	}
}

/* The local-to-host transfer's bytes, read from local memory into @dst,
 * once the GPU has written what they cover. */
static void pgs_gs_fifo_readback_into(pgs_gs *gs, uint8_t *dst, uint32_t bytes)
{
	const pgs_gs_transfer *t = &gs->transfer_state;
	const pgs_page_rect src_rect = pgs_compute_page_rect(t->copy.bitbltbuf.desc.SBP, t->copy.trxpos.desc.SSAX,
	                                                     t->copy.trxpos.desc.SSAY, t->copy.trxreg.desc.RRW,
	                                                     t->copy.trxreg.desc.RRH, t->copy.bitbltbuf.desc.SBW,
	                                                     t->copy.bitbltbuf.desc.SPSM);
	uint64_t host_timeline = pgs_page_tracker_get_host_read_timeline(&gs->tracker, &src_rect);
	void *mapped;

	if (gs->hacks.unsynced_readbacks && pgs_renderer_query_timeline(&gs->renderer) < host_timeline)
	{
		memset(dst, 0, bytes);
		return;
	}

	if (host_timeline == UINT64_MAX)
	{
		host_timeline = pgs_page_tracker_mark_submission_timeline(&gs->tracker, PGS_FLUSH_REASON_HOST_ACCESS);
		pgs_renderer_flush_submit(&gs->renderer, host_timeline);
	}
	pgs_renderer_wait_timeline(&gs->renderer, host_timeline);

	mapped = pgs_renderer_begin_host_vram_access(&gs->renderer);
	if (!pgs_vram_readback(dst, mapped, t->copy.bitbltbuf.desc.SPSM, t->copy.bitbltbuf.desc.SBP,
	                       t->copy.bitbltbuf.desc.SBW, t->copy.trxpos.desc.SSAX, t->copy.trxpos.desc.SSAY,
	                       t->copy.trxreg.desc.RRW, t->copy.trxreg.desc.RRH, gs->vram_size - 1))
	{
		/* An invalid PSM reads zeros, not a previous readback. */
		pgs_log(2, "Unrecognized FIFO readback PSM: %u\n", (unsigned)t->copy.bitbltbuf.desc.SPSM);
		memset(dst, 0, bytes);
	}
}

/* A local-to-host transfer not read yet, into fifo_readback, before its
 * descriptor goes or it is read a part at a time. */
static void pgs_gs_fifo_readback_materialize(pgs_gs *gs)
{
	if (!gs->transfer_state.fifo_readback_pending)
		return;
	gs->transfer_state.fifo_readback_pending = 0;
	/* (no more than local memory's size: the room init made) */
	pgs_gs_fifo_readback_into(gs, gs->transfer_state.fifo_readback, gs->transfer_state.fifo_readback_bytes);
}

void pgs_gs_read_transfer_fifo(pgs_gs *gs, void *data, uint32_t num_128b_words)
{
	pgs_gs_transfer *t = &gs->transfer_state;
	/* The count left from a checked comparison, not a bare subtraction:
	 * the offset advances on every read while the size is only set when
	 * a readback starts, so it can pass it, and the wrapped difference
	 * read far outside the buffer (an access violation reached from
	 * GSInitAndReadFIFO). */
	uint32_t remaining = 0;
	uint32_t to_copy;

	/* The whole transfer in one read: from local memory into the reader's
	 * buffer, the bytes past it zero as for a short FIFO. */
	if (t->fifo_readback_pending && t->fifo_readback_128b_offset == 0 &&
	    (uint64_t)num_128b_words * 16 >= t->fifo_readback_bytes)
	{
		t->fifo_readback_pending = 0;
		pgs_gs_fifo_readback_into(gs, (uint8_t *)data, t->fifo_readback_bytes);
		to_copy = t->fifo_readback_128b_size;
		if ((uint64_t)to_copy * 16 < (uint64_t)num_128b_words * 16)
			memset((uint8_t *)data + 16 * to_copy, 0, (num_128b_words - to_copy) * 16);
		t->fifo_readback_128b_offset = to_copy;
		return;
	}
	pgs_gs_fifo_readback_materialize(gs);

	if (t->fifo_readback_128b_offset < t->fifo_readback_128b_size)
		remaining = t->fifo_readback_128b_size - t->fifo_readback_128b_offset;

	to_copy = num_128b_words < remaining ? num_128b_words : remaining;

	if (to_copy)
	{
		const uint8_t *src = t->fifo_readback;
		const uintptr_t src_bits = (uintptr_t)src;

		/* Two crash dumps from Final Fantasy X-2 fault in the memcpy below
		 * with a source neither null nor any reachable offset from a valid
		 * base: the buffer's own pointer corrupted from outside. A base
		 * that cannot be a user-mode pointer is refused, once said; the
		 * zero-fill below covers the read, as for a short FIFO. */
		if (!src || (src_bits >> 47) != 0)
		{
			static int reported = 0;
			if (!reported)
			{
				reported = 1;
				fprintf(stderr,
				        "[paraLLEl-GS] FIFO readback base is not a valid pointer: %p "
				        "(offset %u, size %u, requested %u qwords). Returning zeroes.\n",
				        (const void *)src, t->fifo_readback_128b_offset, t->fifo_readback_128b_size,
				        num_128b_words);
			}
			to_copy = 0;
		}
		else
			memcpy(data, src + 16 * t->fifo_readback_128b_offset, to_copy * 16);
	}

	/* past the FIFO reads 0 */
	if (to_copy < num_128b_words)
		memset((uint8_t *)data + 16 * to_copy, 0, (num_128b_words - to_copy) * 16);

	t->fifo_readback_128b_offset += to_copy;
}

void pgs_gs_init_transfer(pgs_gs *gs)
{
	pgs_gs_transfer *t = &gs->transfer_state;
	uint32_t xdir;

	pgs_gs_flush_pending_transfer(gs, 0);
	pgs_gs_fifo_readback_materialize(gs);

	t->copy.trxdir.bits = gs->registers.trxdir.bits;
	t->copy.trxreg.bits = gs->registers.trxreg.bits;
	t->copy.trxpos.bits = gs->registers.trxpos.bits;
	t->copy.bitbltbuf.bits = gs->registers.bitbltbuf.bits;

	xdir = t->copy.trxdir.desc.XDIR;

	if (xdir == LOCAL_TO_LOCAL)
	{
		const pgs_page_rect dst_rect = pgs_compute_page_rect(t->copy.bitbltbuf.desc.DBP, t->copy.trxpos.desc.DSAX,
		                                                     t->copy.trxpos.desc.DSAY, t->copy.trxreg.desc.RRW,
		                                                     t->copy.trxreg.desc.RRH, t->copy.bitbltbuf.desc.DBW,
		                                                     t->copy.bitbltbuf.desc.DPSM);
		const pgs_page_rect src_rect = pgs_compute_page_rect(t->copy.bitbltbuf.desc.SBP, t->copy.trxpos.desc.SSAX,
		                                                     t->copy.trxpos.desc.SSAY, t->copy.trxreg.desc.RRW,
		                                                     t->copy.trxreg.desc.RRH, t->copy.bitbltbuf.desc.SBW,
		                                                     t->copy.bitbltbuf.desc.SPSM);

		t->copy.needs_shadow_vram = pgs_page_tracker_mark_transfer_copy(&gs->tracker, &dst_rect, &src_rect);
		pgs_page_tracker_invalidate_texture_cache(&gs->tracker, gs->render_pass.clut_instance);
		pgs_renderer_copy_vram(&gs->renderer, &t->copy, &dst_rect);
		pgs_gs_invalidate_promoted_backbuffer(gs, t->copy.bitbltbuf.desc.DBP / PGS_BLOCKS_PER_PAGE);
	}
	else if (xdir == HOST_TO_LOCAL)
	{
		/* Whole 64-bit words, the last one holding the end of the last
		 * pixel: a transfer is not complete, and is not read, before it.
		 * (HWREG writes are awaited.) */
		t->required_qwords = pgs_transfer_upload_qwords(t->copy.trxreg.bits, t->copy.bitbltbuf.bits);
		t->host_to_local_active = t->required_qwords != 0;
		t->copy.needs_shadow_vram = 0;
	}
	else if (xdir == LOCAL_TO_HOST)
	{
		/* RRW, RRH and the pixel size come from the guest: anything past
		 * local memory reads as an empty readback, which the zero-fill
		 * covers (pgs_util.c). */
		const uint32_t required_bytes = pgs_transfer_readback_bytes(t->copy.trxreg.bits, t->copy.bitbltbuf.bits,
		                                                            gs->vram_size);
		t->fifo_readback_128b_offset = 0;
		t->fifo_readback_128b_size = required_bytes / 16;
		t->fifo_readback_bytes = required_bytes;
		t->fifo_readback_pending = required_bytes != 0;
	}
}

/* --- a transfer in flight across a savestate ---------------------------------------
 * A state carries where a host-to-local transfer has got to (its next
 * pixel, as the GS state file has had it from the start) and, in local
 * memory, the pixels that came before. The words they came in are not in
 * it, and a transfer here is written from its first word when the last
 * has come: so a save writes what has come to local memory, and a load
 * takes the words back out of it.
 *
 * Without this a state taken between two packets of a transfer, or
 * between the transfer's start and its data, was loaded with no transfer
 * in flight, or with this instance's (run-ahead loads the state it took
 * a frame ago): the data that followed went nowhere and the picture kept
 * what it had there. */

/* Where the transfer in flight has got to, for a state: the next pixel
 * it writes; past the rectangle's last row when there is none. What has
 * come is written to local memory first. */
void pgs_gs_transfer_state_position(pgs_gs *gs, uint32_t *x, uint32_t *y)
{
	pgs_gs_transfer *t = &gs->transfer_state;
	const uint32_t w = (uint32_t)gs->registers.trxreg.desc.RRW, h = (uint32_t)gs->registers.trxreg.desc.RRH;
	const uint32_t dsax = (uint32_t)gs->registers.trxpos.desc.DSAX, dsay = (uint32_t)gs->registers.trxpos.desc.DSAY;

	*x = dsax;
	*y = dsay + h;
	if (!t->host_to_local_active || !w || !h)
		return;
	{
		const uint32_t bpp = get_bits_per_pixel((uint32_t)t->copy.bitbltbuf.desc.DPSM);
		const uint64_t bits = (uint64_t)pgs_gs_transfer_payload_qwords(gs) * 64u;
		uint64_t pixels;

		if (!bpp)
			return;
		pixels = bits / bpp;
		if (pixels >= (uint64_t)w * h)
			return;
		if (pgs_gs_transfer_payload_qwords(gs) > t->last_flushed_qwords)
			pgs_gs_flush_pending_transfer(gs, 1);
		*x = dsax + (uint32_t)(pixels % w);
		*y = dsay + (uint32_t)(pixels / w);
	}
}

/* After a state's registers and local memory are loaded: the transfer
 * it was taken in the middle of, at pixel @x, @y, in flight again, its
 * words so far read out of local memory; none when the position is not
 * inside the rectangle. Whatever this instance had in flight is not the
 * state's and is dropped. (A transfer whose pixels are not whole words
 * at the position - 24 bits a pixel, off a boundary - is not resumed:
 * the part of a pixel that had come is not in the state.) */
void pgs_gs_transfer_state_resume(pgs_gs *gs, uint32_t x, uint32_t y)
{
	pgs_gs_transfer *t = &gs->transfer_state;
	uint32_t w, h, dsax, dsay, bpp, rows, qwords;
	uint64_t pixels, bits;
	pgs_page_rect rect;
	uint64_t host_timeline;
	void *mapped;

	t->payload_qwords = 0;
	if (t->ring)
	{
		pgs_renderer_upload_ring_end(&gs->renderer);
		t->ring = NULL;
		t->ring_qwords = 0;
	}
	t->direct = NULL;
	t->direct_qwords = 0;
	t->last_flushed_qwords = 0;
	t->host_to_local_active = 0;
	t->fifo_readback_pending = 0;

	if (gs->registers.trxdir.desc.XDIR != HOST_TO_LOCAL)
		return;
	t->copy.trxdir.bits = gs->registers.trxdir.bits;
	t->copy.trxreg.bits = gs->registers.trxreg.bits;
	t->copy.trxpos.bits = gs->registers.trxpos.bits;
	t->copy.bitbltbuf.bits = gs->registers.bitbltbuf.bits;
	t->copy.needs_shadow_vram = 0;

	w = (uint32_t)t->copy.trxreg.desc.RRW;
	h = (uint32_t)t->copy.trxreg.desc.RRH;
	dsax = (uint32_t)t->copy.trxpos.desc.DSAX;
	dsay = (uint32_t)t->copy.trxpos.desc.DSAY;
	bpp = get_bits_per_pixel((uint32_t)t->copy.bitbltbuf.desc.DPSM);
	if (!w || !h || !bpp || x < dsax || x >= dsax + w || y < dsay || y >= dsay + h)
		return;

	pixels = (uint64_t)(y - dsay) * w + (x - dsax);
	bits = pixels * bpp;
	qwords = (uint32_t)(bits / 64u);
	t->required_qwords = pgs_transfer_upload_qwords(t->copy.trxreg.bits, t->copy.bitbltbuf.bits);
	if ((bits & 63u) || !t->required_qwords || qwords >= t->required_qwords
		|| (size_t)t->required_qwords > t->payload_capacity)
		return;

	if (qwords)
	{
		rows = (uint32_t)((pixels + w - 1) / w);
		rect = pgs_compute_page_rect(t->copy.bitbltbuf.desc.DBP, dsax, dsay, w, rows, t->copy.bitbltbuf.desc.DBW,
		                             t->copy.bitbltbuf.desc.DPSM);
		host_timeline = pgs_page_tracker_get_host_read_timeline(&gs->tracker, &rect);
		if (host_timeline == UINT64_MAX)
		{
			host_timeline = pgs_page_tracker_mark_submission_timeline(&gs->tracker, PGS_FLUSH_REASON_HOST_ACCESS);
			pgs_renderer_flush_submit(&gs->renderer, host_timeline);
		}
		pgs_renderer_wait_timeline(&gs->renderer, host_timeline);
		mapped = pgs_renderer_begin_host_vram_access(&gs->renderer);
		/* (whole rows, which the payload has room for: a transfer's own size) */
		if (!pgs_vram_readback(t->payload, mapped, t->copy.bitbltbuf.desc.DPSM, t->copy.bitbltbuf.desc.DBP,
		                       t->copy.bitbltbuf.desc.DBW, dsax, dsay, w, rows, gs->vram_size - 1))
			return;
	}
	t->payload_qwords = qwords;
	t->last_flushed_qwords = qwords;
	t->host_to_local_active = 1;
}

/* --- local memory from the host ----------------------------------------------------- */

static void pgs_gs_host_page_rect(size_t offset, size_t size, pgs_page_rect *rect)
{
	const size_t begin_page = offset / PGS_PAGE_SIZE;
	const size_t end_page = (offset + size - 1) / PGS_PAGE_SIZE;
	memset(rect, 0, sizeof(*rect));
	rect->base_page = (uint32_t)begin_page;
	rect->page_width = (uint32_t)(end_page - begin_page + 1);
	rect->page_height = 1;
	rect->block_mask = UINT32_MAX;
	rect->write_mask = UINT32_MAX;
}

void *pgs_gs_map_vram_write(pgs_gs *gs, size_t offset, size_t size)
{
	pgs_page_rect page_rect;
	uint64_t host_write_timeline;

	pgs_gs_restore_rr5_wrapped_depth(gs);
	if (!size)
		return NULL;

	pgs_gs_host_page_rect(offset, size, &page_rect);
	host_write_timeline = pgs_page_tracker_get_host_write_timeline(&gs->tracker, &page_rect);
	if (host_write_timeline == UINT64_MAX)
	{
		host_write_timeline = pgs_page_tracker_mark_submission_timeline(&gs->tracker, PGS_FLUSH_REASON_HOST_ACCESS);
		pgs_renderer_flush_submit(&gs->renderer, host_write_timeline);
	}
	pgs_renderer_wait_timeline(&gs->renderer, host_write_timeline);
	return (uint8_t *)pgs_renderer_begin_host_vram_access(&gs->renderer) + offset;
}

void pgs_gs_end_vram_write(pgs_gs *gs, size_t offset, size_t size)
{
	pgs_page_rect page_rect;
	if (!size)
		return;
	pgs_gs_host_page_rect(offset, size, &page_rect);
	pgs_renderer_end_host_write_vram_access(&gs->renderer);
	pgs_page_tracker_commit_host_write(&gs->tracker, &page_rect);
}

const void *pgs_gs_map_vram_read(pgs_gs *gs, size_t offset, size_t size)
{
	pgs_page_rect page_rect;
	uint64_t host_read_timeline;

	pgs_gs_restore_rr5_wrapped_depth(gs);
	if (!size)
		return NULL;

	pgs_gs_host_page_rect(offset, size, &page_rect);
	host_read_timeline = pgs_page_tracker_get_host_read_timeline(&gs->tracker, &page_rect);
	if (host_read_timeline == UINT64_MAX)
	{
		host_read_timeline = pgs_page_tracker_mark_submission_timeline(&gs->tracker, PGS_FLUSH_REASON_HOST_ACCESS);
		pgs_renderer_flush_submit(&gs->renderer, host_read_timeline);
	}
	pgs_renderer_wait_timeline(&gs->renderer, host_read_timeline);
	return (const uint8_t *)pgs_renderer_begin_host_vram_access(&gs->renderer) + offset;
}

/* --- the register file as the caller sets it ----------------------------------------- */

void pgs_gs_clobber_register_state(pgs_gs *gs)
{
	uint32_t i;
	gs->field_full_overlay = 0;
	/* Derived views are not serialized: rebuilt from the restored native
	 * state and VRAM before the first byte-wise frame buffer lookup. */
	if (gs->field_display_width)
	{
		gs->field_colour_epoch[0]++;
		gs->field_colour_epoch[1]++;
		gs->field_depth_epoch++;
		gs->field_native_depth_epoch = UINT64_MAX;
		gs->field_depth_spilled = 0;
	}
	gs->state_tracker.dirty_flags = PGS_DIRTY_ALL_BITS;
	/* The vertex offset follows the context's XYOFFSET, as its writes keep it. */
	gs->render_pass.ofx = (int32_t)gs->registers.ctx[gs->registers.prim.desc.CTXT].xyoffset.desc.OFX;
	gs->render_pass.ofy = (int32_t)gs->registers.ctx[gs->registers.prim.desc.CTXT].xyoffset.desc.OFY;
	pgs_gs_update_draw_handler(gs);
	/* Which path starts executing is not known, so nothing is inferred
	 * from pending GIF tags: a fresh one is awaited. */
	for (i = 0; i < 4; i++)
		pgs_gs_update_optimized_gif_handler(gs, i);
}

/* --- the backbuffer promotion -------------------------------------------------------- */

static pgs_promoted_backbuffer *pgs_gs_find_promoted_backbuffer(pgs_gs *gs, uint32_t fbp)
{
	uint32_t i;
	for (i = 0; i < gs->num_promoted_backbuffers; i++)
		if (gs->promoted_backbuffers[i].fbp == fbp)
			return &gs->promoted_backbuffers[i];
	return NULL;
}

/* @b's image, if any, out of use: the one kept to be made into again */
static void pgs_gs_retire_promoted(pgs_promoted_backbuffer *b)
{
	if (b->img)
	{
		pgs_release_image(&b->kept);
		b->kept = b->img;
		b->img = NULL;
	}
}

void pgs_gs_invalidate_promoted_backbuffer(pgs_gs *gs, uint32_t fbp)
{
	uint32_t i;
	for (i = 0; i < gs->num_promoted_backbuffers; i++)
		if (gs->promoted_backbuffers[i].fbp == fbp)
			pgs_gs_retire_promoted(&gs->promoted_backbuffers[i]);
}

void pgs_gs_promote_render_pass_to_backbuffer(pgs_gs *gs, const pgs_render_pass *rp)
{
	uint32_t instance;
	if (!gs->hacks.backbuffer_promotion)
		return;

	for (instance = 0; instance < rp->num_instances; instance++)
	{
		const pgs_render_pass_instance *inst = &rp->instances[instance];
		const uint32_t fbp = pgs_frame_page(inst->fb.frame, gs->vram_size);
		pgs_promoted_backbuffer *promoted = pgs_gs_find_promoted_backbuffer(gs, fbp);
		const granite_image_handle *img;
		uint32_t tex_index;
		ivec2 lo, hi;

		if (!promoted)
			continue;

		/* The last copy out of use, kept to be made into again by the next
		 * that fits, whether this pass makes one or not */
		pgs_gs_retire_promoted(promoted);

		/* A blit of one texture, not mipmapped: the region of it sampled
		 * (pgs_backbuffer.c). */
		tex_index = pgs_backbuffer_blit_texture(gs->render_pass.prim, rp->num_primitives,
		                                        gs->render_pass.state_vectors, instance, rp->num_textures);
		if (tex_index == UINT32_MAX || rp->textures[tex_index].texture_image->state.info.levels > 1)
			continue;

		if (!pgs_backbuffer_blit_region(gs->render_pass.prim, gs->render_pass.attributes, rp->num_primitives,
		                                instance, &rp->textures[tex_index].info.sizes.x, &lo.x, &hi.x))
			continue;

		img = gs->render_pass.tex_infos[tex_index].texture_image;
		if (pgs_backbuffer_blit_snap(&lo.x, &hi.x, (int32_t)granite_image_width(img, 0),
		                             (int32_t)granite_image_height(img, 0)))
		{
			/* The cached texture has been recycled: a copy for the scanout,
			 * all samples as they are, as whether they are resolved is not
			 * known yet. At most once a frame, into the last frame's copy
			 * when it is the same kind of image. */
			VkRect2D copy_rect;
			copy_rect.offset.x = lo.x;
			copy_rect.offset.y = lo.y;
			copy_rect.extent.width = (uint32_t)(hi.x - lo.x);
			copy_rect.extent.height = (uint32_t)(hi.y - lo.y);
			promoted->img = pgs_renderer_copy_cached_texture(&gs->renderer, img, &copy_rect, promoted->kept);
			promoted->kept = NULL;
		}
	}
}

static void pgs_gs_register_backbuffer_promotion_fbp(pgs_gs *gs, uint32_t fbp)
{
	pgs_promoted_backbuffer tmp;
	uint32_t i, j;

	for (i = 0; i < gs->num_promoted_backbuffers; i++)
	{
		if (gs->promoted_backbuffers[i].fbp == fbp)
		{
			/* to the front */
			if (i)
			{
				tmp = gs->promoted_backbuffers[i];
				for (j = i; j; j--)
					gs->promoted_backbuffers[j] = gs->promoted_backbuffers[j - 1];
				gs->promoted_backbuffers[0] = tmp;
			}
			return;
		}
	}

	if (gs->num_promoted_backbuffers == PGS_GS_PROMOTED_BACKBUFFERS)
	{
		gs->num_promoted_backbuffers--;
		pgs_gs_release_promoted(&gs->promoted_backbuffers[gs->num_promoted_backbuffers]);
	}
	for (j = gs->num_promoted_backbuffers; j; j--)
		gs->promoted_backbuffers[j] = gs->promoted_backbuffers[j - 1];
	memset(&gs->promoted_backbuffers[0], 0, sizeof(gs->promoted_backbuffers[0]));
	gs->promoted_backbuffers[0].fbp = fbp;
	gs->num_promoted_backbuffers++;
}

/* A privileged register as the 64 bits of its slot (SMODE2's padding runs
 * past them; its fields are in the low word) */
#define PGS_GS_PRIV_BITS(gs, name, out) memcpy(&(out), &(gs)->priv_registers.name, sizeof(uint64_t))

pgs_scanout_result pgs_gs_vsync(pgs_gs *gs, const pgs_vsync_info *info_)
{
	pgs_vsync_info info = *info_;
	PrivRegisterState *priv_registers = &gs->priv_registers;
	const uint32_t ffmd = priv_registers->smode2.FFMD;
	const granite_image_handle *promoted1 = NULL, *promoted2 = NULL;
	pgs_priv_regs priv;
	pgs_scanout_result result;

	/* Somewhat of a hack to avoid having to turn off force_progressive by hand. */
	if (gs->state_tracker.has_complex_scanmsk_timeout)
	{
		info.force_progressive = 0;
		/* (the game stops using complex scanmasks: normal again in time) */
		gs->state_tracker.has_complex_scanmsk_timeout--;
	}

	if (priv_registers->pmode.EN1)
	{
		const pgs_promoted_backbuffer *promoted =
			pgs_gs_find_promoted_backbuffer(gs, pgs_dispfb_bits_page(&priv_registers->dispfb1, gs->vram_size));
		promoted1 = promoted ? promoted->img : NULL;
	}

	if (priv_registers->pmode.EN2)
	{
		const pgs_promoted_backbuffer *promoted =
			pgs_gs_find_promoted_backbuffer(gs, pgs_dispfb_bits_page(&priv_registers->dispfb2, gs->vram_size));
		promoted2 = promoted ? promoted->img : NULL;
	}

	/* A promoted buffer downsampled from a full frame: FFMD patched away,
	 * no needless deinterlacing nor field-adaptive rendering by mistake, as
	 * the game is clearly not field rendered. */
	if ((promoted1 && granite_image_height(promoted1, 0) > 350) ||
	    (promoted2 && granite_image_height(promoted2, 0) > 350))
		priv_registers->smode2.FFMD = 0;

	/* A field-rendered game with a high-res scanout snaps to the field's
	 * resolution rather than native pixels: a full pixel of jitter
	 * rather than half, for an ideally perfect deinterlacer. */
	gs->render_pass.field_aware_rendering = info.high_resolution_scanout && gs->sampling_rate_y_log2 &&
	                                        priv_registers->smode2.FFMD && priv_registers->smode2.INT &&
	                                        priv_registers->smode1.CMOD != PGS_SMODE1_CMOD_PROGRESSIVE;
	if (info.fields_shown_whole && gs->sampling_rate_y_log2 && !priv_registers->smode2.INT)
		gs->render_pass.field_aware_rendering = 1;

	pgs_renderer_set_field_aware_super_sampling(&gs->renderer, gs->render_pass.field_aware_rendering);

	PGS_GS_PRIV_BITS(gs, pmode, priv.pmode);
	PGS_GS_PRIV_BITS(gs, smode1, priv.smode1);
	PGS_GS_PRIV_BITS(gs, smode2, priv.smode2);
	PGS_GS_PRIV_BITS(gs, syncv, priv.syncv);
	PGS_GS_PRIV_BITS(gs, dispfb1, priv.dispfb1);
	PGS_GS_PRIV_BITS(gs, display1, priv.display1);
	PGS_GS_PRIV_BITS(gs, dispfb2, priv.dispfb2);
	PGS_GS_PRIV_BITS(gs, display2, priv.display2);
	PGS_GS_PRIV_BITS(gs, extbuf, priv.extbuf);
	PGS_GS_PRIV_BITS(gs, extdata, priv.extdata);
	PGS_GS_PRIV_BITS(gs, extwrite, priv.extwrite);
	PGS_GS_PRIV_BITS(gs, bgcolor, priv.bgcolor);

	result = pgs_renderer_vsync(&gs->renderer, &priv, &info, gs->sampling_rate_x_log2, gs->sampling_rate_y_log2,
	                            promoted1, promoted2);
	/* (its triangles went where the next pass's vertices were to) */
	if (info.upscaler)
		pgs_gs_take_primitive_buffers(gs);

	if (gs->hacks.backbuffer_promotion && result.image)
	{
		if (priv_registers->pmode.EN1)
			pgs_gs_register_backbuffer_promotion_fbp(gs,
				pgs_dispfb_bits_page(&priv_registers->dispfb1, gs->vram_size));
		if (priv_registers->pmode.EN2)
			pgs_gs_register_backbuffer_promotion_fbp(gs,
				pgs_dispfb_bits_page(&priv_registers->dispfb2, gs->vram_size));
	}

	/* FFMD as it was */
	priv_registers->smode2.FFMD = ffmd;
	return result;
}
