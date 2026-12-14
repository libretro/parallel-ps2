/* The vertex kick handlers, built once per multi-ISA tier: XYZ2/XYZF2
 * written as a register or packed, one handler for each primitive, auto
 * flush and index order, with the vertex kick and the auto-flush overlap
 * checks they inline. Moved here from GSState.c unchanged; GSState.c
 * installs the CPU's tier's set at reset (gs_state_set_prim_handlers). */

#include "common/Pcsx2Defs.h"
#include <memalign.h>

#include "GSStateKick.h"
#include "GSUtil.h"
#include "GSEntry.h"
#include "../../patch_manager/ridge_racer_v/gsdx_view.h"
#include "Renderers/Common/GSDeviceBase.h"

/* To briefly explain what's going on here, what we are checking for is
 * draws over a texture when the source and destination are themselves.
 * Because one page of the texture gets buffered in the Texture Cache (the
 * PS2's one) if any of those pixels are overwritten, you still read the
 * old data. So we need to calculate if a page boundary is being crossed
 * for the format it is in and if the same part of the texture being
 * written and read inside the draw. */
GSS_INLINE void gss_handle_auto_flush_body(struct gs_state* s, u32 prim, bool index_swap)
{
	int n = 1;
	u32 buff[3];
	const u32 head = s->m_vertex.head;
	const u32 tail = s->m_vertex.tail;
	bool pixel;
	int tex_coord[2];
	int tex_rect[4];
	const gs_psm_attr* tex_psm;
	const gs_psm_attr* frame_psm;
	bool swap_index;
	const union gs_vertex* v;
	int clamp_minu, clamp_maxu, clamp_minv, clamp_maxv;
	int tex_page_mask_x, tex_page_mask_y;
	int i;

	if (!gss_is_auto_flush_draw(s))
		return;

	switch (prim)
	{
		case GS_POINTLIST:
			buff[0] = tail - 1;
			n = 1;
			break;
		case GS_LINELIST:
		case GS_LINESTRIP:
		case GS_SPRITE:
			buff[0] = tail - 1;
			n = 2;
			break;
		case GS_TRIANGLELIST:
		case GS_TRIANGLESTRIP:
			buff[0] = tail - 2;
			buff[1] = tail - 1;
			n = 3;
			break;
		case GS_TRIANGLEFAN:
			buff[0] = head;
			buff[1] = tail - 1;
			n = 3;
			break;
		case GS_INVALID:
		default:
			break;
	}

	{
		const gs_draw_query q = gs_state_draw_query(s);
		pixel = s->m_pixel_feedback_ok && gs_draw_is_pixel_feedback_prim(&q, &s->m_v, prim, buff, n);
	}
	if (s->m_index.tail == 0)
	{
		s->m_af_pixel_batch = pixel;
		return;
	}
	if (!pixel)
	{
		/* Overlaps let through earlier are drawn in place, which this one
		 * cannot be: they go first. */
		if (s->m_af_skipped)
		{
			gs_state_flush(s, GS_FLUSH_AUTOFLUSH);
			s->m_af_pixel_batch = false;
			return;
		}
		s->m_af_pixel_batch = false;
	}

	/* Kind of a cheat, making the assumption that 2 consecutive fan/strip
	 * triangles won't overlap each other (*should* be safe) */
	if ((s->m_index.tail & 1) && (prim == GS_TRIANGLESTRIP || prim == GS_TRIANGLEFAN) && !s->m_texflush_flag)
		return;

	/* Prepare the currently processed vertex. */
	gss_tex_coord(s, &s->m_v, false, &tex_coord[0], &tex_coord[1]);

	tex_rect[0] = tex_rect[2] = tex_coord[0];
	tex_rect[1] = tex_rect[3] = tex_coord[1];

	tex_psm   = GSS_PSM(s->m_context->TEX0.PSM);
	frame_psm = GSS_PSM(s->m_context->FRAME.PSM);
	/* Get the rest of the rect. */
	for (i = 0; i < (n - 1); i++)
	{
		gss_tex_coord(s, &s->m_vertex.buff[buff[i]], true, &tex_coord[0], &tex_coord[1]);

		tex_rect[0] = (int)pcsx2_min_f((float)tex_rect[0], (float)tex_coord[0]);
		tex_rect[2] = (int)pcsx2_max_f((float)tex_rect[2], (float)tex_coord[0]);
		tex_rect[1] = (int)pcsx2_min_f((float)tex_rect[1], (float)tex_coord[1]);
		tex_rect[3] = (int)pcsx2_max_f((float)tex_rect[3], (float)tex_coord[1]);
	}

	/* If the draw was 1 line thick, make it larger as rects are exclusive
	 * of ends. */
	gss_widen_thin(tex_rect);

	swap_index = index_swap && gs_util_get_prim_class(s->m_prev_env.PRIM.PRIM) != GS_SPRITE_CLASS;
	/* Get the last texture position from the last draw. */
	v = &s->m_vertex.buff[s->m_index.buff[s->m_index.tail - (swap_index ? n : 1)]];

	gss_tex_coord(s, v, true, &tex_coord[0], &tex_coord[1]);

	clamp_minu = s->m_context->CLAMP.MINU;
	clamp_maxu = s->m_context->CLAMP.MAXU;
	clamp_minv = s->m_context->CLAMP.MINV;
	clamp_maxv = s->m_context->CLAMP.MAXV;

	switch (s->m_context->CLAMP.WMS)
	{
		case CLAMP_REGION_CLAMP:
			tex_rect[0]  = (int)pcsx2_max_f((float)tex_rect[0], (float)clamp_minu);
			tex_rect[2]  = (int)pcsx2_max_f((float)tex_rect[2], (float)clamp_minu);
			tex_coord[0] = (int)pcsx2_max_f((float)tex_coord[0], (float)clamp_minu);
			tex_rect[0]  = (int)pcsx2_min_f((float)tex_rect[0], (float)clamp_maxu);
			tex_rect[2]  = (int)pcsx2_min_f((float)tex_rect[2], (float)clamp_maxu);
			tex_coord[0] = (int)pcsx2_min_f((float)tex_coord[0], (float)clamp_maxu);
			break;

		case CLAMP_REGION_REPEAT:
			tex_rect[0]  = (int)pcsx2_max_f((float)tex_rect[0], (float)clamp_maxu);
			tex_rect[2]  = (int)pcsx2_max_f((float)tex_rect[2], (float)clamp_maxu);
			tex_coord[0] = (int)pcsx2_max_f((float)tex_coord[0], (float)clamp_maxu);
			tex_rect[0]  = (int)pcsx2_min_f((float)tex_rect[0], (float)(clamp_maxu | clamp_minu));
			tex_rect[2]  = (int)pcsx2_min_f((float)tex_rect[2], (float)(clamp_maxu | clamp_minu));
			tex_coord[0] = (int)pcsx2_min_f((float)tex_coord[0], (float)(clamp_maxu | clamp_minu));
			break;
		default:
			break;
	}

	switch (s->m_context->CLAMP.WMT)
	{
		case CLAMP_REGION_CLAMP:
			tex_rect[1]  = (int)pcsx2_max_f((float)tex_rect[1], (float)clamp_minv);
			tex_rect[3]  = (int)pcsx2_max_f((float)tex_rect[3], (float)clamp_minv);
			tex_coord[1] = (int)pcsx2_max_f((float)tex_coord[1], (float)clamp_minv);
			tex_rect[1]  = (int)pcsx2_min_f((float)tex_rect[1], (float)clamp_maxv);
			tex_rect[3]  = (int)pcsx2_min_f((float)tex_rect[3], (float)clamp_maxv);
			tex_coord[1] = (int)pcsx2_min_f((float)tex_coord[1], (float)clamp_maxv);
			break;
		case CLAMP_REGION_REPEAT:
			tex_rect[1]  = (int)pcsx2_max_f((float)tex_rect[1], (float)clamp_maxv);
			tex_rect[3]  = (int)pcsx2_max_f((float)tex_rect[3], (float)clamp_maxv);
			tex_coord[1] = (int)pcsx2_max_f((float)tex_coord[1], (float)clamp_maxv);
			tex_rect[1]  = (int)pcsx2_min_f((float)tex_rect[1], (float)(clamp_maxv | clamp_minv));
			tex_rect[3]  = (int)pcsx2_min_f((float)tex_rect[3], (float)(clamp_maxv | clamp_minv));
			tex_coord[1] = (int)pcsx2_min_f((float)tex_coord[1], (float)(clamp_maxv | clamp_minv));
			break;
		default:
			break;
	}

	/* Nothing being drawn intersect with the new texture, so no point in
	 * checking further. What the segments before this one drew, this one
	 * reads after. */
	{
		union gs_v4i_view seg;
		seg.v = s->m_af_seg_draw;
		if (tex_psm->depth == frame_psm->depth && !gss_rects_meet(tex_rect, seg.i32))
			return;
	}
	if (s->m_texflush_flag)
	{
		gss_auto_flush_overlap(s, pixel);
		return;
	}

	tex_page_mask_x = ~(tex_psm->pgs.x - 1);
	tex_page_mask_y = ~(tex_psm->pgs.y - 1);

	/* Crossed page since last draw end */
	if ((tex_coord[0] & tex_page_mask_x) != (tex_rect[0] & tex_page_mask_x)
		|| (tex_coord[1] & tex_page_mask_y) != (tex_rect[1] & tex_page_mask_y))
	{
		/* Make sure the format matches, otherwise the coordinates aren't
		 * gonna match, so the draws won't intersect. */
		if (tex_psm->bpp == frame_psm->bpp && (s->m_context->FRAME.FBW == s->m_context->TEX0.TBW))
		{
			const int offset_x = s->m_context->XYOFFSET.OFX;
			const int offset_y = s->m_context->XYOFFSET.OFY;
			union gs_v4i_view scissor;
			int old_draw_rect[4];
			int current_draw_end = s->m_index.tail;
			const int seg_begin = s->m_af_seg_count ? (int)s->m_af_seg_start[s->m_af_seg_count - 1] : 0;

			scissor.v = ((const gs_drawing_context*)s->m_context)->scissor.in;
			old_draw_rect[0] = old_draw_rect[1] = old_draw_rect[2] = old_draw_rect[3] = 0;

			while (current_draw_end >= seg_begin + n)
			{
				int met;
				union gs_v4i_view clipped;

				for (i = current_draw_end - 1; i >= current_draw_end - n; i--)
				{
					const union gs_vertex* pv = &s->m_vertex.buff[s->m_index.buff[i]];

					if (prim == GS_SPRITE && (i & 1))
					{
						tex_coord[0] = (((int)pv->f.XYZ.X - offset_x) >> 4) - 1;
						tex_coord[1] = (((int)pv->f.XYZ.Y - offset_y) >> 4) - 1;
					}
					else
					{
						tex_coord[0] = ((int)pv->f.XYZ.X - offset_x) >> 4;
						tex_coord[1] = ((int)pv->f.XYZ.Y - offset_y) >> 4;
					}

					if (tex_psm->depth != frame_psm->depth)
					{
						tex_coord[0] ^= (frame_psm->pgs.x / 2);
						tex_coord[1] ^= (frame_psm->pgs.y / 2);
					}

					if (prim == GS_SPRITE && (i & 1))
					{
						tex_coord[0] += 1;
						tex_coord[1] += 1;
					}

					if (i == (current_draw_end - 1))
					{
						old_draw_rect[0] = old_draw_rect[2] = tex_coord[0];
						old_draw_rect[1] = old_draw_rect[3] = tex_coord[1];
					}
					else
					{
						old_draw_rect[0] = (int)pcsx2_min_f((float)old_draw_rect[0], (float)tex_coord[0]);
						old_draw_rect[2] = (int)pcsx2_max_f((float)old_draw_rect[2], (float)tex_coord[0]);
						old_draw_rect[1] = (int)pcsx2_min_f((float)old_draw_rect[1], (float)tex_coord[1]);
						old_draw_rect[3] = (int)pcsx2_max_f((float)old_draw_rect[3], (float)tex_coord[1]);
					}
				}

				gss_widen_thin(old_draw_rect);

				clipped.v = gs_v4i_rintersect(gs_v4i_loadu(tex_rect), gs_v4i_loadu(old_draw_rect));
				met = gss_rects_meet(clipped.i32, scissor.i32);
				if (met)
				{
					gss_auto_flush_overlap(s, pixel);
					return;
				}

				current_draw_end -= n;
			}
		}
		else /* Storage of the TEX and FRAME/Z is different, so uhh, just fall back to flushing each page. It's slower, sorry. */
		{
			const int frame_width = (s->m_context->FRAME.FBW * 64) / frame_psm->pgs.x;
			const int tex_width   = (s->m_context->TEX0.TBW * 64) / tex_psm->pgs.x;
			if ((frame_width == tex_width) || ((tex_rect[3] / tex_psm->pgs.y) <= 1 && frame_width >= tex_width))
			{
				const int frame_page_mask_x = ~(frame_psm->pgs.x - 1);
				const int frame_page_mask_y = ~(frame_psm->pgs.y - 1);
				union gs_v4i_view area_out;
				int tp[4];
				int ap[4];

				/* round up to the next page as we will be comparing by
				 * page; we know we've changed page, so let's set the
				 * dimension to cover the page they're in (for different
				 * pixel orders) */
				tp[0] = (tex_rect[0] & tex_page_mask_x) / tex_psm->pgs.x;
				tp[1] = (tex_rect[1] & tex_page_mask_y) / tex_psm->pgs.y;
				tp[2] = ((tex_rect[2] + tex_page_mask_x) & tex_page_mask_x) / tex_psm->pgs.x;
				tp[3] = ((tex_rect[3] + tex_page_mask_y) & tex_page_mask_y) / tex_psm->pgs.y;

				area_out.v = s->m_af_seg_draw;
				ap[0] = (area_out.i32[0] & frame_page_mask_x) / frame_psm->pgs.x;
				ap[1] = (area_out.i32[1] & frame_page_mask_y) / frame_psm->pgs.y;
				ap[2] = ((area_out.i32[2] + frame_page_mask_x) & frame_page_mask_x) / frame_psm->pgs.x;
				ap[3] = ((area_out.i32[3] + frame_page_mask_y) & frame_page_mask_y) / frame_psm->pgs.y;

				if (gss_rects_meet(ap, tp))
					gss_auto_flush_overlap(s, pixel);
			}
			else /* Formats are too different so just flush it. */
				gss_auto_flush_overlap(s, pixel);
		}
	}
}

