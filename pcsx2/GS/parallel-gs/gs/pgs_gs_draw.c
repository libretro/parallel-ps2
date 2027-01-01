/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The GS's drawing kick (pgs_gs.h): vertices into a render pass's
 * primitives, the state, textures and feedback they draw with. MSVC C89. */

#include <assert.h>
#include <string.h>

#include "pgs_gs.h"
#include "pgs_prim_state.h"
#include "pgs_texture_policy.h"
#include "pgs_prim_raster.h"
#include "pgs_rr5_backdrop.h"
#include "pgs_upscaler.h"
#include "pgs_vertex_kernels.h"
#include "shaders/swizzle_utils.h"

#ifdef ENABLE_PCSX2_PROFILER
#include "pcsx2/Profiler.h"
#else
#define PROFILE_ZONE_BEGIN(z) 0
#define PROFILE_ZONE_END(z, prev) do { (void)(prev); } while (0)
#endif

float lrps2_rrv_backdrop_columns(void);
int lrps2_rrv_backdrop_pal(void);

/* The kernels address the two structs by byte offset: their shared layout
 * pinned here. */
typedef char pgs_gs_attr_layout[(sizeof(VertexAttribute) == PGS_ATTR_SIZE &&
                                 offsetof(VertexAttribute, st) == PGS_ATTR_ST_OFFSET &&
                                 offsetof(VertexAttribute, q) == PGS_ATTR_Q_OFFSET &&
                                 offsetof(VertexAttribute, fog) == PGS_ATTR_FOG_OFFSET &&
                                 offsetof(VertexPosition, z) == 8 && sizeof(VertexPosition) == 16) ? 1 : -1];
/* (a texture source is TEX0 and CLAMP, read as two words by pgs_clut.c) */
typedef char pgs_gs_texture_source_layout[sizeof(pgs_gs_texture_source) == 2 * sizeof(uint64_t) ? 1 : -1];

/* --- the vertex queue ---------------------------------------------------------- */

void pgs_gs_reset_vertex_queue(pgs_gs *gs)
{
	gs->vertex_queue.count = 0;
	gs->vertex_queue.head = 0;
}

static PGS_KICK_INLINE void pgs_gs_shift_vertex_queue(pgs_gs *gs)
{
	if (gs->vertex_queue.count == 3)
	{
		gs->vertex_queue.head = PGS_GS_VQ_SLOT(gs, 1);
		gs->vertex_queue.count = 2;
	}
}

static PGS_KICK_INLINE void pgs_gs_gather_kick_regs(const pgs_gs *gs, struct pgs_kick_regs *g)
{
	g->st = gs->registers.st.bits;
	g->rgbaq = gs->registers.rgbaq.bits;
	g->uv = gs->registers.uv.words[0];
	g->fog = gs->registers.fog.words[1] >> 24;
	g->ofx = gs->render_pass.ofx;
	g->ofy = gs->render_pass.ofy;
}

void pgs_gs_vertex_kick_xyz(pgs_gs *gs, uint32_t lo, uint32_t hi)
{
	struct pgs_kick_regs g;
	unsigned slot;
	pgs_gs_shift_vertex_queue(gs);
	pgs_gs_gather_kick_regs(gs, &g);
	slot = PGS_GS_VQ_SLOT(gs, gs->vertex_queue.count);
	pgs_build_position_padded(&g, lo, hi, &gs->vertex_queue.pos[slot]);
	pgs_build_attribute(&g, (float)g.fog, &gs->vertex_queue.attr[slot]);
	gs->vertex_queue.count++;
}

void pgs_gs_vertex_kick_xyzf(pgs_gs *gs, uint32_t lo, uint32_t hi, uint32_t packed_z, int packed_ftoi4)
{
	struct pgs_kick_regs g;
	unsigned slot;
	pgs_gs_shift_vertex_queue(gs);
	pgs_gs_gather_kick_regs(gs, &g);
	slot = PGS_GS_VQ_SLOT(gs, gs->vertex_queue.count);
	/* XYZF2 carries Z in 24 bits and fog in the top byte of the same word. */
	pgs_build_position_padded(&g, lo, hi & 0xffffffu, &gs->vertex_queue.pos[slot]);
	pgs_build_attribute(&g, (float)(hi >> 24), &gs->vertex_queue.attr[slot]);
	if (gs->field_display_mode == 2 && packed_ftoi4)
	{
		const uint32_t tag = (packed_z & 0x0fffffffu) | 0x80000000u;
		memcpy((uint8_t *)&gs->vertex_queue.pos[slot] + 12, &tag, 4);
	}
	gs->vertex_queue.count++;
}

/* A vertex of the field display's derived raster
 * (patch_manager/ridge_racer_v) */
static void pgs_gs_finish_field_vertex(pgs_gs *gs, VertexPosition *pos, VertexAttribute *attr)
{
	const ContextState *native = &gs->registers.ctx[gs->registers.prim.desc.CTXT];
	const unsigned channel_tile = rr5_render_channel_tile(native->tex0.bits, native->clamp.bits, native->alpha.bits,
	                                                      native->frame.bits);
	uint32_t tag;
	memcpy(&tag, (const uint8_t *)pos + 12, 4);
	if ((rr5_render_main(native->frame.bits) || rr5_render_depth_target(native->frame.bits)) &&
	    !(gs->field_full_overlay && channel_tile))
	{
		pos->pos.x = rr5_render_scale(pos->pos.x, gs->field_display_width, 640);
		pos->pos.y = rr5_render_scale(pos->pos.y, 480, 224);
	}
	if (gs->field_display_mode == 2 &&
	    (rr5_render_main(native->frame.bits) || rr5_render_depth_target(native->frame.bits)))
	{
		pos->z = rr5_render_depth((tag & 0x80000000u) ? tag : pos->z, (tag & 0x80000000u) != 0);
		if (rr5_render_depth_target(native->frame.bits))
			attr->rgba = rr5_render_depth(attr->rgba, 0);
	}
	rr5_render_attribute(&attr->st.x, &attr->st.y, &attr->uv.x, &attr->uv.y, native->tex0.bits,
	                     gs->field_display_width);
	if (channel_tile)
	{
		attr->st.x *= 16.0f;
		attr->st.y *= 8.0f;
	}
}

/* --- the render pass's frame buffer -------------------------------------------- */

static void pgs_gs_mark_render_pass_has_texture_feedback(pgs_gs *gs, const TEX0Bits *tex0,
	pgs_render_pass_feedback mode)
{
	pgs_gs_render_pass *rpass = &gs->render_pass;
	if (rpass->feedback_mode != PGS_RENDER_PASS_FEEDBACK_NONE && mode != rpass->feedback_mode)
		pgs_page_tracker_flush_render_pass(&gs->tracker, PGS_FLUSH_REASON_TEXTURE_HAZARD);

	if (rpass->feedback_mode != PGS_RENDER_PASS_FEEDBACK_NONE)
	{
		if ((uint32_t)tex0->PSM != rpass->feedback_psm ||
		    (is_palette_format(rpass->feedback_psm) && rpass->feedback_cpsm != (uint32_t)tex0->CPSM))
			pgs_page_tracker_flush_render_pass(&gs->tracker, PGS_FLUSH_REASON_TEXTURE_HAZARD);
	}

	if (rpass->feedback_mode == PGS_RENDER_PASS_FEEDBACK_NONE)
	{
		rpass->feedback_mode = mode;
		rpass->feedback_psm = (uint32_t)tex0->PSM;
		rpass->feedback_cpsm = is_palette_format(rpass->feedback_psm) ? (uint32_t)tex0->CPSM : 0;
	}

	if (rpass->feedback_mode == PGS_RENDER_PASS_FEEDBACK_DEPTH)
		rpass->instances[rpass->current_instance].z_feedback = 1;
}

