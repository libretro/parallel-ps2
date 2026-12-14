/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The draw's set up and its clean up (GSRendererHW::VerifyIndices,
 * SetupIA, CanUseTexIsFB, CleanupDraw, ResetStates, RestoreScissor and
 * OffsetDraw, as they were in C++): the indices checked, the primitives
 * made the topology the device draws, whether the texture may be read
 * from the target being drawn, and the draw's state put back after.
 * tests/gshwsetup holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include "common/Align.h"
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSHWShuffle.h"
#include "GSTCSurface.h"
#include "../Common/GSDeviceBase.h"
#include "../../GSDrawQuery.h"
#include "../../GSOffset.h"
#include "../../GSPsm.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"
#include "../../../../patch_manager/ridge_racer_v/gsdx_view.h"

#define HWU_V4F(v) ((const gs_rectf*)(const void*)&(v))
/* the vertex trace's bits, as the C++ unions name them */
#define HWU_EQ_STQ           (0xFu << 20) /* (stq:4) */
#define HWU_FILTER_OPT_LINEAR (1u << 3)

bool gs_hw_verify_indices(const gs_renderer_hw* r)
{
	const struct gs_state* const gs = &r->gs;
	const u16* const index = gs->m_index.buff;
	const u32 tail = gs->m_index.tail;
	u32 i;

	switch (gs->m_vt.m_primclass)
	{
		case GS_SPRITE_CLASS:
			if (tail % 2 != 0)
				return false;
			/* fallthrough */
		case GS_POINT_CLASS:
			/* flat increasing */
			for (i = 0; i < tail; i++)
			{
				if (index[i] != i)
					return false;
			}
			break;
		case GS_LINE_CLASS:
			if (tail % 2 != 0)
				return false;
			/* each line a pair next to each other, as the VS expansion
			 * relies on */
			if (g_gs_device_c->m_features.provoking_vertex_last)
			{
				for (i = 0; i < tail; i += 2)
				{
					if (index[i] + 1 != index[i + 1])
						return false;
				}
			}
			else
			{
				for (i = 0; i < tail; i += 2)
				{
					if (index[i] != index[i + 1] + 1)
						return false;
				}
			}
			break;
		case GS_TRIANGLE_CLASS:
			if (tail % 3 != 0)
				return false;
			break;
		default:
			break;
	}
	return true;
}

static void hwu_point_size(gs_hw_draw_config* c, float x, float y)
{
	c->cb_vs.point_size.x = x;
	c->cb_vs.point_size.y = y;
}