/* One per primitive and index order: out of line, as the templates were */
#define GSS_HAF(P, SW) \
	static void __noinline gss_handle_auto_flush_##P##_##SW(struct gs_state* s) { gss_handle_auto_flush_body(s, P, SW); }
GSS_HAF(0, 0) GSS_HAF(1, 0) GSS_HAF(2, 0) GSS_HAF(3, 0) GSS_HAF(4, 0) GSS_HAF(5, 0) GSS_HAF(6, 0) GSS_HAF(7, 0)
GSS_HAF(1, 1) GSS_HAF(2, 1) GSS_HAF(3, 1) GSS_HAF(4, 1) GSS_HAF(5, 1)
#undef GSS_HAF

GSS_INLINE void gss_handle_auto_flush(struct gs_state* s, u32 prim, bool index_swap)
{
	switch (prim * 2 + (index_swap ? 1 : 0))
	{
		case 0 * 2 + 0: gss_handle_auto_flush_0_0(s); break;
		case 1 * 2 + 0: gss_handle_auto_flush_1_0(s); break;
		case 2 * 2 + 0: gss_handle_auto_flush_2_0(s); break;
		case 3 * 2 + 0: gss_handle_auto_flush_3_0(s); break;
		case 4 * 2 + 0: gss_handle_auto_flush_4_0(s); break;
		case 5 * 2 + 0: gss_handle_auto_flush_5_0(s); break;
		case 6 * 2 + 0: gss_handle_auto_flush_6_0(s); break;
		case 7 * 2 + 0: gss_handle_auto_flush_7_0(s); break;
		case 1 * 2 + 1: gss_handle_auto_flush_1_1(s); break;
		case 2 * 2 + 1: gss_handle_auto_flush_2_1(s); break;
		case 3 * 2 + 1: gss_handle_auto_flush_3_1(s); break;
		case 4 * 2 + 1: gss_handle_auto_flush_4_1(s); break;
		case 5 * 2 + 1: gss_handle_auto_flush_5_1(s); break;
		default: break;
	}
}