static void pgs_gs_check_frame_buffer_state(pgs_gs *gs)
{
	pgs_gs_render_pass *rpass = &gs->render_pass;
	const ContextState *ctx = pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT);
	pgs_gs_instance *inst;
	int fb_delta, z_delta;

	if (!pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_FB_BIT))
	{
		assert(pgs_frame_bits_compatible(&rpass->instances[rpass->current_instance].frame.desc, &ctx->frame.desc,
		                                 gs->vram_size));
		assert(pgs_zbuf_bits_compatible(&rpass->instances[rpass->current_instance].zbuf.desc, &ctx->zbuf.desc,
		                                gs->vram_size));
		return;
	}

	inst = &rpass->instances[rpass->current_instance];
	fb_delta = !pgs_frame_bits_compatible(&inst->frame.desc, &ctx->frame.desc, gs->vram_size);
	z_delta = !pgs_zbuf_bits_compatible(&inst->zbuf.desc, &ctx->zbuf.desc, gs->vram_size);

	if (rpass->primitive_count && (fb_delta || (z_delta && inst->z_sensitive)))
	{
		/* Short-term cached textures end the pass at any frame buffer
		 * change: they are invalidated on it, deferred until then. */
		const int can_fuse_render_pass = !rpass->has_hazardous_short_term_texture_caching;
		uint32_t instance;

		rpass->current_instance = rpass->num_instances;
		if (can_fuse_render_pass)
		{
			for (instance = 0; instance < rpass->num_instances; instance++)
			{
				const pgs_gs_instance *test_inst = &rpass->instances[instance];
				if (pgs_frame_bits_compatible(&test_inst->frame.desc, &ctx->frame.desc, gs->vram_size) &&
				    (!test_inst->z_sensitive ||
				     pgs_zbuf_bits_compatible(&test_inst->zbuf.desc, &ctx->zbuf.desc, gs->vram_size)))
				{
					rpass->current_instance = instance;
					break;
				}
			}
		}

		if (rpass->current_instance == rpass->num_instances)
		{
			/* a new offset instance if there is room, else an early flush */
			if (rpass->num_instances < PGS_MAX_RENDER_PASS_INSTANCES && can_fuse_render_pass)
			{
				pgs_gs_instance *fresh = &rpass->instances[rpass->current_instance];
				memset(fresh, 0, sizeof(*fresh));
				fresh->bb.x = INT32_MAX;
				fresh->bb.y = INT32_MAX;
				fresh->bb.z = INT32_MIN;
				fresh->bb.w = INT32_MIN;
				rpass->num_instances++;
				pgs_page_tracker_invalidate_texture_cache(&gs->tracker, rpass->clut_instance);
				if (rpass->has_optimized_short_term_texture_caching)
					pgs_page_tracker_invalidate_fb_write_short_term_references(&gs->tracker);
			}
			else
			{
				/* The pass starts over from its last instance; the frame
				 * and Z set below replace what that held. */
				rpass->current_instance = rpass->num_instances - 1;
				pgs_gs_flush_pending_transfer(gs, 1);
				pgs_page_tracker_flush_render_pass(&gs->tracker, PGS_FLUSH_REASON_FB_POINTER);
			}
		}

		/* the new context's structures brought up to date */
		fb_delta = 1;
		z_delta = 1;
		rpass->last_triangle_is_parallelogram_candidate = 0;
		inst = &rpass->instances[rpass->current_instance];
	}

	if (fb_delta)
	{
		const LocalDataStructure fb_layout = get_data_structure(ctx->frame.desc.PSM);
		inst->fb_page_width_log2 = fb_layout.page_width_log2;
		inst->fb_page_height_log2 = fb_layout.page_height_log2;
		inst->frame = ctx->frame;
		gs->state_tracker.dirty_flags |= PGS_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT;
	}

	if (z_delta)
	{
		const LocalDataStructure z_layout = get_data_structure(ctx->zbuf.desc.PSM);
		inst->z_page_width_log2 = z_layout.page_width_log2;
		inst->z_page_height_log2 = z_layout.page_height_log2;
		inst->zbuf = ctx->zbuf;
		gs->state_tracker.dirty_flags |= PGS_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT;
	}

	/* An implicit TEXFLUSH: the texture checked again on a frame buffer change. */
	if (fb_delta || z_delta)
		gs->state_tracker.texflush_counter++;

	assert(pgs_frame_bits_compatible(&inst->frame.desc, &ctx->frame.desc, gs->vram_size));
	assert(pgs_zbuf_bits_compatible(&inst->zbuf.desc, &ctx->zbuf.desc, gs->vram_size));
}

static pgs_page_rect pgs_gs_compute_fb_rect(const pgs_gs *gs)
{
	const pgs_gs_instance *inst = &gs->render_pass.instances[gs->render_pass.current_instance];
	/* (the box is not degenerate by now: pgs_util.c) */
	assert(inst->bb.x <= inst->bb.z);
	assert(inst->bb.y <= inst->bb.w);
	return pgs_compute_buffer_page_rect(pgs_frame_bits_page(&inst->frame.desc, gs->vram_size), &inst->bb,
	                                    inst->fb_page_width_log2, inst->fb_page_height_log2, inst->frame.desc.FBW,
	                                    inst->frame.desc.PSM, inst->frame.desc.PSM);
}

static pgs_page_rect pgs_gs_compute_z_rect(const pgs_gs *gs)
{
	const pgs_gs_instance *inst = &gs->render_pass.instances[gs->render_pass.current_instance];
	assert(inst->bb.x <= inst->bb.z);
	assert(inst->bb.y <= inst->bb.w);
	/* (pgs_util.c; the frame's FBW, as the depth buffer shares it) */
	return pgs_compute_buffer_page_rect(pgs_zbuf_bits_page(&inst->zbuf.desc, gs->vram_size), &inst->bb,
	                                    inst->z_page_width_log2, inst->z_page_height_log2, inst->frame.desc.FBW,
	                                    inst->zbuf.desc.PSM | PGS_ZBUF_PSM_MSB, inst->zbuf.desc.PSM);
}

/* --- state vectors ------------------------------------------------------------------- */