void gs_hw_setup_ia(gs_renderer_hw* r, float target_scale, float sx, float sy)
{
	struct gs_state* const gs              = &r->gs;
	gs_hw_draw_config* const conf          = &r->hw.m_conf;
	const gs_device_features* const features = &g_gs_device_c->m_features;
	const bool unscale_pt_ln               = !GSConfig.UserHacks_DisableSafeFeatures && (target_scale != 1.0f);
	u32 i;

	if (GSConfig.UserHacks_ForceEvenSpritePosition && !gs->m_isPackedUV_HackFlag && gs->m_process_texture && gs->PRIM->FST)
	{
		for (i = 0; i < gs->m_vertex.next; i++)
		{
			gs->m_vertex.buff[i].f.U &= 0x3FEF;
			gs->m_vertex.buff[i].f.V &= 0x3FEF;
		}
	}

	switch (gs->m_vt.m_primclass)
	{
		case GS_POINT_CLASS:
		{
			/* A point covers the pixel its vertex is in, whatever the
			 * vertex's fraction: at the pixel's origin, from which a quad
			 * of the scale's size is expanded, or at its centre for a
			 * sized point, which spans half the size either way. */
			const int ofx = (int)gs->m_context->XYOFFSET.OFX;
			const int ofy = (int)gs->m_context->XYOFFSET.OFY;
			float footprint[2];
			bool field_point;
			footprint[0] = footprint[1] = 1.0f;
			field_point = features->vs_expand && !gs->PRIM->TME
				&& rr5_gsdx_display_footprint(r->hw.m_cached_ctx.FRAME.U64, GSConfig.RR5DisplayWidth, footprint);
			if (!field_point)
			{
				const int centre = (unscale_pt_ln && !features->point_expand && features->vs_expand) ? 0 : 8;
				for (i = 0; i < gs->m_vertex.next; i++)
				{
					union gs_vertex* const v = &gs->m_vertex.buff[i];
					v->f.XYZ.X = (u16)((((int)v->f.XYZ.X - ofx) & ~15) + ofx + centre);
					v->f.XYZ.Y = (u16)((((int)v->f.XYZ.Y - ofy) & ~15) + ofy + centre);
				}
			}
			conf->topology         = GS_HW_TOPOLOGY_POINT;
			conf->indices_per_prim = 1;
			if (field_point || unscale_pt_ln)
			{
				if (!field_point && features->point_expand)
				{
					conf->vs.point_size = 1;
					hwu_point_size(conf, target_scale, target_scale);
				}
				else if (features->vs_expand)
				{
					conf->vs.expand = GS_HW_VS_EXPAND_POINT;
					hwu_point_size(conf, 16.0f * sx * footprint[0], 16.0f * sy * footprint[1]);
					conf->topology         = GS_HW_TOPOLOGY_TRIANGLE;
					conf->verts            = gs->m_vertex.buff;
					conf->nverts           = gs->m_vertex.next;
					conf->nindices         = gs->m_index.tail * 6;
					conf->indices_per_prim = 6;
					return;
				}
			}
			else
			{
				/* Vulkan and GL still need the point size; M1 wants it
				 * output on all points. */
				hwu_point_size(conf, target_scale, target_scale);
				conf->vs.point_size = 1;
			}
			break;
		}

		case GS_LINE_CLASS:
		{
			float footprint[2];
			if (features->vs_expand
				&& rr5_gsdx_display_footprint(r->hw.m_cached_ctx.FRAME.U64, GSConfig.RR5DisplayWidth, footprint))
			{
				conf->topology  = GS_HW_TOPOLOGY_TRIANGLE;
				conf->vs.expand = GS_HW_VS_EXPAND_LINE;
				hwu_point_size(conf, 16.0f * sx * footprint[0], 16.0f * sy * footprint[1]);
				conf->indices_per_prim = 6;
				gs_hw_expand_line_indices(r);
				break;
			}
			conf->topology         = GS_HW_TOPOLOGY_LINE;
			conf->indices_per_prim = 2;
			if (unscale_pt_ln)
			{
				if (features->line_expand)
					conf->line_expand = 1;
				else if (features->vs_expand)
				{
					conf->vs.expand = GS_HW_VS_EXPAND_LINE;
					hwu_point_size(conf, 16.0f * sx, 16.0f * sy);
					conf->topology         = GS_HW_TOPOLOGY_TRIANGLE;
					conf->indices_per_prim = 6;
					gs_hw_expand_line_indices(r);
				}
			}
			break;
		}

		case GS_SPRITE_CLASS:
			/* ST pre-divided by a very large Q, for the precision of some
			 * GPUs: the CPU expands those itself */
			if (features->vs_expand && !gs->m_vt.m_accurate_stq)
			{
				conf->topology         = GS_HW_TOPOLOGY_TRIANGLE;
				conf->vs.expand        = GS_HW_VS_EXPAND_SPRITE;
				conf->verts            = gs->m_vertex.buff;
				conf->nverts           = gs->m_vertex.next;
				conf->nindices         = gs->m_index.tail * 3;
				conf->indices_per_prim = 6;
				return;
			}
			gs_hw_lines_to_sprites(r);
			conf->topology         = GS_HW_TOPOLOGY_TRIANGLE;
			conf->indices_per_prim = 6;
			break;

		case GS_TRIANGLE_CLASS:
			conf->topology         = GS_HW_TOPOLOGY_TRIANGLE;
			conf->indices_per_prim = 3;
			/* (as for sprites: ST and Q by the first vertex's Q) */
			if (gs->m_vt.m_accurate_stq && (gs->m_vt.m_eq.value & HWU_EQ_STQ) != 0)
			{
				union gs_vertex* const v = gs->m_vertex.buff;
				const float q            = v[0].f.RGBAQ.Q;
				for (i = 0; i < gs->m_vertex.next; i++)
				{
					v[i].f.ST.S    = v[i].f.ST.S / q;
					v[i].f.ST.T    = v[i].f.ST.T / q;
					v[i].f.RGBAQ.Q = v[i].f.RGBAQ.Q / q;
				}
			}
			break;

		default:
			break;
	}

	conf->verts    = gs->m_vertex.buff;
	conf->nverts   = gs->m_vertex.next;
	conf->indices  = gs->m_index.buff;
	conf->nindices = gs->m_index.tail;
}