GSS_INLINE void gss_vertex_kick(struct gs_state* s, u32 skip, u32 prim, bool auto_flush, bool index_swap, bool rr5)
{
	const u32 n = gss_num_indices_for_prim(prim);
	u32 head, tail, next, xy_tail, m;
	gs_vec4i new_v1, xy_ofs, xy, pmin, pmax, draw_min, draw_max, cull_min, cull_max, scissor_in;
	u16* RESTRICT buff;
	u32 max_vertices;

	if (prim == GS_INVALID)
	{
		s->m_vertex.tail = s->m_vertex.head;
		return;
	}

	if (auto_flush && skip == 0 && ((s->m_vertex.tail + 1) - s->m_vertex.head) >= n)
		gss_handle_auto_flush(s, prim, index_swap);

	head = s->m_vertex.head;
	tail = s->m_vertex.tail;
	next = s->m_vertex.next;
	xy_tail = s->m_vertex.xy_tail;

	if (GSConfig.UserHacks_Limit24BitDepth != GS_LIMIT24_DISABLED &&
		GSIsHardwareRenderer() && GSS_PSM(s->m_context->ZBUF.PSM)->bpp == 32)
	{
		if (GSConfig.UserHacks_Limit24BitDepth == GS_LIMIT24_PRIORITIZE_UPPER)
			s->m_v.f.XYZ.Z = ((s->m_v.f.XYZ.Z >> 8) & ~0xFF) | (s->m_v.f.XYZ.Z & 0xFF);
		else if (GSConfig.UserHacks_Limit24BitDepth == GS_LIMIT24_PRIORITIZE_LOWER)
			s->m_v.f.XYZ.Z &= 0x00FFFFFF;
	}

	/* callers should write XYZUVF to m_v.m[1] in one piece to have this
	 * load store-forwarded, either by the cpu or the compiler when this
	 * function is inlined */
	new_v1 = s->m_v.m[1];

	gs_vertex_store(&s->m_vertex.buff[tail], &s->m_v);

	/* We maintain the X/Y coordinates for the last 4 vertices, as well as
	 * the head for triangle fans, so we can compute the min/max, and cull
	 * degenerate triangles, which saves draws in some cases. Why 4? Mod 4
	 * is cheaper than Mod 3. These vertices are a full vector containing
	 * <X_Fixed_Point, Y_Fixed_Point, X_Integer, Y_Integer>. We use the
	 * integer coordinates for culling at native resolution, and the fixed
	 * point for all others. The XY offset has to be applied, then we split
	 * it into the fixed/integer portions. */
	xy_ofs = gs_v4i_sub32(gs_v4i_u16to32(GS_V4I_SHUFFLE32(new_v1, 0x00)), s->m_xyof);
	xy = GS_V4I_BLEND32(xy_ofs, GS_V4I_SRA32(xy_ofs, 4), 12);
	s->m_vertex.xy[xy_tail & 3] = xy;

	/* Backup head for triangle fans so we can read it later, otherwise
	 * it'll get lost after the 4th vertex. */
	if (prim == GS_TRIANGLEFAN && tail == head)
		s->m_vertex.xyhead = xy;

	s->m_vertex.tail = ++tail;
	s->m_vertex.xy_tail = ++xy_tail;

	m = tail - head;

	if (m < n)
		return;


	cull_min = s->m_scissor_cull_min;
	cull_max = s->m_scissor_cull_max;
	scissor_in = s->m_context->scissor.in;
	/* The original overlay loop now emits full-height channel destinations.
  * They must survive decoder culling before the backend borrows its view. */
	if (rr5 && rr5_gsdx_full_channel(prim, ((gs_rr5_view*)s->m_derived_draw_view)->full_overlay,
				   s->m_context->TEX0.U64, s->m_context->CLAMP.U64, s->m_context->ALPHA.U64, s->m_context->FRAME.U64))
	{
		GIFRegSCISSOR full;
		int in[4], cull[4], ofs[4];
		gs_vec4i v;
		full.U64 = rr5_render_scissor(s->m_context->SCISSOR.U64, GSConfig.RR5DisplayWidth);
		gs_ctx_scissor(&full, &s->m_context->XYOFFSET, in, cull, ofs);
		v = gs_v4i_loadu(cull);
		cull_min = GS_V4I_SHUFFLE32(v, 0x44);
		cull_max = GS_V4I_SHUFFLE32(v, 0xee);
		scissor_in = gs_v4i_loadu(in);
	}

	/* Skip draws when scissor is out of range (i.e. bottom-right is less
	 * than top-left), since everything will get clipped. */
	skip |= (u32)s->m_scissor_invalid;

	pmin = pmax = gs_v4i_zero();
	if (skip == 0)
	{
		const gs_vec4i v0 = xy; /* reuse register -- same as m_vertex.xy[(xy_tail - 1) & 3] */
		const gs_vec4i v1 = s->m_vertex.xy[(xy_tail - 2) & 3];
		const gs_vec4i v2 = (prim == GS_TRIANGLEFAN) ? s->m_vertex.xyhead : s->m_vertex.xy[(xy_tail - 3) & 3];

		gs_vk_prim_bbox(prim, v0, v1, v2, &pmin, &pmax);
		skip |= gs_vk_cull_skip(prim, pmin, pmax, v0, v1, v2, cull_min, cull_max,
			rr5_gsdx_native_cull(s->m_nativeres, rr5, s->m_context->FRAME.U64));
	}

	if (skip != 0)
	{
		switch (prim)
		{
			case GS_POINTLIST:
			case GS_LINELIST:
			case GS_TRIANGLELIST:
			case GS_SPRITE:
				s->m_vertex.tail = head; /* no need to check or grow the buffer length */
				break;
			case GS_LINESTRIP:
			case GS_TRIANGLESTRIP:
				s->m_vertex.head = head + 1;
				/* fallthrough */
			case GS_TRIANGLEFAN:
				/* (culled all along: only the vertices the next primitive
				 * takes are alive past the indexed ones) */
				if (tail >= gss_max_vertices_for_prim(prim))
					gss_compact_skipped_vertices(s);
				break;
			default:
				break;
		}

		return;
	}

	/* (tail is under the primitive's most vertices here, a flush past it
	 * below) */

	if (s->m_index.tail == 0 && ((s->m_backed_up_ctx != (int)s->m_env.PRIM.CTXT) || s->m_dirty_gs_regs))
	{
		const int ctx = s->m_env.PRIM.CTXT;
		gs_drawing_context* pc = (gs_drawing_context*)&s->m_prev_env.CTXT[ctx];
		const gs_drawing_context* ec = (const gs_drawing_context*)&s->m_env.CTXT[ctx];
		memcpy(&s->m_prev_env, &s->m_env, 88);
		memcpy(pc, ec, 96);
		memcpy(&pc->offset, &ec->offset, sizeof(ec->offset));
		memcpy(&pc->scissor, &ec->scissor, sizeof(ec->scissor));
		s->m_dirty_gs_regs = 0;
		s->m_backed_up_ctx = s->m_env.PRIM.CTXT;
	}

	buff = &s->m_index.buff[s->m_index.tail];

	switch (prim)
	{
		case GS_POINTLIST:
			buff[0] = (u16)(head + 0);
			s->m_vertex.head = head + 1;
			s->m_vertex.next = head + 1;
			s->m_index.tail += 1;
			break;
		case GS_LINELIST:
			buff[0] = (u16)(head + (index_swap ? 1 : 0));
			buff[1] = (u16)(head + (index_swap ? 0 : 1));
			s->m_vertex.head = head + 2;
			s->m_vertex.next = head + 2;
			s->m_index.tail += 2;
			break;
		case GS_LINESTRIP:
			if (next < head)
			{
				s->m_vertex.buff[next + 0] = s->m_vertex.buff[head + 0];
				s->m_vertex.buff[next + 1] = s->m_vertex.buff[head + 1];
				head = next;
				s->m_vertex.tail = next + 2;
			}
			buff[0] = (u16)(head + (index_swap ? 1 : 0));
			buff[1] = (u16)(head + (index_swap ? 0 : 1));
			s->m_vertex.head = head + 1;
			s->m_vertex.next = head + 2;
			s->m_index.tail += 2;
			break;
		case GS_TRIANGLELIST:
			buff[0] = (u16)(head + (index_swap ? 2 : 0));
			buff[1] = (u16)(head + 1);
			buff[2] = (u16)(head + (index_swap ? 0 : 2));
			s->m_vertex.head = head + 3;
			s->m_vertex.next = head + 3;
			s->m_index.tail += 3;
			break;
		case GS_TRIANGLESTRIP:
			if (next < head)
			{
				s->m_vertex.buff[next + 0] = s->m_vertex.buff[head + 0];
				s->m_vertex.buff[next + 1] = s->m_vertex.buff[head + 1];
				s->m_vertex.buff[next + 2] = s->m_vertex.buff[head + 2];
				head = next;
				s->m_vertex.tail = next + 3;
			}
			buff[0] = (u16)(head + (index_swap ? 2 : 0));
			buff[1] = (u16)(head + 1);
			buff[2] = (u16)(head + (index_swap ? 0 : 2));
			s->m_vertex.head = head + 1;
			s->m_vertex.next = head + 3;
			s->m_index.tail += 3;
			break;
		case GS_TRIANGLEFAN:
			/* TODO: remove gaps, next == head && head < tail - 3 || next > head && next < tail - 2 (very rare) */
			buff[0] = (u16)(index_swap ? (tail - 1) : (head + 0));
			buff[1] = (u16)(tail - 2);
			buff[2] = (u16)(index_swap ? (head + 0) : (tail - 1));
			s->m_vertex.next = tail;
			s->m_index.tail += 3;
			break;
		case GS_SPRITE:
			buff[0] = (u16)(head + 0);
			buff[1] = (u16)(head + 1);

			/* Update the first vert's Q for ease of doing Autoflush */
			if (!s->m_env.PRIM.FST)
				s->m_vertex.buff[buff[0]].f.RGBAQ.Q = s->m_vertex.buff[buff[1]].f.RGBAQ.Q;

			s->m_vertex.head = head + 2;
			s->m_vertex.next = head + 2;
			s->m_index.tail += 2;
			break;
		default:
			break;
	}

	/* Update rectangle for the current draw. We can use the re-integer
	 * coordinates from min/max here. */
	draw_min = GS_V4I_SHUFFLE32(pmin, 0xee);
	draw_max = pmax;
	if (s->m_vertex.tail != n)
		s->temp_draw_rect = GS_V4I_BLEND32(gs_v4i_min_i32(s->temp_draw_rect, draw_min),
			gs_v4i_max_i32(s->temp_draw_rect, draw_max), 12);
	else
		s->temp_draw_rect = GS_V4I_BLEND32(draw_min, draw_max, 12);
	s->temp_draw_rect = gs_v4i_rintersect(s->temp_draw_rect, scissor_in);
	if (s->m_af_seg_fresh || s->m_vertex.tail == n)
		s->m_af_seg_draw = gs_v4i_rintersect(GS_V4I_BLEND32(draw_min, draw_max, 12),
			scissor_in);
	else
		s->m_af_seg_draw = gs_v4i_rintersect(GS_V4I_BLEND32(gs_v4i_min_i32(s->m_af_seg_draw, draw_min),
												 gs_v4i_max_i32(s->m_af_seg_draw, draw_max), 12),
			scissor_in);
	s->m_af_seg_fresh = false;

	max_vertices = gss_max_vertices_for_prim(prim);
	if (max_vertices != 0 && s->m_vertex.tail >= max_vertices)
		gs_state_flush(s, GS_FLUSH_VERTEXCOUNT);
}