static uint32_t pgs_gs_find_or_place_unique_state_vector(pgs_gs *gs, const StateVector *state)
{
	pgs_gs_render_pass *rpass = &gs->render_pass;
	StateVector *last_state = &gs->state_tracker.last_state_vector;
	pgs_gs_state_vector_index *cached;
	granite_hash state_hash;
	uint32_t state_index;
	int created;

	if (rpass->num_state_vectors && state->blend_mode == last_state->blend_mode &&
	    state->combiner == last_state->combiner && state->dimx.x == last_state->dimx.x &&
	    state->dimx.y == last_state->dimx.y)
		return gs->state_tracker.last_state_index;

	state_hash = GRANITE_HASH_INIT;
	state_hash = granite_hash_u32(state_hash, state->blend_mode);
	state_hash = granite_hash_u32(state_hash, state->combiner);
	state_hash = granite_hash_u32(state_hash, state->dimx.x);
	state_hash = granite_hash_u32(state_hash, state->dimx.y);

	cached = (pgs_gs_state_vector_index *)granite_flat_map_find(&rpass->state_vector_map, state_hash);
	if (cached)
		state_index = cached->index;
	else
	{
		state_index = rpass->num_state_vectors;
		rpass->state_vectors[rpass->num_state_vectors++] = *state;
		cached = (pgs_gs_state_vector_index *)granite_flat_map_insert(&rpass->state_vector_map, state_hash,
		                                                              &created);
		if (cached)
			cached->index = state_index;
	}

	*last_state = *state;
	gs->state_tracker.last_state_index = state_index;
	return state_index;
}

/* The registers a draw reads, for pgs_prim_state.c. */
static void pgs_gs_fill_prim_regs(pgs_prim_regs *r, const RegisterState *registers, const ContextState *ctx)
{
	r->prim = registers->prim.bits;
	r->test = ctx->test.bits;
	r->alpha = ctx->alpha.bits;
	r->fba = ctx->fba.bits;
	r->tex0 = ctx->tex0.bits;
	r->tex1 = ctx->tex1.bits;
	r->clamp = ctx->clamp.bits;
	r->zbuf = ctx->zbuf.bits;
	r->frame = ctx->frame.bits;
	r->texa = registers->texa.bits;
	r->dthe = registers->dthe.bits;
	r->dimx = registers->dimx.bits;
	r->pabe = registers->pabe.bits;
	r->colclamp = registers->colclamp.bits;
	r->scanmsk = registers->scanmsk.bits;
	r->fogcol = registers->fogcol.bits;
}

/* (pgs_prim_state.c) */
static uint32_t pgs_gs_drawing_kick_update_state_vector(pgs_gs *gs)
{
	pgs_prim_regs regs;
	StateVector state;
	if (!pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_STATE_BIT))
		return gs->state_tracker.last_state_index;

	pgs_gs_fill_prim_regs(&regs, &gs->registers, pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT));
	pgs_state_vector_build(&regs, &state);
	return pgs_gs_find_or_place_unique_state_vector(gs, &state);
}

/* --- textures ------------------------------------------------------------------------ */

static void pgs_gs_update_texture_page_rects(pgs_gs *gs)
{
	const ContextState *ctx = pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT);
	pgs_gs_tracker_texture *tex = &gs->state_tracker.tex;
	uint32_t rect[4];
	rect[0] = tex->rect.x;
	rect[1] = tex->rect.y;
	rect[2] = tex->rect.width;
	rect[3] = tex->rect.height;
	/* (pgs_util.c) */
	pgs_texture_level_page_rects(rect, tex->rect.levels, tex->levels, (uint32_t)ctx->tex0.desc.PSM,
	                             tex->page_rects);
}

static void pgs_gs_texture_page_rects_read_safe_region(pgs_gs *gs)
{
	pgs_page_rect rect;
	memset(&rect, 0, sizeof(rect));
	rect.base_page = gs->render_pass.potential_feedback.base_page;
	rect.page_width = gs->render_pass.potential_feedback.max_safe_page + 1;
	rect.page_height = 1;
	rect.page_stride = 0;
	rect.block_mask = UINT32_MAX;
	rect.write_mask = UINT32_MAX;
	pgs_page_tracker_mark_texture_read(&gs->tracker, &rect);
}

static void pgs_gs_texture_page_rects_read_full(pgs_gs *gs)
{
	uint32_t level;
	for (level = 0; level < gs->state_tracker.tex.rect.levels; level++)
		pgs_page_tracker_mark_texture_read(&gs->tracker, &gs->state_tracker.tex.page_rects[level]);
}

static void pgs_gs_texture_page_rects_read_region(pgs_gs *gs, const ivec4 *uv_bb)
{
	const ContextState *ctx = pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT);
	pgs_page_rect rect;
	int checked;

	assert(gs->render_pass.is_potential_feedback);
	assert(gs->state_tracker.tex.rect.levels == 1);
	assert(uv_bb->z >= 0);
	assert(uv_bb->w >= 0);
	/* (pgs_util.c; the dirty flag cleared either way) */
	checked = !pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT);
	if (pgs_texture_region_page_rect(rr5_render_texture_base(ctx->tex0.bits, gs->field_display_width), uv_bb,
	                                 &gs->render_pass.potential_feedback, checked, &rect))
		pgs_page_tracker_mark_texture_read(&gs->tracker, &rect);
}

/* The pages a draw samples, @uv_bb, against the frame buffer writes of
 * this render pass: the pass ends only if one of them was written in it. */
static void pgs_gs_texture_page_rects_read_uv(pgs_gs *gs, const ivec4 *uv_bb)
{
	const ContextState *ctx = pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT);
	pgs_page_rect rect;
	/* (pgs_util.c) */
	if (!pgs_texture_uv_page_rect(rr5_render_texture_base(ctx->tex0.bits, gs->field_display_width), ctx->tex0.bits,
	                              uv_bb, &rect))
	{
		pgs_gs_texture_page_rects_read_full(gs);
		return;
	}
	pgs_page_tracker_mark_texture_read(&gs->tracker, &rect);
}

void pgs_gs_invalidate_texture_hash(pgs_gs *gs, granite_hash hash, int clut)
{
	if (!clut)
	{
		/* (a CLUT texture has the palette bank in its hash) */
		pgs_gs_texture_index *tex = (pgs_gs_texture_index *)granite_flat_map_find(&gs->render_pass.texture_map,
		                                                                          hash);
		if (tex)
			tex->valid = 0;
	}
	pgs_gs_mark_texture_state_dirty(gs);
}

/* Every texture of the pass not cached past it read again at its next use
 * (a page's list of them was full when one was written to). */
void pgs_gs_forget_short_term_textures(pgs_gs *gs)
{
	size_t cursor = 0;
	void *entry;
	while ((entry = granite_flat_map_next(&gs->render_pass.texture_map, &cursor)) != NULL)
	{
		pgs_gs_texture_index *tex = (pgs_gs_texture_index *)entry;
		if (!tex->long_term)
			tex->valid = 0;
	}
	pgs_gs_mark_texture_state_dirty(gs);
}

void pgs_gs_mark_texture_state_dirty(pgs_gs *gs)
{
	gs->state_tracker.last_texture_index = UINT32_MAX;
	gs->state_tracker.last_texture_index_valid_at_texflush = 0;
	gs->state_tracker.dirty_flags |= PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT;
}

/* (the parts of a texture descriptor that key its upload) */
static int pgs_gs_texture_descriptor_equal(const pgs_texture_descriptor *a, const pgs_texture_descriptor *b)
{
	return a->tex0 == b->tex0 && a->tex1 == b->tex1 && a->miptbp1_3 == b->miptbp1_3 &&
	       a->miptbp4_6 == b->miptbp4_6 && a->texa == b->texa && a->clamp == b->clamp &&
	       a->palette_bank == b->palette_bank && a->samples == b->samples;
}

/* The native view of the field display's colour page a draw samples,
 * brought up to date (patch_manager/ridge_racer_v) */