/* A texture coordinate range the clamp mode can read from the target
 * being drawn: a region clamp inside it, a region repeat of whole powers
 * of two */
static bool hwu_check_clamp(u32 clamp, u32 cmin, u32 cmax, s32 tmin, s32 tmax)
{
	if (clamp == CLAMP_REGION_CLAMP)
	{
		if (tmin < (s32)cmin || tmax > (s32)(cmax + 1))
			return false;
	}
	else if (clamp == CLAMP_REGION_REPEAT)
	{
		const u32 req_tbits = (tmax > 1) ? (u32)(pcsx2_next_pow2_u32((u32)(tmax - 1)) - 1) : 0x1;
		if ((cmin & req_tbits) != req_tbits)
			return false;
	}
	return true;
}

/* Where the draw reads the texture where it draws, give or take less
 * than a texel: every edge of the positions and the coordinates */
static bool hwu_samples_in_place(const gs_renderer_hw* r)
{
	const gs_rectf* const pn = HWU_V4F(r->gs.m_vt.m_min.p);
	const gs_rectf* const px = HWU_V4F(r->gs.m_vt.m_max.p);
	const gs_rectf* const tn = HWU_V4F(r->gs.m_vt.m_min.t);
	const gs_rectf* const tx = HWU_V4F(r->gs.m_vt.m_max.t);
	return fabs(pn->x - tn->x) < 1.0 && fabs(pn->y - tn->y) < 1.0 && fabs(px->x - tx->x) < 1.0 && fabs(px->y - tx->y) < 1.0;
}

bool gs_hw_can_use_tex_is_fb(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex, const gs_tex_minmax* tmm)
{
	const struct gs_state* const gs = &r->gs;
	const GIFRegCLAMP* const C      = &r->hw.m_cached_ctx.CLAMP;

	/* Minimum blending or no barriers: no tex-is-fb. */
	if (GSConfig.AccurateBlendingUnit == GS_BLEND_MINIMUM || !g_gs_device_c->m_features.texture_barrier)
		return false;

	/* A shuffle always may, where the source and destination are the same
	 * part of the texture */
	if (r->hw.m_texture_shuffle_info.type != GS_HW_TS_NONE || gs->m_channel_shuffle)
	{
		if (r->hw.m_texture_shuffle_info.type != GS_HW_TS_NONE
			&& gs_floorf((float)fabs(HWU_V4F(gs->m_vt.m_min.t)->y) + (float)gs_tc_region_min_y(tex->m_region))
				!= gs_floorf((float)fabs(HWU_V4F(gs->m_vt.m_min.p)->y)))
			return false;
		return true;
	}

	if (!hwu_check_clamp(C->WMS, C->MINU, C->MAXU, tmm->coverage.x, tmm->coverage.z)
		|| !hwu_check_clamp(C->WMT, C->MINV, C->MAXV, tmm->coverage.y, tmm->coverage.w))
		return false;

	/* The texture is the frame buffer: stencil emulation for shadows (Jak,
	 * tri-Ace), the draw's tex_is_fb path */
	if (gs->m_vt.m_primclass == GS_SPRITE_CLASS || gs->m_prim_overlap == GS_OVERLAP_NO)
	{
		const gs_psm_attr* const tex_psm = &gs_psm[tex->m_TEX0.PSM];
		const gs_psm_attr* const rt_psm  = &gs_psm[rt->m_TEX0.PSM];

		/* no bilinear */
		if (gs->m_vt.m_filter.value & HWU_FILTER_OPT_LINEAR)
			return false;

		/* paletted and not a shuffle (C32 to P8), which should no longer
		 * happen: converted already */
		if (tex_psm->pal > 0 && tex_psm->bpp < rt_psm->bpp)
			return true;

		/* Not sampling away from where it draws; the absolute, as Beyond
		 * Good and Evil undithers itself at -1,-1. */
		return hwu_samples_in_place(r);
	}

	/* The stencil emulation of Ratchet & Clank, Jak and tri-Ace with
	 * triangles; the in-place check keeps X2: Wolverine. Faster than
	 * autoflush by about 30%. */
	if (gs->m_vt.m_primclass == GS_TRIANGLE_CLASS)
		return r->hw.m_cached_ctx.FRAME.FBMSK == 0x00FFFFFF && hwu_samples_in_place(r);

	return false;
}