/* The vertex kick handlers check the draw for change first, when the
 * primitive class or the XY offset moved (adc: a kick-less register,
 * which only does so then) */
GSS_INLINE bool gss_kick_checks_flushes(const struct gs_state* s, bool adc)
{
	return !adc || gs_util_get_prim_class(s->m_prev_env.PRIM.PRIM) != gs_util_get_prim_class(s->m_env.PRIM.PRIM) || (s->m_dirty_gs_regs & (1 << GS_DIRTY_REG_XYOFFSET));
}

GSS_INLINE void gss_packed_xyzf2(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 prim, bool adc,
	bool auto_flush, bool index_swap, bool rr5)
{
	if (gss_kick_checks_flushes(s, adc))
		gss_check_flushes(s);

	s->m_v.m[1] = gs_vk_parse_xyzf2(r, s->m_v.w[6]);

	if (rr5)
		s->m_v.f.FOG = (s->m_v.f.FOG & 255u) | rr5_gsdx_depth_tag(r->U32[2]);
	gss_vertex_kick(s, adc ? 1 : r->XYZF2.ADC, prim, auto_flush, index_swap, rr5);
}

GSS_INLINE void gss_packed_xyz2(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 prim, bool adc,
	bool auto_flush, bool index_swap, bool rr5)
{
	if (gss_kick_checks_flushes(s, adc))
		gss_check_flushes(s);

	s->m_v.m[1] = gs_vk_parse_xyz2(r, &s->m_v.w[6]);

	if (rr5)
		s->m_v.f.FOG &= 255u;
	gss_vertex_kick(s, adc ? 1 : r->XYZ2.ADC, prim, auto_flush, index_swap, rr5);
}