static void pgs_gs_update_rr5_colour_view(pgs_gs *gs)
{
	const ContextState *guest = &gs->registers.ctx[gs->registers.prim.desc.CTXT];
	unsigned native_page;
	if (rr5_render_full_lookup(guest->tex0.bits, gs->field_display_width))
		gs->field_full_overlay = 1;
	else if (rr5_render_colour_lookup(guest->tex0.bits, guest->clamp.bits, &native_page))
	{
		const unsigned index = native_page ? 1 : 0;
		gs->field_full_overlay = 0;
		if (gs->field_mirror_epoch[index] != gs->field_colour_epoch[index])
		{
			pgs_page_rect source, destination;
			if (gs->field_display_width == 720 && native_page == 0 && !gs->field_depth_spilled)
			{
				pgs_gs_prepare_rr5_native_depth(gs, 1);
				pgs_page_tracker_flush_render_pass(&gs->tracker, PGS_FLUSH_REASON_TEXTURE_HAZARD);
				pgs_renderer_copy_rr5_wrapped_depth(&gs->renderer, 1);
				gs->field_depth_spilled = 1;
			}
			memset(&source, 0, sizeof(source));
			memset(&destination, 0, sizeof(destination));
			source.base_page = rr5_render_colour_page(native_page, gs->field_display_width);
			source.page_width = rr5_render_pages(gs->field_display_width);
			source.page_height = 1;
			source.block_mask = source.write_mask = UINT32_MAX;
			destination.base_page = native_page;
			destination.page_width = 70;
			destination.page_height = 1;
			destination.block_mask = destination.write_mask = UINT32_MAX;
			(void)pgs_page_tracker_mark_transfer_copy(&gs->tracker, &destination, &source);
			pgs_page_tracker_invalidate_texture_cache(&gs->tracker, gs->render_pass.clut_instance);
			pgs_renderer_materialize_rr5_native_view(&gs->renderer, source.base_page, native_page,
			                                         gs->field_display_width, 0);
			gs->field_mirror_epoch[index] = gs->field_colour_epoch[index];
		}
	}
}

