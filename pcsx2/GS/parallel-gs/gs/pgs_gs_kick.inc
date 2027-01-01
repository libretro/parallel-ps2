/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* A primitive appended to the render pass (pgs_gs_draw.c), one copy for
 * each shape: PGS_KICK_APPEND names it, PGS_KICK_QUAD (a sprite or a
 * point) and PGS_KICK_VERTICES (1 to 3) are its shape. MSVC C89. */

static void PGS_KICK_APPEND(pgs_gs *gs, const VertexPosition *derived_pos, const VertexAttribute *derived_attr)
{
	const int quad = PGS_KICK_QUAD;
	const unsigned num_vertices = PGS_KICK_VERTICES;
	PRIMReg *prim = &gs->registers.prim;
	const ContextState *guest = &gs->registers.ctx[prim->desc.CTXT];
	ContextState *ctx;
	pgs_gs_render_pass *rpass = &gs->render_pass;
	VertexAttribute attr[3];
	VertexPosition pos[3];
	uint64_t saved_clamp, saved_tex1;
	unsigned atlas_changed = 0;
	int field_point, field_line, is_line, is_parallelogram_candidate = 0, rp_expands = 0, is_z_sensitive;
	int qualify_shift = 0, qualify_y = 0;
	int32_t snap;
	ivec2 pre_snap_lo, pre_snap_hi;
	ivec4 bb, uv_bb;
	int feedback_mode = PGS_FB_FEEDBACK_NONE;
	pgs_gs_instance *fb_instance;
	PrimitiveAttribute prim_attr;
	uint32_t write_mask, i;
	const uint32_t restore_flags = PGS_DIRTY_TEX_BIT | PGS_DIRTY_PRIM_TEMPLATE_BIT | PGS_DIRTY_FEEDBACK_BIT;

	if (gs->field_display_width)
	{
		if (gs->field_depth_spilled && (rr5_render_depth_target(guest->frame.bits) ||
		    (rr5_render_main(guest->frame.bits) && guest->test.desc.ZTE &&
		     (!guest->zbuf.desc.ZMSK || pgs_test_has_z_test(&guest->test.desc)))))
			pgs_gs_restore_rr5_wrapped_depth(gs);
		pgs_gs_prepare_rr5_native_depth(gs, 0);
	}
	ctx = pgs_gs_rendering_context(gs, prim->desc.CTXT);

	saved_clamp = ctx->clamp.bits;
	saved_tex1 = ctx->tex1.bits;
	field_point = gs->field_display_width && num_vertices == 1 && !prim->desc.TME &&
	              rr5_render_main(guest->frame.bits);

	if (num_vertices == 1)
	{
		pos[0] = gs->vertex_queue.pos[PGS_GS_VQ_SLOT(gs, gs->vertex_queue.count - 1)];
		attr[0] = gs->vertex_queue.attr[PGS_GS_VQ_SLOT(gs, gs->vertex_queue.count - 1)];

		if (field_point)
		{
			pos[0].pos.x &= ~((1 << PGS_SUBPIXEL_BITS) - 1);
			pos[0].pos.y &= ~((1 << PGS_SUBPIXEL_BITS) - 1);
		}
		else
		{
			/* According to TJnotJT: half pixel points round up. The top-left
			 * rules make a primitive which has bottom-right wins rules. */
			pos[0].pos.x -= (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
			pos[0].pos.y -= (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
		}

		pos[1] = pos[0];
		attr[1] = attr[0];
		pos[1].pos.x += 1 << PGS_SUBPIXEL_BITS;
		pos[1].pos.y += 1 << PGS_SUBPIXEL_BITS;
	}
	else if (num_vertices == 2)
	{
		for (i = 0; i < num_vertices; i++)
		{
			pos[i] = gs->vertex_queue.pos[PGS_GS_VQ_SLOT(gs, gs->vertex_queue.count - 1 - i)];
			attr[i] = gs->vertex_queue.attr[PGS_GS_VQ_SLOT(gs, gs->vertex_queue.count - 1 - i)];
		}
	}
	else
	{
		for (i = 0; i < num_vertices; i++)
		{
			pos[i] = gs->vertex_queue.pos[PGS_GS_VQ_SLOT(gs, 2 - i)];
			attr[i] = gs->vertex_queue.attr[PGS_GS_VQ_SLOT(gs, 2 - i)];
		}
	}

	if ((num_vertices == 2 || num_vertices == 3) && derived_pos)
	{
		for (i = 0; i < num_vertices; i++)
		{
			pos[i] = derived_pos[i];
			attr[i] = derived_attr[i];
		}
	}
	else if (num_vertices == 3 && gs->field_display_width && prim->bits == 0x25c &&
	         guest->tex0.bits == UINT64_C(0x2006840621413380) && lrps2_rrv_backdrop_columns() > 6.0f)
	{
		/* Spread over the screen's columns, cut at each column's edges
		 * (pgs_rr5_backdrop.c). */
		pgs_rr5_backdrop backdrop;
		int tile;
		pgs_rr5_backdrop_prepare(pos, attr, lrps2_rrv_backdrop_columns(), lrps2_rrv_backdrop_pal(), &backdrop);
		for (tile = backdrop.first_tile; tile < backdrop.columns && tile <= backdrop.max_phase; tile++)
		{
			VertexPosition piece_pos[PGS_RR5_BACKDROP_TILE_TRIANGLES * 3];
			VertexAttribute piece_attr[PGS_RR5_BACKDROP_TILE_TRIANGLES * 3];
			const unsigned triangles = pgs_rr5_backdrop_tile(&backdrop, tile, piece_pos, piece_attr);
			unsigned t;
			for (t = 0; t < triangles; t++)
				PGS_KICK_APPEND(gs, piece_pos + 3 * t, piece_attr + 3 * t);
		}
		return;
	}

	if (gs->field_display_width && !quad && num_vertices == 2 && !derived_pos && prim->bits == 0x24a &&
	    rr5_render_main(guest->frame.bits) && guest->scissor.bits == UINT64_C(0xdf0000027f0000) &&
	    rr5_render_field_line_alpha(guest->alpha.bits) && attr[0].rgba == attr[1].rgba &&
	    rr5_render_field_line_segment(pos[0].pos.x, pos[0].pos.y, pos[1].pos.x, pos[1].pos.y, attr[0].rgba))
		return;
	if (gs->field_display_width && num_vertices == 2 && !derived_pos && rr5_render_main(guest->frame.bits))
	{
		const int a = pos[0].pos.x < pos[1].pos.x ? 0 : 1;
		const int b = a ^ 1;
		const int span = rr5_render_qualify_piece(guest->tex0.bits, (unsigned)prim->bits, pos[a].pos.x, pos[a].pos.y,
		                                          pos[b].pos.x, pos[b].pos.y, attr[a].uv.x, attr[a].uv.y,
		                                          attr[b].uv.x, attr[b].uv.y);
		if (span)
			qualify_shift = rr5_render_qualify_shift(span, pos[b].pos.x - pos[a].pos.x,
			                                         6.0f / lrps2_rrv_backdrop_columns());
		qualify_y = rr5_render_qualify_panel_offset(span);
	}
	if (gs->field_display_width && quad && num_vertices == 2 && !derived_pos && rr5_render_main(guest->frame.bits))
	{
		rr5_button_shape shape;
		if (rr5_render_button_mask(guest->tex0.bits, guest->tex1.bits, prim->bits, guest->test.bits,
		                           guest->alpha.bits, attr[0].uv.x, attr[0].uv.y, attr[1].uv.x, attr[1].uv.y) &&
		    rr5_render_button_shape(pos[0].pos.x, pos[0].pos.y, pos[1].pos.x, pos[1].pos.y, attr[0].uv.x,
		                            attr[1].uv.x, &shape))
		{
			unsigned row;
			for (row = 0; row <= 2 * shape.ry; row++)
			{
				int xy[4];
				unsigned uv[2];
				VertexPosition band_pos[2];
				VertexAttribute band_attr[2];
				band_pos[0] = band_pos[1] = pos[0];
				band_attr[0] = band_attr[1] = attr[0];
				rr5_render_button_piece(&shape, row, xy, uv);
				band_pos[0].pos.x = xy[0];
				band_pos[0].pos.y = xy[1];
				band_pos[1].pos.x = xy[2];
				band_pos[1].pos.y = xy[3];
				band_attr[0].uv.x = band_attr[1].uv.x = uv[0];
				band_attr[0].uv.y = band_attr[1].uv.y = uv[1];
				PGS_KICK_APPEND(gs, band_pos, band_attr);
				pgs_gs_post_draw_kick_handler(gs);
			}
			return;
		}
	}
	if (gs->field_display_width && quad && num_vertices == 2 && !derived_pos && prim->desc.TME && prim->desc.FST &&
	    rr5_render_main(guest->frame.bits) && rr5_render_indexed((unsigned)ctx->tex0.desc.PSM) &&
	    (ctx->clamp.bits & 3u) <= 1 && ((ctx->clamp.bits >> 2) & 3u) <= 1)
	{
		unsigned x0, x1, y0, y1, vertex;
		uint64_t native_scissor;
		int linear;
		if ((guest->tex1.bits & 0x1e0u) == 0)
		{
			for (vertex = 0; vertex < 2; vertex++)
			{
				attr[vertex].uv.x = rr5_render_sprite_uv_end(pos[vertex ^ 1u].pos.x, pos[vertex].pos.x,
				                                             attr[vertex ^ 1u].uv.x, attr[vertex].uv.x, 1);
				attr[vertex].uv.y = rr5_render_sprite_uv_end(pos[vertex ^ 1u].pos.y, pos[vertex].pos.y,
				                                             attr[vertex ^ 1u].uv.y, attr[vertex].uv.y, 2);
			}
		}
		native_scissor = guest->scissor.bits;
		linear = ctx->tex1.desc.MMAG == PGS_TEX1_LINEAR;
		if (rr5_render_sprite_axis_clipped(pos[0].pos.x, pos[1].pos.x, attr[0].uv.x, attr[1].uv.x,
		                                   1u << (unsigned)ctx->tex0.desc.TW, linear,
		                                   (unsigned)(native_scissor & 2047u),
		                                   (unsigned)((native_scissor >> 16) & 2047u), &x0, &x1) &&
		    rr5_render_sprite_axis_clipped(pos[0].pos.y, pos[1].pos.y, attr[0].uv.y, attr[1].uv.y,
		                                   1u << (unsigned)ctx->tex0.desc.TH, linear,
		                                   (unsigned)((native_scissor >> 32) & 2047u),
		                                   (unsigned)((native_scissor >> 48) & 2047u), &y0, &y1))
		{
			ctx->clamp.bits = rr5_render_sprite_clamp(saved_clamp, x0, x1, y0, y1);
			atlas_changed = 1;
			gs->state_tracker.dirty_flags |= restore_flags;
		}
	}

	if (gs->field_display_width && quad && num_vertices == 2 &&
	    rr5_render_aux_min_filter(guest->tex0.bits, guest->tex1.bits, guest->frame.bits, prim->bits, pos[0].pos.x,
	                              pos[0].pos.y, pos[1].pos.x, pos[1].pos.y, attr[0].uv.x, attr[0].uv.y, attr[1].uv.x,
	                              attr[1].uv.y))
	{
		ctx->tex1.bits |= (uint64_t)1 << 5;
		atlas_changed |= 2;
		gs->state_tracker.dirty_flags |= restore_flags;
	}
	/* Horizontal one-pixel menu bands cover the enlarged raster, rather
	 * than keeping a one-output-pixel line width. */
	field_line = gs->field_display_width && !quad && num_vertices == 2 && !prim->desc.TME && !prim->desc.AA1 &&
	             rr5_render_main(guest->frame.bits) && pos[0].pos.y == pos[1].pos.y && attr[0].rgba == attr[1].rgba &&
	             (pos[0].pos.x < pos[1].pos.x ? pos[0].pos.x : pos[1].pos.x) == 0 &&
	             (pos[0].pos.x > pos[1].pos.x ? pos[0].pos.x : pos[1].pos.x) == 640 * 16;
	if (field_line)
	{
		pos[0].pos.x = 0;
		pos[1].pos.x = 640 * 16;
		pos[1].pos.y += 16;
	}
	/* The queued vertices stay native, as strips may reuse them after
	 * FRAME or TEX0 change: every vertex derived with the primitive's
	 * current state. */
	if (gs->field_display_width)
	{
		const float foreground_scale = rr5_render_silhouette_copy(guest->frame.bits, guest->tex0.bits, prim->bits,
		                                                          guest->test.bits, guest->alpha.bits) ?
		                               6.0f / lrps2_rrv_backdrop_columns() : 1.0f;
		const uint32_t count = (quad || field_point) ? 2 : num_vertices;
		for (i = 0; i < count; i++)
		{
			pos[i].pos.x -= qualify_shift;
			pos[i].pos.y += qualify_y;
			if (foreground_scale != 1.0f)
				pos[i].pos.x = rr5_render_foreground_x(pos[i].pos.x, foreground_scale);
			pgs_gs_finish_field_vertex(gs, &pos[i], &attr[i]);
			pos[i].pos.x += gs->field_jitter[0];
			pos[i].pos.y += gs->field_jitter[1];
		}
	}

	/* (line expansion taken into account, to be safe) */
	is_line = !quad && num_vertices == 2 && !field_line;

	if (pgs_gs_get_and_clear_dirty_flag(gs, PGS_DIRTY_SCISSOR_BIT))
	{
		int can_wrap;
		pgs_scissor_derive(ctx->scissor.bits, (uint32_t)ctx->frame.desc.FBW, &rpass->scissor_lo.x,
		                   &rpass->scissor_hi.x, &rpass->scissor_hi_x_fb, &can_wrap);
		rpass->can_fb_wraparound = can_wrap != 0;
	}

	/* The pixels it covers (pgs_prim_raster.h); lines and AA1 a pixel wider. */
	snap = rpass->field_aware_rendering ? 0 : (1 << (int)(PGS_SUBPIXEL_BITS - gs->sampling_rate_y_log2)) - 1;
	if (!pgs_prim_bb(&pos[0].pos, &pos[1].pos, &pos[2].pos, num_vertices == 3 ? 1 : 0, snap,
	                 is_line || pgs_prim_enables_aa1(&gs->registers.prim.desc), &rpass->scissor_lo.x,
	                 &rpass->scissor_hi.x, &pre_snap_lo.x, &pre_snap_hi.x, &bb.x))
	{
		rr5_render_restore_texture_state(&ctx->clamp.bits, saved_clamp, &ctx->tex1.bits, saved_tex1,
		                                 &gs->state_tracker.dirty_flags, restore_flags, atlas_changed);
		return;
	}

	if (num_vertices == 3)
	{
		/* Two adjacent triangles that look a lot like a sprite fuse into a
		 * quad, which the renderer draws better, skipping the hazard
		 * checks: no false feedback from two triangles forming a quad, and
		 * raster and binning consider one primitive. */
		pgs_prim_order order;
		is_parallelogram_candidate = pgs_triangle_is_parallelogram_candidate(pos, attr, &pre_snap_lo.x,
		                                                                     &pre_snap_hi.x, prim->bits, &order) != 0;

		/* no state changed: the parallelogram matched */
		if (gs->state_tracker.dirty_flags == 0 && is_parallelogram_candidate &&
		    rpass->last_triangle_is_parallelogram_candidate &&
		    pgs_triangles_form_parallelogram(pos, attr, &order, rpass->positions + (rpass->primitive_count - 1) * 3,
		                                     rpass->attributes + (rpass->primitive_count - 1) * 3,
		                                     &rpass->last_triangle_parallelogram_order, prim->bits))
		{
			uint32_t *state = &rpass->prim[rpass->primitive_count - 1].state;
			*state |= (1u << STATE_BIT_PARALLELOGRAM) |
			          (rpass->last_triangle_parallelogram_order.x << STATE_PARALLELOGRAM_PROVOKING_OFFSET);

			rpass->last_triangle_is_parallelogram_candidate = 0;
			rr5_render_restore_texture_state(&ctx->clamp.bits, saved_clamp, &ctx->tex1.bits, saved_tex1,
			                                 &gs->state_tracker.dirty_flags, restore_flags, atlas_changed);
			return;
		}

		rpass->last_triangle_parallelogram_order = order;
	}

	pgs_gs_update_color_feedback_state(gs);
	memset(&uv_bb, 0, sizeof(uv_bb));
	if (rpass->is_color_feedback || rpass->is_depth_feedback)
	{
		/* (some heuristics would like to know) */
		rpass->last_triangle_is_parallelogram_candidate = is_parallelogram_candidate;
		if ((num_vertices == 3 || (quad && num_vertices == 2)) && rpass->is_awkward_color_feedback)
			feedback_mode = PGS_FB_FEEDBACK_BYPASS_HAZARDS;
		else
			feedback_mode = pgs_deduce_color_feedback_mode(pos, attr, ctx->tex0.bits, ctx->tex1.bits,
			                                               ctx->clamp.bits, prim->bits, quad, num_vertices,
			                                               &uv_bb.x, &bb.x);
	}
	else if (rpass->is_potential_feedback || (rpass->is_potential_channel_shuffle && quad))
		pgs_compute_uv_bb(attr, ctx->tex0.bits, ctx->tex1.bits, prim->bits, quad, 0, &uv_bb.x, NULL, NULL);

	rpass->current_primitive_is_channel_shuffle = 0;
	if (quad && rpass->is_potential_channel_shuffle)
	{
		/* Channel shuffles abuse the swizzle of the 16-bit formats: X in
		 * [0, 8) and [8, 16) map to each half of a 32-bit colour word,
		 * copying R/G into B/A or back. Taken as no real feedback, or it is
		 * 20+ passes a shuffle: all pixels in one 8-pixel column, and the
		 * UV box horizontally 8 pixels apart to be safe. */
		if ((bb.x & ~7) == (bb.z & ~7) && (uv_bb.x ^ 8) == bb.x && uv_bb.y == bb.y)
			rpass->current_primitive_is_channel_shuffle = 1;
	}

	/* A partial transfer in flight is flushed: the write happens as soon
	 * as HWREG is written. It may invalidate a texture, so this goes
	 * before the texture's dirty state is checked. */
	if (prim->desc.TME && gs->transfer_state.host_to_local_active &&
	    pgs_gs_transfer_payload_qwords(gs) > gs->transfer_state.last_flushed_qwords)
		pgs_gs_flush_pending_transfer(gs, 1);

	/* Hazards considered with no state change too: a hazard sets the
	 * dirty bits, which checks the state again. */
	pgs_gs_check_frame_buffer_state(gs);

	if (prim->desc.TME && (gs->state_tracker.dirty_flags & PGS_DIRTY_TEX_BIT) == 0)
	{
		/* (TEXFLUSH with the texture state frozen is curious) */
		if (gs->state_tracker.texflush_counter_pending)
		{
			gs->state_tracker.texflush_counter++;
			gs->state_tracker.texflush_counter_pending = 0;
		}

		/* The texture in use still safe to read: checked here only when
		 * not dirty, as resolving the texture index checks it anyway. */
		if (gs->state_tracker.texflush_counter != gs->state_tracker.last_texture_index_valid_at_texflush ||
		    feedback_mode != PGS_FB_FEEDBACK_NONE)
		{
			if (rpass->is_potential_feedback)
				pgs_gs_texture_page_rects_read_region(gs, &uv_bb);
			else
				pgs_gs_texture_page_rects_read_full(gs);

			if ((gs->state_tracker.dirty_flags & PGS_DIRTY_TEX_BIT) == 0)
				gs->state_tracker.last_texture_index_valid_at_texflush = gs->state_tracker.texflush_counter;
		}
	}

	pgs_gs_drawing_kick_update_state(gs, feedback_mode, &uv_bb, &bb);

	fb_instance = &rpass->instances[rpass->current_instance];

	memcpy(&prim_attr, &gs->state_tracker.prim_attr_base, sizeof(prim_attr));
	prim_attr.state = pgs_prim_shape_state(prim_attr.state, quad || field_line || field_point, is_line,
	                                       num_vertices == 1, rpass->current_instance);

	/* A damage region that grows marks hazards: not every page marked
	 * again every draw. */
	is_z_sensitive = pgs_state_is_z_sensitive(ctx->test.bits, ctx->zbuf.bits) != 0;

	/* from no Z pages to at least read-only Z */
	if (!fb_instance->z_sensitive && is_z_sensitive)
	{
		fb_instance->z_sensitive = 1;
		rp_expands = 1;
	}

	/* from read-only Z to read-write Z */
	if (is_z_sensitive && ctx->zbuf.desc.ZMSK == 0 && !fb_instance->z_write)
	{
		fb_instance->z_write = 1;
		/* (Z writes may make a feedback there was not before) */
		gs->state_tracker.dirty_flags |= PGS_DIRTY_FEEDBACK_BIT;
		rp_expands = 1;
	}

	/* a wider colour write mask damages every page again */
	write_mask = ~(uint32_t)ctx->frame.desc.FBMSK;
	if ((write_mask & fb_instance->color_write_mask) != write_mask)
	{
		fb_instance->color_write_mask |= write_mask;
		rp_expands = 1;
	}

	if (rpass->can_fb_wraparound)
	{
		/* Past the frame buffer's width a game's primitives show on the
		 * next page row: moved there in place (pgs_prim_raster.h). */
		int32_t shift_x, shift_y;
		if (!pgs_prim_fb_wrap(&bb.x, rpass->scissor_hi_x_fb,
		                      -(int32_t)((uint32_t)ctx->frame.desc.FBW << fb_instance->fb_page_width_log2),
		                      (int32_t)(1u << fb_instance->fb_page_height_log2), &shift_x, &shift_y))
		{
			rr5_render_restore_texture_state(&ctx->clamp.bits, saved_clamp, &ctx->tex1.bits, saved_tex1,
			                                 &gs->state_tracker.dirty_flags, restore_flags, atlas_changed);
			return;
		}
		if (shift_x | shift_y)
		{
			for (i = 0; i < num_vertices; i++)
			{
				pos[i].pos.x += shift_x * (1 << PGS_SUBPIXEL_BITS);
				pos[i].pos.y += shift_y * (1 << PGS_SUBPIXEL_BITS);
			}
		}
	}

	/* The render pass's box grown; growing damages pages. Fine-grained
	 * frame buffer results are too costly on the CPU. */
	if (pgs_bb_grow(&fb_instance->bb.x, &bb.x))
		rp_expands = 1;

	if (rp_expands)
	{
		/* Conservative, and could make hazards which should not exist,
		 * but games caring is unlikely without solid proof. */
		pgs_page_rect fb_rect = pgs_gs_compute_fb_rect(gs);
		fb_rect.write_mask &= fb_instance->color_write_mask;
		pgs_page_tracker_mark_fb_write(&gs->tracker, &fb_rect);

		if (fb_instance->z_sensitive)
		{
			const pgs_page_rect z_rect = pgs_gs_compute_z_rect(gs);
			if (fb_instance->z_write)
				pgs_page_tracker_mark_fb_write(&gs->tracker, &z_rect);
			else
				pgs_page_tracker_mark_fb_read(&gs->tracker, &z_rect);
		}
	}

	prim_attr.bb.x = (int16_t)bb.x;
	prim_attr.bb.y = (int16_t)bb.y;
	prim_attr.bb.z = (int16_t)bb.z;
	prim_attr.bb.w = (int16_t)bb.w;

	rpass->prim[rpass->primitive_count] = prim_attr;
	memcpy(rpass->positions + 3 * rpass->primitive_count, pos, sizeof(pos));
	memcpy(rpass->attributes + 3 * rpass->primitive_count, attr, sizeof(attr));
	rpass->primitive_count++;
	if (gs->field_display_width)
	{
		if (rr5_render_main(guest->frame.bits))
			gs->field_colour_epoch[((unsigned)guest->frame.bits & 511u) == 70]++;
		if ((rr5_render_main(guest->frame.bits) && (prim_attr.state & (1u << STATE_BIT_Z_WRITE))) ||
		    rr5_render_depth_target(guest->frame.bits))
			gs->field_depth_epoch++;
	}
	/* (committed after the state flush, which may reset the tracking) */
	rpass->last_triangle_is_parallelogram_candidate = is_parallelogram_candidate;
	if (rpass->current_primitive_is_channel_shuffle)
		rpass->instances[rpass->current_instance].has_channel_shuffle = 1;

	/* Explicitly not dirty now: a pass flushed for the texture state may
	 * leave some dirty bits set that are not. */
	gs->state_tracker.dirty_flags = 0;
	rr5_render_restore_texture_state(&ctx->clamp.bits, saved_clamp, &ctx->tex1.bits, saved_tex1,
	                                 &gs->state_tracker.dirty_flags, restore_flags, atlas_changed);
}

#undef PGS_KICK_APPEND
#undef PGS_KICK_QUAD
#undef PGS_KICK_VERTICES