GSS_INLINE void gss_packed_stqrgbaxyzf2(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 size, u32 prim,
	bool auto_flush, bool index_swap, bool rr5)
{
	bool flushes_checked = false;
	const GIFPackedReg* RESTRICT r_end = r + size;

	if (gs_util_get_prim_class(s->m_prev_env.PRIM.PRIM) != gs_util_get_prim_class(s->m_env.PRIM.PRIM)
		|| (s->m_dirty_gs_regs & (1 << GS_DIRTY_REG_XYOFFSET)))
	{
		flushes_checked = true;
		gss_check_flushes(s);
	}

	while (r < r_end)
	{
		bool skip;

		__prefetch_r(r + 6);

		/* TODO: only store the last one */
		gs_vk_parse_stqrgbaxyzf2(r, s->m_v.w[6], s->m_v.m);

		skip = r[2].XYZF2.ADC != 0;
		if (!flushes_checked && !skip)
		{
			flushes_checked = true;
			gss_check_flushes(s);
		}
		if (rr5)
			s->m_v.f.FOG = (s->m_v.f.FOG & 255u) | rr5_gsdx_depth_tag(r[2].U32[2]);
		gss_vertex_kick(s, skip, prim, auto_flush, index_swap, rr5);

		r += 3;
	}

	s->m_q = r[-3].STQ.Q; /* remember the last one, STQ outputs this to the temp Q each time */
}