static uint32_t pgs_gs_drawing_kick_update_texture(pgs_gs *gs, int feedback_mode, const ivec4 *uv_bb,
	const ivec4 *bb)
{
	pgs_gs_render_pass *rpass = &gs->render_pass;
	pgs_gs_state_tracker *st = &gs->state_tracker;
	const PRIMReg *prim = &gs->registers.prim;
	const ContextState *ctx;
	pgs_texture_descriptor desc;
	pgs_texture_policy_input policy_in;
	pgs_texture_policy policy;
	pgs_gs_texture_index *cached_index;
	TEX0Reg tex0;
	CLAMPReg clamp;
	uint64_t upload_tex0, upload_miptbp[2];
	uint32_t csa_mask, psm, width, height, page_height, texture_index;
	granite_hash texture_hash;
	int uses_texa, long_term_cache_texture, track_source_pages, skip_hazard_checks;

	if (gs->field_display_width)
		pgs_gs_update_rr5_colour_view(gs);

	if (!pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_TEX_BIT))
	{
		assert(st->last_texture_index != UINT32_MAX);
		assert(st->last_texture_index_valid_at_texflush == st->texflush_counter);
		return st->last_texture_index;
	}

	ctx = pgs_gs_rendering_context(gs, prim->desc.CTXT);

	if (feedback_mode == PGS_FB_FEEDBACK_PIXEL)
	{
		pgs_gs_mark_render_pass_has_texture_feedback(gs, &ctx->tex0.desc,
		                                             rpass->is_color_feedback ? PGS_RENDER_PASS_FEEDBACK_COLOR :
		                                             PGS_RENDER_PASS_FEEDBACK_DEPTH);

		/* the current CLUT upload locked as read */
		if (is_palette_format(rpass->feedback_psm))
			pgs_renderer_mark_clut_read(&gs->renderer, rpass->clut_instance);

		/* The index of on-tile feedback: 1024 CLUT instances and 32
		 * sub-banks fit in 15 bits, the MSB of 16 marks feedback. */
		return (1u << (TEX_TEXTURE_INDEX_BITS - 1u)) | (rpass->clut_instance * 32 + (uint32_t)ctx->tex0.desc.CSA);
	}

	memset(&desc, 0, sizeof(desc));
	/* what does not affect the upload left out */
	desc.tex1 = ctx->tex1.bits;
	desc.clamp = ctx->clamp.bits;
	desc.samples = 1;

	/* what does not affect the upload; the CLUT banks read */
	csa_mask = pgs_texture_upload_tex0(ctx->tex0.bits, &upload_tex0, &uses_texa);
	desc.tex0 = upload_tex0;
	if (uses_texa)
		desc.texa = gs->registers.texa.bits;
	tex0.bits = desc.tex0;

	psm = (uint32_t)tex0.desc.PSM;
	if (is_palette_format(psm))
	{
		desc.palette_bank = rpass->clut_instance;
		desc.latest_palette_bank = rpass->latest_clut_instance;
		/* the current CLUT upload locked as read */
		pgs_renderer_mark_clut_read(&gs->renderer, rpass->clut_instance);
	}

	/* How it is cached, and the CLAMP and TEX1 it is keyed on
	 * (pgs_texture_policy.c) */
	policy_in.feedback_mode = (uint32_t)feedback_mode;
	policy_in.prim = prim->bits;
	policy_in.frame = ctx->frame.bits;
	policy_in.tex0 = desc.tex0;
	policy_in.channel_shuffle = rpass->current_primitive_is_channel_shuffle;
	policy_in.parallelogram_candidate = rpass->last_triangle_is_parallelogram_candidate;
	policy_in.potential_feedback = rpass->is_potential_feedback;
	policy_in.disable_mipmaps = gs->hacks.disable_mipmaps;
	policy_in.uv_bb = &uv_bb->x;
	policy_in.bb = &bb->x;
	pgs_texture_cache_policy(&policy_in, &desc.clamp, &desc.tex1, &policy);
	long_term_cache_texture = policy.long_term != 0;
	track_source_pages = policy.track_source_pages != 0;
	width = 1u << (uint32_t)tex0.desc.TW;
	height = 1u << (uint32_t)tex0.desc.TH;
	page_height = get_data_structure(psm).page_height;

	/* (memoized) */
	st->tex.rect = desc.rect = pgs_compute_effective_texture_rect(desc.tex0, desc.tex1, desc.clamp);
	st->tex.levels[0].base = rr5_render_texture_base(desc.tex0, gs->field_display_width);
	st->tex.levels[0].stride = tex0.desc.TBW;

	/* The levels' bases and strides, and the TEX1 the upload sees
	 * (pgs_util.c; a level is a base and a stride). */
	pgs_texture_upload_levels(desc.rect.levels, ctx->miptbl_1_3.bits, ctx->miptbl_4_6.bits, upload_miptbp,
	                          &st->tex.levels[0].base);
	desc.miptbp1_3 = upload_miptbp[0];
	desc.miptbp4_6 = upload_miptbp[1];
	desc.tex1 = pgs_texture_upload_tex1(desc.tex1);

	pgs_gs_update_texture_page_rects(gs);

	/* Super-sampled textures, conservatively: for per-pixel effects that
	 * test pixels, and blits that keep each sample. */
	if (desc.rect.levels == 1 && (gs->super_sampled_textures || gs->super_sampled_copies) &&
	    get_bits_per_pixel(psm) >= 8 && prim->desc.PRIM == PGS_PRIMTYPE_SPRITE &&
	    pgs_page_tracker_texture_may_super_sample(&gs->tracker, &st->tex.page_rects[0]))
		desc.samples = 1u << (gs->sampling_rate_x_log2 + gs->sampling_rate_y_log2);

	texture_hash = GRANITE_HASH_INIT;
	texture_hash = granite_hash_u64(texture_hash, desc.tex0);
	texture_hash = granite_hash_u64(texture_hash, desc.tex1);
	texture_hash = granite_hash_u64(texture_hash, desc.texa);
	texture_hash = granite_hash_u64(texture_hash, desc.miptbp1_3);
	texture_hash = granite_hash_u64(texture_hash, desc.miptbp4_6);
	texture_hash = granite_hash_u64(texture_hash, desc.clamp);
	/* The palette bank keys it too: the same texture with different
	 * palettes held in the memoization at once. The page tracker never
	 * keeps more than one alive, so the variants last as long as the
	 * pass. */
	texture_hash = granite_hash_u64(texture_hash, desc.palette_bank);
	texture_hash = granite_hash_u32(texture_hash, desc.samples);
	cached_index = (pgs_gs_texture_index *)granite_flat_map_find(&rpass->texture_map, texture_hash);

	/* Explicit feedback skips none of these checks: mostly potential
	 * feedback, and textures just above the frame buffer pointer. */
	skip_hazard_checks = cached_index && cached_index->valid && cached_index->valid_at_texflush == st->texflush_counter &&
	                     feedback_mode == PGS_FB_FEEDBACK_NONE;

	if (!skip_hazard_checks)
	{
		if (rpass->is_potential_feedback)
		{
			/* alive until the pass ends, or a copy hazard */
			long_term_cache_texture = 0;
			pgs_gs_texture_page_rects_read_region(gs, uv_bb);
		}
		else if (long_term_cache_texture)
			pgs_gs_texture_page_rects_read_full(gs);
		else if (track_source_pages)
			pgs_gs_texture_page_rects_read_uv(gs, uv_bb);

		/* (the pass may have been flushed) */
		cached_index = (pgs_gs_texture_index *)granite_flat_map_find(&rpass->texture_map, texture_hash);

		/* Started long-term, but drawn on top of in sliced mode: that
		 * reference cannot be used. */
		if (cached_index && cached_index->valid && cached_index->long_term && !long_term_cache_texture)
		{
			pgs_gs_texture_page_rects_read_full(gs);
			cached_index = (pgs_gs_texture_index *)granite_flat_map_find(&rpass->texture_map, texture_hash);
		}
	}

	if (!long_term_cache_texture)
		rpass->has_hazardous_short_term_texture_caching = 1;

	if (st->last_texture_index != UINT32_MAX && rpass->num_textures &&
	    pgs_gs_texture_descriptor_equal(&st->last_texture_descriptor, &desc))
	{
		st->last_texture_index_valid_at_texflush = st->texflush_counter;
		if (cached_index && cached_index->valid)
			cached_index->valid_at_texflush = st->texflush_counter;
		return st->last_texture_index;
	}

	if (cached_index && cached_index->valid)
		texture_index = cached_index->index;
	else
	{
		granite_image_handle *image;
		pgs_texture_info *info;
		int created;

		/* Not cached in the page tracker: hazards tracked at least at the
		 * first read from VRAM, not at any read after. */
		if (rpass->is_potential_feedback)
			pgs_gs_texture_page_rects_read_safe_region(gs);
		else if (!long_term_cache_texture || skip_hazard_checks)
			pgs_gs_texture_page_rects_read_full(gs);

		if (long_term_cache_texture)
		{
			/* Frame buffer textures get analysed properly: unlikely to
			 * persist across passes anyway. So do very large ones, which
			 * are probably not 1k in reality. (After the short-term hazard
			 * is set: this is purely an optimization.) */
			const uint32_t pixel_count = desc.rect.width * desc.rect.height;
			const uint32_t pixel_threshold =
				pgs_page_tracker_texture_may_super_sample(&gs->tracker, &st->tex.page_rects[0]) ? 128 * 128 :
				512 * 512;

			/* wider or taller than the stride, where it matters: likely not
			 * this large, sampler feedback opted in */
			if (desc.rect.levels == 1 &&
			    (pixel_count > pixel_threshold || desc.rect.width >= 1024 || desc.rect.height >= 1024 ||
			     (desc.rect.width > tex0.desc.TBW * 64 && desc.rect.height > page_height)))
			{
				long_term_cache_texture = 0;
				rpass->has_optimized_short_term_texture_caching = 1;
			}
		}

		/* (the tracker keeps its reference: one of our own) */
		image = (granite_image_handle *)pgs_page_tracker_find_cached_texture(&gs->tracker, texture_hash);
		if (image)
			granite_image_retain(image);
		else
		{
			desc.hash = texture_hash;
			image = pgs_renderer_create_cached_texture(&gs->renderer, &desc);

			/* Long-term references can persist across passes, for normal
			 * resource textures, invalidated as a copy or a frame buffer
			 * write overwrites them. */
			if (long_term_cache_texture)
			{
				if (desc.samples == 1 && desc.rect.levels == 1 && st->tex.page_rects[0].page_width == 1 &&
				    st->tex.page_rects[0].page_height == 1)
					st->last_cpu_compatible_cache_tbp0 = rr5_render_texture_base(desc.tex0, gs->field_display_width);
				else
					st->last_cpu_compatible_cache_tbp0 = UINT32_MAX;

				/* Super-sampled textures need cache invalidation and WAR
				 * tracking too; the tracker promotes only single-sampled
				 * images to CPU uploads. (A reference handed to it.) */
				if (image)
				{
					granite_image_retain(image);
					if (pgs_page_tracker_register_cached_texture(&gs->tracker, st->tex.page_rects, desc.rect.levels,
					                                             csa_mask, rpass->clut_instance, texture_hash, image,
					                                             image->state.info.layers) == PGS_UPLOAD_CPU)
						pgs_renderer_promote_cached_texture_upload_cpu(&gs->renderer, &st->tex.page_rects[0]);
				}
			}
			else
			{
				/* Potential feedback textures are handled explicitly against
				 * frame buffer hazards, but copy hazards still count. */
				pgs_page_tracker_register_short_term_cached_texture(&gs->tracker, st->tex.page_rects,
				                                                    desc.rect.levels, texture_hash);
				if (image)
				{
					granite_image_retain(image);
					pgs_renderer_recycle_image(&gs->renderer, image);
				}
			}

			pgs_renderer_commit_cached_texture(&gs->renderer, rpass->num_textures,
			                                   desc.rect.levels == 1 && !long_term_cache_texture);
		}

		texture_index = rpass->num_textures;

		if (cached_index)
		{
			cached_index->valid_at_texflush = st->texflush_counter;
			cached_index->index = texture_index;
			cached_index->valid = 1;
		}
		else
		{
			pgs_gs_texture_index *tex = (pgs_gs_texture_index *)granite_flat_map_insert(&rpass->texture_map,
			                                                                            texture_hash, &created);
			if (tex)
			{
				tex->valid_at_texflush = st->texflush_counter;
				tex->index = texture_index;
				tex->long_term = (uint8_t)long_term_cache_texture;
				tex->valid = 1;
			}
		}

		info = &rpass->tex_infos[texture_index];
		memset(info, 0, sizeof(*info));
		info->texture_image = image;
		info->info.sizes.x = (float)width;
		info->info.sizes.y = (float)height;
		info->info.sizes.z = 1.0f / (float)granite_image_width(image, 0);
		info->info.sizes.w = 1.0f / (float)granite_image_height(image, 0);

		clamp.bits = desc.clamp;
		if ((uint32_t)clamp.desc.WMS == PGS_CLAMP_CLAMP)
		{
			info->info.region.x = 0.0f;
			info->info.region.z = (float)granite_image_width(image, 0) - 1.0f;
		}
		else if ((uint32_t)clamp.desc.WMS == PGS_CLAMP_REGION_CLAMP)
		{
			info->info.region.x = (float)(uint32_t)clamp.desc.MINU;
			info->info.region.z = (float)(uint32_t)clamp.desc.MAXU;
		}

		if ((uint32_t)clamp.desc.WMT == PGS_CLAMP_CLAMP)
		{
			info->info.region.y = 0.0f;
			info->info.region.w = (float)granite_image_height(image, 0) - 1.0f;
		}
		else if ((uint32_t)clamp.desc.WMT == PGS_CLAMP_REGION_CLAMP)
		{
			info->info.region.y = (float)(uint32_t)clamp.desc.MINV;
			info->info.region.w = (float)(uint32_t)clamp.desc.MAXV;
		}

		info->info.bias.x = -(float)desc.rect.x * info->info.sizes.z;
		info->info.bias.y = -(float)desc.rect.y * info->info.sizes.w;

		info->info.arrayed = (int)(desc.samples > 1);
		info->info.flags = long_term_cache_texture ? TEX_INFO_LONG_TERM_REFERENCE : 0;
		if (info->info.arrayed)
			rpass->tex_infos_has_super_samples = 1;

		/* A palette texture's texels are indices, bytes of memory rather
		 * than colours: in an 8- or 4-bit view of what was drawn at 32
		 * bits, the texel beside one is another channel or another pixel,
		 * so blending or resampling across texels mixes bytes that do not
		 * belong together. Sample k of the texel is sample k of the byte,
		 * so that one is read. */
		if (info->info.arrayed && is_palette_format(psm))
			info->info.flags |= TEX_INFO_FORCE_SAMPLE_MAPPING;

		rpass->tex_sources[texture_index].tex0 = ctx->tex0.desc;
		rpass->tex_sources[texture_index].clamp = clamp.desc;
		rpass->held_images[texture_index] = image;
		rpass->num_textures++;
	}

	st->last_texture_descriptor = desc;
	st->last_texture_index = texture_index;
	st->last_texture_index_valid_at_texflush = st->texflush_counter;
	st->texflush_counter_pending = 0;
	return texture_index;
}