void gs_hw_restore_scissor(gs_renderer_hw* r)
{
	if (!r->hw.m_scissor_moved)
		return;
	gs_ctx_update_scissor(r->hw.m_scissor_moved);
	r->hw.m_scissor_moved = NULL;
}

void gs_hw_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src)
{
	struct gs_state* const gs     = &r->gs;
	gs_drawing_context* const ctx = gs->m_context;
	const u32 vm_bytes            = gs->m_mem.lm.m_vm_bytes;

	gs_hw_restore_scissor(r);
	/* any RT source */
	if (invalidate_temp_src)
		gs_tc_drop_temporary(g_tc);

	gs_ctx_update_scissor(ctx);

	/* the offsets, where the draw changed the buffers */
	if ((ctx->FRAME.U32[0] ^ r->hw.m_cached_ctx.FRAME.U32[0]) & 0x3f3f01ff)
		ctx->offset.fb = gs_offset_make(&gs_psm[ctx->FRAME.PSM].info, gs_frame_block_for_memory(&ctx->FRAME, vm_bytes),
			ctx->FRAME.FBW, ctx->FRAME.PSM);
	if ((ctx->ZBUF.U32[0] ^ r->hw.m_cached_ctx.ZBUF.U32[0]) & 0x3f0001ff)
		ctx->offset.zb = gs_offset_make(&gs_psm[ctx->ZBUF.PSM].info, gs_zbuf_block_for_memory(&ctx->ZBUF, vm_bytes),
			ctx->FRAME.FBW, ctx->ZBUF.PSM);
}

void gs_hw_reset_states(gs_renderer_hw* r)
{
	/* Not the constant buffers: the fields the draw uses would upload
	 * again for nothing. 16 byte aligned, as the cb_vs offset is. */
	memset(&r->hw.m_conf, 0, offsetof(gs_hw_draw_config, cb_vs));
}

void gs_hw_offset_draw(gs_renderer_hw* r, s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset)
{
	struct gs_state* const gs = &r->gs;
	const u32 vm_bytes        = gs->m_mem.lm.m_vm_bytes;
	/* (may be negative: a page placed before the draw's own) */
	const s32 fp_xoffset = xoffset * 16;
	const s32 fp_yoffset = yoffset * 16;
	u32 i;

	r->hw.m_cached_ctx.FRAME.FBP += fbp_offset;
	gs_zbuf_set_page_for_memory(&r->hw.m_cached_ctx.ZBUF, gs_zbuf_page_for_memory(&r->hw.m_cached_ctx.ZBUF, vm_bytes) + (u32)zbp_offset,
		vm_bytes);
	for (i = 0; i < gs->m_vertex.next; i++)
	{
		gs->m_vertex.buff[i].f.XYZ.X = (u16)(gs->m_vertex.buff[i].f.XYZ.X + fp_xoffset);
		gs->m_vertex.buff[i].f.XYZ.Y = (u16)(gs->m_vertex.buff[i].f.XYZ.Y + fp_yoffset);
	}
}