GSS_INLINE void gss_packed_stqrgbaxyz2(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 size, u32 prim,
	bool auto_flush, bool index_swap, bool rr5)
{
	bool flushes_checked = false;
	const GIFPackedReg* RESTRICT r_end = r + size;

	if (gs_util_get_prim_class(s->m_prev_env.PRIM.PRIM) != gs_util_get_prim_class(s->m_env.PRIM.PRIM)
		|| (s->m_dirty_gs_regs & (1 << GS_DIRTY_REG_XYOFFSET)))
	{
		flushes_checked = true;
		gss_check_flushes(s);
	}

	while (r < r_end)
	{
		bool skip;

		__prefetch_r(r + 6);

		/* TODO: only store the last one */
		gs_vk_parse_stqrgbaxyz2(r, &s->m_v.w[6], s->m_v.m);

		skip = r[2].XYZF2.ADC != 0;
		if (!flushes_checked && !skip)
		{
			flushes_checked = true;
			gss_check_flushes(s);
		}
		if (rr5)
			s->m_v.f.FOG &= 255u;
		gss_vertex_kick(s, skip, prim, auto_flush, index_swap, rr5);

		r += 3;
	}

	s->m_q = r[-3].STQ.Q; /* remember the last one, STQ outputs this to the temp Q each time */
}

GSS_INLINE void gss_reg_xyzf2(struct gs_state* s, const GIFReg* RESTRICT r, u32 prim, bool adc, bool auto_flush,
	bool index_swap, bool rr5)
{
	gs_vec4i xyzf, xyz, uvf;

	if (gss_kick_checks_flushes(s, adc))
		gss_check_flushes(s);

	xyzf = gs_v4i_loadl(&r->XYZF);
	xyz  = gs_v4i_and(xyzf, gs_v4i_upl32v(gs_v4i_ones(), gs_v4i_set32(0x00ffffff)));
	uvf  = gs_v4i_upl32v(gs_v4i_load32((int32_t)s->m_v.w[6]), GS_V4I_SRL(GS_V4I_SRL32(xyzf, 24), 4));

	s->m_v.m[1] = gs_v4i_upl64v(xyz, uvf);

	if (rr5)
		s->m_v.f.FOG &= 255u;
	gss_vertex_kick(s, adc, prim, auto_flush, index_swap, rr5);
}

GSS_INLINE void gss_reg_xyz2(struct gs_state* s, const GIFReg* RESTRICT r, u32 prim, bool adc, bool auto_flush,
	bool index_swap, bool rr5)
{
	if (gss_kick_checks_flushes(s, adc))
		gss_check_flushes(s);

	s->m_v.m[1] = gs_v4i_loadlh(&r->XYZ, &s->m_v.w[6]);

	if (rr5)
		s->m_v.f.FOG &= 255u;
	gss_vertex_kick(s, adc, prim, auto_flush, index_swap, rr5);
}

/* The vertex kicks, one for each primitive, auto flush and index order
 * (the order matters only to lines and triangles) */
#define GSS_KICK(P, AF, SW) \
	static void gss_packed_xyzf2_##P##_0_##AF##_##SW(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyzf2(s, r, P, 0, AF, SW, 0); } \
	static void gss_packed_xyzf2_##P##_1_##AF##_##SW(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyzf2(s, r, P, 1, AF, SW, 0); } \
	static void gss_packed_xyz2_##P##_0_##AF##_##SW(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyz2(s, r, P, 0, AF, SW, 0); } \
	static void gss_packed_xyz2_##P##_1_##AF##_##SW(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyz2(s, r, P, 1, AF, SW, 0); } \
	static void gss_reg_xyzf2_##P##_0_##AF##_##SW(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyzf2(s, r, P, 0, AF, SW, 0); } \
	static void gss_reg_xyzf2_##P##_1_##AF##_##SW(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyzf2(s, r, P, 1, AF, SW, 0); } \
	static void gss_reg_xyz2_##P##_0_##AF##_##SW(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyz2(s, r, P, 0, AF, SW, 0); } \
	static void gss_reg_xyz2_##P##_1_##AF##_##SW(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyz2(s, r, P, 1, AF, SW, 0); } \
	static void gss_packed_stqrgbaxyzf2_##P##_##AF##_##SW(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 size) { gss_packed_stqrgbaxyzf2(s, r, size, P, AF, SW, 0); } \
	static void gss_packed_stqrgbaxyz2_##P##_##AF##_##SW(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 size) { gss_packed_stqrgbaxyz2(s, r, size, P, AF, SW, 0); }