static void pgs_gs_drawing_kick_update_state(pgs_gs *gs, int feedback_mode, const ivec4 *uv_bb, const ivec4 *bb)
{
	pgs_gs_state_tracker *st = &gs->state_tracker;
	pgs_prim_regs regs;
	int aa1, scanmsk, tall_scanmsk;

	if (!pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_PRIM_TEMPLATE_BIT))
		return;

	memset(&st->prim_template, 0, sizeof(st->prim_template));

	if (gs->registers.prim.desc.TME)
	{
		/* The half of the kick that needs the device: it consults the
		 * texture cache, which owns GPU images. The rest of the kick --
		 * assembly, snapping, cull, boxes -- needs neither, and is what
		 * could run on the producer thread; the ratio inverts between
		 * games (NFSU2 15% texture and 85% assembly, Tekken Tag 81% and
		 * 19%). */
		uint32_t tex_index;
		int per_sample = 0, force_mapping = 0;
		{
			const int zone = PROFILE_ZONE_BEGIN(ZONE_GS_KICKTEX);
			tex_index = pgs_gs_drawing_kick_update_texture(gs, feedback_mode, uv_bb, bb);
			PROFILE_ZONE_END(ZONE_GS_KICKTEX, zone);
		}
		/* (the registers as the texture's read left them) */
		pgs_gs_fill_prim_regs(&regs, &gs->registers, pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT));
		if (tex_index < PGS_MAX_TEXTURES)
		{
			const TexInfo *info = &gs->render_pass.tex_infos[tex_index].info;
			per_sample = info->arrayed != 0;
			force_mapping = (info->flags & TEX_INFO_FORCE_SAMPLE_MAPPING) != 0;
		}
		pgs_prim_texture_words(&regs, tex_index, per_sample, force_mapping, gs->hacks.disable_mipmaps,
		                       &st->prim_template.tex, &st->prim_template.tex2);
		if (gs->upscaler_lod_bias)
			st->prim_template.tex2 = pgs_upscaler_lod(st->prim_template.tex, st->prim_template.tex2,
			                                          gs->upscaler_lod_bias);
	}
	else
		pgs_gs_fill_prim_regs(&regs, &gs->registers, pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT));

	/* The state after the texture's, as reading a texture may flush,
	 * which resets the state vectors. */
	st->prim_template.state = pgs_prim_state_word(&regs, pgs_gs_drawing_kick_update_state_vector(gs),
	                                              (gs->render_pass.is_color_feedback ||
	                                               gs->render_pass.is_depth_feedback) &&
	                                              feedback_mode == PGS_FB_FEEDBACK_PIXEL,
	                                              &bb->x, &aa1, &scanmsk, &tall_scanmsk);
	if (aa1)
		gs->render_pass.has_aa1 = 1;
	if (scanmsk)
		gs->render_pass.has_scanmsk = 1;
	/* Somewhat of a hack to avoid having to turn off force_progressive by
	 * hand: a tall scan-masked draw punches a hole in the progressive
	 * assumption. */
	if (tall_scanmsk)
		st->has_complex_scanmsk_timeout = 4;

	/* Everything in the per-primitive record that a state change decides;
	 * the box and topology bits are the primitive's own, filled in at the
	 * kick. */
	pgs_prim_attribute_base(&regs, st->prim_template.tex, st->prim_template.tex2, st->prim_template.state,
	                        &st->prim_attr_base);
}

static int pgs_gs_draw_is_degenerate(pgs_gs *gs)
{
	const ContextState *ctx;
	if (!pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_DEGENERATE_BIT))
		return gs->state_tracker.degenerate_draw;
	ctx = pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT);
	gs->state_tracker.degenerate_draw = pgs_draw_is_degenerate(gs->registers.prim.bits, ctx->scissor.bits,
	                                                           ctx->test.bits, ctx->frame.bits, ctx->zbuf.bits,
	                                                           ctx->alpha.bits) != 0;
	return gs->state_tracker.degenerate_draw;
}