#define GSS_KICK_RR5(P, AF, SW) \
	static void gss_packed_xyzf2_##P##_0_##AF##_##SW##_rr5(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyzf2(s, r, P, 0, AF, SW, 1); } \
	static void gss_packed_xyzf2_##P##_1_##AF##_##SW##_rr5(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyzf2(s, r, P, 1, AF, SW, 1); } \
	static void gss_packed_xyz2_##P##_0_##AF##_##SW##_rr5(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyz2(s, r, P, 0, AF, SW, 1); } \
	static void gss_packed_xyz2_##P##_1_##AF##_##SW##_rr5(struct gs_state* s, const GIFPackedReg* RESTRICT r) { gss_packed_xyz2(s, r, P, 1, AF, SW, 1); } \
	static void gss_reg_xyzf2_##P##_0_##AF##_##SW##_rr5(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyzf2(s, r, P, 0, AF, SW, 1); } \
	static void gss_reg_xyzf2_##P##_1_##AF##_##SW##_rr5(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyzf2(s, r, P, 1, AF, SW, 1); } \
	static void gss_reg_xyz2_##P##_0_##AF##_##SW##_rr5(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyz2(s, r, P, 0, AF, SW, 1); } \
	static void gss_reg_xyz2_##P##_1_##AF##_##SW##_rr5(struct gs_state* s, const GIFReg* RESTRICT r) { gss_reg_xyz2(s, r, P, 1, AF, SW, 1); } \
	static void gss_packed_stqrgbaxyzf2_##P##_##AF##_##SW##_rr5(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 size) { gss_packed_stqrgbaxyzf2(s, r, size, P, AF, SW, 1); } \
	static void gss_packed_stqrgbaxyz2_##P##_##AF##_##SW##_rr5(struct gs_state* s, const GIFPackedReg* RESTRICT r, u32 size) { gss_packed_stqrgbaxyz2(s, r, size, P, AF, SW, 1); }

/* Points, sprites and the invalid primitive take no index order */
#define GSS_KICK_PRIM(P) GSS_KICK(P, 0, 0) GSS_KICK(P, 1, 0)
#define GSS_KICK_PRIM_SW(P) GSS_KICK(P, 0, 0) GSS_KICK(P, 1, 0) GSS_KICK(P, 0, 1) GSS_KICK(P, 1, 1)
GSS_KICK_PRIM(0)    /* GS_POINTLIST */
GSS_KICK_PRIM_SW(1) /* GS_LINELIST */
GSS_KICK_PRIM_SW(2) /* GS_LINESTRIP */
GSS_KICK_PRIM_SW(3) /* GS_TRIANGLELIST */
GSS_KICK_PRIM_SW(4) /* GS_TRIANGLESTRIP */
GSS_KICK_PRIM_SW(5) /* GS_TRIANGLEFAN */
GSS_KICK_PRIM(6)    /* GS_SPRITE */
GSS_KICK_PRIM(7)    /* GS_INVALID */
#undef GSS_KICK_PRIM_SW
#undef GSS_KICK_PRIM
#undef GSS_KICK
#define GSS_KICK_RR5_PRIM(P) GSS_KICK_RR5(P, 0, 0) GSS_KICK_RR5(P, 1, 0)
#define GSS_KICK_RR5_PRIM_SW(P) GSS_KICK_RR5(P, 0, 0) GSS_KICK_RR5(P, 1, 0) GSS_KICK_RR5(P, 0, 1) GSS_KICK_RR5(P, 1, 1)
GSS_KICK_RR5_PRIM(0) /* GS_POINTLIST */
GSS_KICK_RR5_PRIM_SW(1) /* GS_LINELIST */
GSS_KICK_RR5_PRIM_SW(2) /* GS_LINESTRIP */
GSS_KICK_RR5_PRIM_SW(3) /* GS_TRIANGLELIST */
GSS_KICK_RR5_PRIM_SW(4) /* GS_TRIANGLESTRIP */
GSS_KICK_RR5_PRIM_SW(5) /* GS_TRIANGLEFAN */
GSS_KICK_RR5_PRIM(6) /* GS_SPRITE */
GSS_KICK_RR5_PRIM(7) /* GS_INVALID */
#undef GSS_KICK_RR5_PRIM_SW
#undef GSS_KICK_RR5_PRIM
#undef GSS_KICK_RR5

/* Both sets, plain and auto-flush: gs_state_update_vertex_kick picks by
 * whether the draw state can read what it draws */
#define GSS_SET_XYZ(s, P, AF, SW) \
	do { \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][0] = gss_packed_xyzf2_##P##_0_##AF##_##SW; \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][1] = gss_packed_xyzf2_##P##_1_##AF##_##SW; \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][2] = gss_packed_xyz2_##P##_0_##AF##_##SW; \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][3] = gss_packed_xyz2_##P##_1_##AF##_##SW; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][0] = gss_reg_xyzf2_##P##_0_##AF##_##SW; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][1] = gss_reg_xyzf2_##P##_1_##AF##_##SW; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][2] = gss_reg_xyz2_##P##_0_##AF##_##SW; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][3] = gss_reg_xyz2_##P##_1_##AF##_##SW; \
		(s)->m_fpGIFPackedRegHandlerSTQRGBAXYZF2[AF][P] = gss_packed_stqrgbaxyzf2_##P##_##AF##_##SW; \
		(s)->m_fpGIFPackedRegHandlerSTQRGBAXYZ2[AF][P] = gss_packed_stqrgbaxyz2_##P##_##AF##_##SW; \
	} while (0)

#define GSS_SET_XYZ_RR5(s, P, AF, SW) \
	do \
	{ \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][0] = gss_packed_xyzf2_##P##_0_##AF##_##SW##_rr5; \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][1] = gss_packed_xyzf2_##P##_1_##AF##_##SW##_rr5; \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][2] = gss_packed_xyz2_##P##_0_##AF##_##SW##_rr5; \
		(s)->m_fpGIFPackedRegHandlerXYZ[AF][P][3] = gss_packed_xyz2_##P##_1_##AF##_##SW##_rr5; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][0] = gss_reg_xyzf2_##P##_0_##AF##_##SW##_rr5; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][1] = gss_reg_xyzf2_##P##_1_##AF##_##SW##_rr5; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][2] = gss_reg_xyz2_##P##_0_##AF##_##SW##_rr5; \
		(s)->m_fpGIFRegHandlerXYZ[AF][P][3] = gss_reg_xyz2_##P##_1_##AF##_##SW##_rr5; \
		(s)->m_fpGIFPackedRegHandlerSTQRGBAXYZF2[AF][P] = gss_packed_stqrgbaxyzf2_##P##_##AF##_##SW##_rr5; \
		(s)->m_fpGIFPackedRegHandlerSTQRGBAXYZ2[AF][P] = gss_packed_stqrgbaxyz2_##P##_##AF##_##SW##_rr5; \
	} while (0)

/* The packed RGBA register: the low byte of each 32-bit lane. SSSE3's byte
 * shuffle where the tier has it; the SSE2 tier masks and packs twice (the
 * lanes then hold 0..255, which both packs keep as they are), since its
 * byte shuffle is a loop. */
static void gss_packed_rgba(struct gs_state* s, const GIFPackedReg* RESTRICT r)
{
#if defined(GS_VEC_X86) && !defined(GS_VEC_CAN_SSE41) && !defined(__SSSE3__)
	const gs_vec4i bytes = gs_v4i_and(gs_v4i_loadu(r), gs_v4i_set32(0xff));
	const gs_vec4i words = gs_v4i_ps32(bytes, bytes);
	const gs_vec4i v     = gs_v4i_pu16(words, words);
#else
	const gs_vec4i mask = gs_v4i_load32(0x0c080400);
	const gs_vec4i v    = gs_v4i_shuffle8(gs_v4i_loadu(r), mask);
#endif

	s->m_v.w[2] = (u32)gs_v4i_extract32_0(v);
	s->m_v.f.RGBAQ.Q = s->m_q;
}

void MULTI_ISA_NAME(gs_state_set_prim_handlers)(struct gs_state* s, bool index_swap)
{
	s->m_fpGIFPackedRegHandlers[GIF_REG_RGBA] = gss_packed_rgba;
	if (s->m_derived_draw_view)
	{

		GSS_SET_XYZ_RR5(s, 0, 0, 0);
		GSS_SET_XYZ_RR5(s, 6, 0, 0);
		GSS_SET_XYZ_RR5(s, 7, 0, 0);
		GSS_SET_XYZ_RR5(s, 0, 1, 0);
		GSS_SET_XYZ_RR5(s, 6, 1, 0);
		GSS_SET_XYZ_RR5(s, 7, 1, 0);
		if (index_swap)
		{
			GSS_SET_XYZ_RR5(s, 1, 0, 1);
			GSS_SET_XYZ_RR5(s, 2, 0, 1);
			GSS_SET_XYZ_RR5(s, 3, 0, 1);
			GSS_SET_XYZ_RR5(s, 4, 0, 1);
			GSS_SET_XYZ_RR5(s, 5, 0, 1);
			GSS_SET_XYZ_RR5(s, 1, 1, 1);
			GSS_SET_XYZ_RR5(s, 2, 1, 1);
			GSS_SET_XYZ_RR5(s, 3, 1, 1);
			GSS_SET_XYZ_RR5(s, 4, 1, 1);
			GSS_SET_XYZ_RR5(s, 5, 1, 1);
		}
		else
		{
			GSS_SET_XYZ_RR5(s, 1, 0, 0);
			GSS_SET_XYZ_RR5(s, 2, 0, 0);
			GSS_SET_XYZ_RR5(s, 3, 0, 0);
			GSS_SET_XYZ_RR5(s, 4, 0, 0);
			GSS_SET_XYZ_RR5(s, 5, 0, 0);
			GSS_SET_XYZ_RR5(s, 1, 1, 0);
			GSS_SET_XYZ_RR5(s, 2, 1, 0);
			GSS_SET_XYZ_RR5(s, 3, 1, 0);
			GSS_SET_XYZ_RR5(s, 4, 1, 0);
			GSS_SET_XYZ_RR5(s, 5, 1, 0);
		}
		return;
	}

	GSS_SET_XYZ(s, 0, 0, 0);
	GSS_SET_XYZ(s, 6, 0, 0);
	GSS_SET_XYZ(s, 7, 0, 0);
	GSS_SET_XYZ(s, 0, 1, 0);
	GSS_SET_XYZ(s, 6, 1, 0);
	GSS_SET_XYZ(s, 7, 1, 0);
	if (index_swap)
	{
		GSS_SET_XYZ(s, 1, 0, 1); GSS_SET_XYZ(s, 2, 0, 1); GSS_SET_XYZ(s, 3, 0, 1); GSS_SET_XYZ(s, 4, 0, 1); GSS_SET_XYZ(s, 5, 0, 1);
		GSS_SET_XYZ(s, 1, 1, 1); GSS_SET_XYZ(s, 2, 1, 1); GSS_SET_XYZ(s, 3, 1, 1); GSS_SET_XYZ(s, 4, 1, 1); GSS_SET_XYZ(s, 5, 1, 1);
	}
	else
	{
		GSS_SET_XYZ(s, 1, 0, 0); GSS_SET_XYZ(s, 2, 0, 0); GSS_SET_XYZ(s, 3, 0, 0); GSS_SET_XYZ(s, 4, 0, 0); GSS_SET_XYZ(s, 5, 0, 0);
		GSS_SET_XYZ(s, 1, 1, 0); GSS_SET_XYZ(s, 2, 1, 0); GSS_SET_XYZ(s, 3, 1, 0); GSS_SET_XYZ(s, 4, 1, 0); GSS_SET_XYZ(s, 5, 1, 0);
	}
}