static void pgs_gs_update_color_feedback_state(pgs_gs *gs)
{
	pgs_gs_render_pass *rpass = &gs->render_pass;
	const ContextState *ctx;
	const pgs_gs_instance *inst;
	pgs_feedback_input in;
	pgs_feedback_result out;

	if (!pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_FEEDBACK_BIT))
	{
		/* In feedback the state is checked every draw: the frame buffer
		 * likely flushes every draw then anyway. */
		if (rpass->is_color_feedback || rpass->is_depth_feedback)
			gs->state_tracker.dirty_flags |= PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT;
		return;
	}

	/* (pgs_feedback.c) */
	ctx = pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT);
	inst = &rpass->instances[rpass->current_instance];
	in.prim = gs->registers.prim.bits;
	in.tex0 = ctx->tex0.bits;
	in.tex1 = ctx->tex1.bits;
	in.clamp = ctx->clamp.bits;
	in.frame = ctx->frame.bits;
	in.zbuf = ctx->zbuf.bits;
	in.texture_base = (uint32_t)rr5_render_texture_base(ctx->tex0.bits, gs->field_display_width);
	in.pass_frame = inst->frame.bits;
	in.pass_zbuf = inst->zbuf.bits;
	in.pass_z_write = inst->z_write;
	in.pass_z_sensitive = inst->z_sensitive;
	in.z_sensitive = pgs_state_is_z_sensitive(ctx->test.bits, ctx->zbuf.bits);
	in.disable_mipmaps = gs->hacks.disable_mipmaps;
	in.vram_size = gs->vram_size;

	pgs_feedback_check(&in, &out, &rpass->potential_feedback);
	rpass->is_color_feedback = out.color != 0;
	rpass->is_depth_feedback = out.depth != 0;
	rpass->is_awkward_color_feedback = out.awkward != 0;
	rpass->is_potential_feedback = out.potential != 0;
	rpass->is_potential_channel_shuffle = out.potential_channel_shuffle != 0;
	if (out.recheck_every_draw)
		gs->state_tracker.dirty_flags |= PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_TEX_BIT;
}

/* --- the field display's depth (patch_manager/ridge_racer_v) ------------------------ */

/* Offscreen effects read the same Z image at its native pitch and raster.
 * Their original Z24 view shares the high-byte texture atlas, so the GPU
 * copy keeps that byte. Main geometry keeps the expanded backing. */
void pgs_gs_restore_rr5_wrapped_depth(pgs_gs *gs)
{
	pgs_page_rect destination;
	if (!gs->field_depth_spilled)
		return;
	memset(&destination, 0, sizeof(destination));
	destination.page_width = 28;
	destination.page_height = 1;
	destination.block_mask = destination.write_mask = UINT32_MAX;
	pgs_page_tracker_mark_transfer_write(&gs->tracker, &destination);
	pgs_page_tracker_invalidate_texture_cache(&gs->tracker, gs->render_pass.clut_instance);
	pgs_renderer_copy_rr5_wrapped_depth(&gs->renderer, 0);
	gs->field_depth_spilled = 0;
	gs->field_mirror_epoch[0] = UINT64_MAX;
}

void pgs_gs_prepare_rr5_native_depth(pgs_gs *gs, unsigned force)
{
	const ContextState *guest = &gs->registers.ctx[gs->registers.prim.desc.CTXT];
	pgs_page_rect source, destination;
	if ((!force && (rr5_render_main(guest->frame.bits) || rr5_render_depth_target(guest->frame.bits) ||
	                ((unsigned)guest->zbuf.bits & 511u) != 140)) ||
	    gs->field_native_depth_epoch == gs->field_depth_epoch)
		return;
	memset(&source, 0, sizeof(source));
	memset(&destination, 0, sizeof(destination));
	source.base_page = 512u + 2u * rr5_render_pages(gs->field_display_width);
	source.page_width = rr5_render_pages(gs->field_display_width);
	source.page_height = 1;
	source.block_mask = source.write_mask = UINT32_MAX;
	destination.base_page = 140;
	destination.page_width = 70;
	destination.page_height = 1;
	destination.block_mask = UINT32_MAX;
	destination.write_mask = 0x00ffffffu;
	(void)pgs_page_tracker_mark_transfer_copy(&gs->tracker, &destination, &source);
	pgs_page_tracker_invalidate_texture_cache(&gs->tracker, gs->render_pass.clut_instance);
	pgs_renderer_materialize_rr5_native_view(&gs->renderer, source.base_page, 140, gs->field_display_width,
	                                         gs->field_display_mode);
	gs->field_native_depth_epoch = gs->field_depth_epoch;
}

/* --- the primitives ------------------------------------------------------------------- */

/* (one copy of the append per shape: a point, a line, a triangle, a sprite) */
#define PGS_KICK_APPEND pgs_gs_append_point
#define PGS_KICK_QUAD 1
#define PGS_KICK_VERTICES 1
#include "pgs_gs_kick.inc"

#define PGS_KICK_APPEND pgs_gs_append_line
#define PGS_KICK_QUAD 0
#define PGS_KICK_VERTICES 2
#include "pgs_gs_kick.inc"

#define PGS_KICK_APPEND pgs_gs_append_triangle
#define PGS_KICK_QUAD 0
#define PGS_KICK_VERTICES 3
#include "pgs_gs_kick.inc"

#define PGS_KICK_APPEND pgs_gs_append_sprite
#define PGS_KICK_QUAD 1
#define PGS_KICK_VERTICES 2
#include "pgs_gs_kick.inc"

void pgs_gs_post_draw_kick_handler(pgs_gs *gs)
{
	const pgs_gs_render_pass *rpass = &gs->render_pass;
	/* too much buffered up: flushed now */
	if (rpass->pending_palette_updates >= (PGS_CLUT_INSTANCES - 1) ||
	    rpass->primitive_count >= PGS_MAX_PRIMITIVES_PER_FLUSH ||
	    rpass->num_textures >= pgs_renderer_max_textures(&gs->renderer) ||
	    rpass->num_state_vectors >= PGS_MAX_STATE_VECTORS)
	{
		pgs_gs_flush_pending_transfer(gs, 1);
		pgs_page_tracker_flush_render_pass(&gs->tracker, PGS_FLUSH_REASON_OVERFLOW);
	}
	pgs_page_tracker_flush_if_memory_pressure(&gs->tracker);
}

/* A kick of @num_vertices, the queue kept after it whether it drew or
 * not: a list's emptied, a fan's origin kept, a strip's shifted at the
 * next vertex. */
#define PGS_GS_KICK(name, append, list, fan, num_vertices) \
	void pgs_gs_drawing_kick_##name(pgs_gs *gs, int adc) \
	{ \
		if (gs->vertex_queue.count < (num_vertices)) \
			return; \
		if (!adc && !pgs_gs_draw_is_degenerate(gs)) \
			append(gs, NULL, NULL); \
		if (fan) \
		{ \
			/* The fan origin is the oldest entry and survives: the head \
			 * stays put and the middle vertex is overwritten. */ \
			gs->vertex_queue.pos[PGS_GS_VQ_SLOT(gs, 1)] = gs->vertex_queue.pos[PGS_GS_VQ_SLOT(gs, 2)]; \
			gs->vertex_queue.attr[PGS_GS_VQ_SLOT(gs, 1)] = gs->vertex_queue.attr[PGS_GS_VQ_SLOT(gs, 2)]; \
			gs->vertex_queue.count = 2; \
		} \
		else if (list) \
			gs->vertex_queue.count = 0; \
	}

PGS_GS_KICK(point, pgs_gs_append_point, 1, 0, 1)
PGS_GS_KICK(line_list, pgs_gs_append_line, 1, 0, 2)
PGS_GS_KICK(line_strip, pgs_gs_append_line, 0, 0, 2)
PGS_GS_KICK(triangle_list, pgs_gs_append_triangle, 1, 0, 3)
PGS_GS_KICK(triangle_strip, pgs_gs_append_triangle, 0, 0, 3)
PGS_GS_KICK(triangle_fan, pgs_gs_append_triangle, 0, 1, 3)
PGS_GS_KICK(sprite, pgs_gs_append_sprite, 1, 0, 2)

/* --- for a frontend's temporal upscaler (pgs_upscaler.h) ------------------------ */

/* A vertex of the queue as pgs_upscaler.h takes them */
static void pgs_gs_upscaler_vertex(pgs_gs *gs, unsigned index, float width, float height,
	pgs_upscaler_vertex *v)
{
	const unsigned slot = PGS_GS_VQ_SLOT(gs, index);
	const VertexPosition *pos = &gs->vertex_queue.pos[slot];
	const VertexAttribute *attr = &gs->vertex_queue.attr[slot];
	VertexPosition derived;
	VertexAttribute derived_attr;
	if (gs->field_display_width)
	{
		derived = *pos;
		derived_attr = *attr;
		pgs_gs_finish_field_vertex(gs, &derived, &derived_attr);
		pos = &derived;
		attr = &derived_attr;
	}
	v->x = pos->pos.x;
	v->y = pos->pos.y;
	v->z = pos->z;
	v->q = 1.0f;
	v->u = v->v = 0.0f;
	if (!gs->registers.prim.desc.TME)
		return;
	if (gs->registers.prim.desc.FST)
	{
		v->u = (float)attr->uv.x * (1.0f / 16.0f);
		v->v = (float)attr->uv.y * (1.0f / 16.0f);
	}
	else
	{
		const float w = attr->q != 0.0f ? 1.0f / attr->q : 0.0f;
		v->u = attr->st.x * w * width;
		v->v = attr->st.y * w * height;
		v->q = attr->q;
	}
}

/* The handler in front of a primitive's own while there is an upscaler:
 * tells it of the primitive, and moves the queued vertices by the jitter
 * it gives for as long as the primitive is drawn (a strip's next ones
 * may go to another buffer). */
void pgs_gs_drawing_kick_upscaler(pgs_gs *gs, int adc)
{
	static const uint8_t vertices[8] = { 1, 2, 2, 3, 3, 3, 2, 0 };
	const unsigned prim = (unsigned)gs->registers.prim.desc.PRIM;
	const unsigned count = gs->vertex_queue.count, needed = vertices[prim & 7u];
	int32_t jitter[2] = { 0, 0 };
	unsigned i;

	if (!adc && needed >= 2 && count >= needed && !pgs_gs_draw_is_degenerate(gs))
	{
		const ContextState *ctx = pgs_gs_rendering_context(gs, gs->registers.prim.desc.CTXT);
		const float width = (float)(1u << (unsigned)ctx->tex0.desc.TW), height = (float)(1u << (unsigned)ctx->tex0.desc.TH);
		pgs_upscaler_state state;
		pgs_upscaler_vertex v[3];
		state.frame = ctx->frame.bits;
		state.zbuf = ctx->zbuf.bits;
		state.test = ctx->test.bits;
		state.alpha = ctx->alpha.bits;
		state.tex0 = ctx->tex0.bits;
		state.scissor = ctx->scissor.bits;
		state.prim = (uint32_t)gs->registers.prim.bits;
		for (i = 0; i < needed; i++)
			pgs_gs_upscaler_vertex(gs, count - needed + i, width, height, &v[i]);
		pgs_upscaler_draw(gs->upscaler, &state, v,
		                  prim == PGS_PRIMTYPE_SPRITE ? PGS_UPSCALER_SPRITE :
		                  needed == 3 ? PGS_UPSCALER_TRIANGLE : PGS_UPSCALER_LINE, jitter);
	}

	/* Applying jitter before field expansion would scale it twice. */
	if (gs->field_display_width)
	{
		gs->field_jitter[0] = jitter[0];
		gs->field_jitter[1] = jitter[1];
		gs->upscaler_draw_handler(gs, adc);
		gs->field_jitter[0] = gs->field_jitter[1] = 0;
		return;
	}
	if (!(jitter[0] | jitter[1]))
	{
		gs->upscaler_draw_handler(gs, adc);
		return;
	}
	for (i = 0; i < PGS_GS_VERTEX_QUEUE; i++)
	{
		gs->vertex_queue.pos[i].pos.x += jitter[0];
		gs->vertex_queue.pos[i].pos.y += jitter[1];
	}
	gs->upscaler_draw_handler(gs, adc);
	for (i = 0; i < PGS_GS_VERTEX_QUEUE; i++)
	{
		gs->vertex_queue.pos[i].pos.x -= jitter[0];
		gs->vertex_queue.pos[i].pos.y -= jitter[1];
	}
}

void pgs_gs_set_upscaler(pgs_gs *gs, pgs_upscaler *upscaler, int lod_bias)
{
	unsigned path;
	if (gs->upscaler_lod_bias != lod_bias)
	{
		gs->upscaler_lod_bias = lod_bias;
		gs->state_tracker.dirty_flags |= PGS_DIRTY_PRIM_TEMPLATE_BIT;
	}
	if (gs->upscaler == upscaler)
		return;
	gs->upscaler = upscaler;
	pgs_gs_update_draw_handler(gs);
	/* (a tag may be half way) */
	for (path = 0; path < 4; path++)
		pgs_gs_update_optimized_gif_handler(gs, path);
}

void pgs_gs_drawing_kick_invalid(pgs_gs *gs, int adc)
{
	/* the queue flushed, nothing else */
	(void)adc;
	gs->vertex_queue.count = 0;
}

void pgs_gs_drawing_kick(pgs_gs *gs, int adc)
{
	gs->draw_handler(gs, adc);
	pgs_gs_post_draw_kick_handler(gs);
}

void pgs_gs_update_draw_handler(pgs_gs *gs)
{
	switch (gs->registers.prim.desc.PRIM)
	{
	case PGS_PRIMTYPE_POINT:
		gs->draw_handler = pgs_gs_drawing_kick_point;
		break;
	case PGS_PRIMTYPE_LINE_LIST:
		gs->draw_handler = pgs_gs_drawing_kick_line_list;
		break;
	case PGS_PRIMTYPE_LINE_STRIP:
		gs->draw_handler = pgs_gs_drawing_kick_line_strip;
		break;
	case PGS_PRIMTYPE_TRIANGLE_LIST:
		gs->draw_handler = pgs_gs_drawing_kick_triangle_list;
		break;
	case PGS_PRIMTYPE_TRIANGLE_STRIP:
		gs->draw_handler = pgs_gs_drawing_kick_triangle_strip;
		break;
	case PGS_PRIMTYPE_TRIANGLE_FAN:
		gs->draw_handler = pgs_gs_drawing_kick_triangle_fan;
		break;
	case PGS_PRIMTYPE_SPRITE:
		gs->draw_handler = pgs_gs_drawing_kick_sprite;
		break;
	default:
		gs->draw_handler = pgs_gs_drawing_kick_invalid;
		break;
	}
	if (gs->upscaler)
	{
		gs->upscaler_draw_handler = gs->draw_handler;
		gs->draw_handler = pgs_gs_drawing_kick_upscaler;
	}
}
