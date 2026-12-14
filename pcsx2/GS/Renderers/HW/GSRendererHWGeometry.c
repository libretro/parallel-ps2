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

/* The draw's geometry as the hardware renderer sizes and places it
 * (GSRendererHW::GetTextureScaleFactor, CanUpscale, IsSampleMapDraw,
 * RealignTargetTextureCoordinate, ComputeBoundingBox, MergeSprite,
 * GetValidSize and GetTargetSize, as they were in C++): the scale, the
 * sample map, the half-pixel realignment, the bounding box, the paving
 * sprites merged into one, and the size of the targets the draw makes.
 * tests/gshwgeometry holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include "common/Align.h"
#include "common/MathUtils.h"

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCCache.h"
#include "GSTCTargets.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../gs_cvt.h"
#include "../../gs_rect.h"

#define HWG_RECT(v) ((const gs_recti*)(const void*)&(v))
#define HWG_V4F(v)  ((const gs_rectf*)(const void*)&(v))
/* the vertex trace's bits, as the C++ unions name them */
/* (the texture cache's Has32BitTarget) */
static bool hwg_has_32bit_target(u32 bp)
{
	gs_fast_list* lists[2];
	lists[0] = &g_tc->dst[0];
	lists[1] = &g_tc->dst[1];
	return gs_tc_has_32bit_target(lists, bp);
}

/* GSState::IsOpaque, of the draw in hand */
static bool hwg_is_opaque(const gs_renderer_hw* r)
{
	const gs_draw_query q = gs_state_draw_query(&r->gs);
	return gs_draw_is_opaque(&q);
}

#define HWG_EQ_Q             (1u << 22)
#define HWG_FILTER_LINEAR     (1u << 2)
#define HWG_FILTER_OPT_LINEAR (1u << 3)

float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r)
{
	(void)r;
	return GSConfig.UpscaleMultiplier;
}

bool gs_hw_can_upscale(void)
{
	return GSConfig.UpscaleMultiplier != 1.0f;
}

/* A point-sampled sprite drawn above native size picks each texel as the
 * native draw would (the sample map in the pixel shader): the native
 * pixel picks the texel, the fragment's place in it picks the sample
 * inside a scaled texel. The GS samples at the pixel's corner, so the
 * half-texel offsets games add and the texel ranges they draw come out
 * as on the console, with nothing to round or realign. */
bool gs_hw_is_sample_map_draw(gs_renderer_hw* r, const gs_tc_source* tex)
{
	float rt_scale, tex_scale;

	if (!tex || !r->gs.PRIM->FST || r->gs.m_vt.m_primclass != GS_SPRITE_CLASS
		|| (r->gs.m_vt.m_filter.value & HWG_FILTER_OPT_LINEAR))
		return false;

	/* A shuffle moves bits between the halves of each pixel, and fetches
	 * the pixel by its own rule; the map picks texels for a picture. */
	if (r->hw.m_texture_shuffle_info.type != GS_HW_TS_NONE || r->gs.m_channel_shuffle)
		return false;

	rt_scale = gs_renderer_hw_texture_scale_factor(r);
	if (rt_scale <= 1.0f || gs_floorf(rt_scale) != rt_scale)
		return false;

	tex_scale = tex->m_scale;
	if (gs_floorf(tex_scale) != tex_scale || tex_scale > rt_scale)
		return false;

	/* A cropped upload is addressed through its region, which the map
	 * does not follow. */
	if (!tex->m_target && tex->m_region.bits != 0)
		return false;

	return true;
}

void gs_hw_realign_target_texture_coordinate(gs_renderer_hw* r, const gs_tc_source* tex, float half_offset[4])
{
	const union gs_vertex* v;
	float scale;
	bool linear;
	int t_position;

	half_offset[0] = half_offset[1] = half_offset[2] = half_offset[3] = 0.0f;

	if (GSConfig.UserHacks_HalfPixelOffset <= 1 || GSConfig.UserHacks_HalfPixelOffset >= 4
		|| GSConfig.UpscaleMultiplier == 1.0f || r->gs.m_downscale_source || tex->m_scale == 1.0f
		|| gs_hw_is_sample_map_draw(r, tex))
		return;

	v          = &r->gs.m_vertex.buff[0];
	scale      = tex->m_scale;
	linear     = (r->gs.m_vt.m_filter.value & HWG_FILTER_LINEAR) != 0;
	t_position = v[0].f.U;

	if (r->gs.PRIM->FST)
	{
		const bool aggressive = GSConfig.UserHacks_HalfPixelOffset == GS_HPO_SPECIAL_AGGRESSIVE;
		if (!linear && t_position == 8)
			half_offset[0] = half_offset[1] = aggressive ? 8.0f : 8 - 8 / scale;
		else if (linear && t_position == 16)
			half_offset[0] = half_offset[1] = aggressive ? 16.0f : 16 - 16 / scale;
		else if (HWG_V4F(r->gs.m_vt.m_min.p)->x == -0.5f)
			half_offset[0] = half_offset[1] = 8.0f;
	}
	else if (r->gs.m_vt.m_eq.value & HWG_EQ_Q)
	{
		const float tw = (float)(1 << r->hw.m_cached_ctx.TEX0.TW);
		const float th = (float)(1 << r->hw.m_cached_ctx.TEX0.TH);
		const float q  = v[0].f.RGBAQ.Q;

		/* Tales of Abyss */
		half_offset[0] = 0.5f * q / tw;
		half_offset[1] = 0.5f * q / th;
	}
}

void gs_hw_compute_bounding_box(gs_renderer_hw* r, const int rtsize[2], float rtscale, int box[4])
{
	/* rounded out a pixel each way, scaled, each edge inside the target */
	const gs_rectf* const mn = HWG_V4F(r->gs.m_vt.m_min.p);
	const gs_rectf* const mx = HWG_V4F(r->gs.m_vt.m_max.p);
	box[0] = pcsx2_min_i(pcsx2_max_i(gs_f2i((mn->x + -1.0f) * rtscale), 0), rtsize[0]);
	box[1] = pcsx2_min_i(pcsx2_max_i(gs_f2i((mn->y + -1.0f) * rtscale), 0), rtsize[1]);
	box[2] = pcsx2_min_i(pcsx2_max_i(gs_f2i((mx->x + 1.0f) * rtscale), 0), rtsize[0]);
	box[3] = pcsx2_min_i(pcsx2_max_i(gs_f2i((mx->y + 1.0f) * rtscale), 0), rtsize[1]);
}

void gs_hw_merge_sprite(gs_renderer_hw* r, const gs_tc_source* tex)
{
	struct gs_state* const gs = &r->gs;
	union gs_vertex* s;
	int first_dpX, first_dpU;
	u32 i;

	/* Upscaling hack to avoid various line/grid issues */
	if (!(GSConfig.UserHacks_MergePPSprite && gs_hw_can_upscale() && tex && tex->m_target
			&& gs->m_vt.m_primclass == GS_SPRITE_CLASS))
		return;
	if (!(gs->PRIM->FST && gs_psm[tex->m_TEX0.PSM].fmt < 2 && ((gs->m_vt.m_eq.value & 0xCFFFFu) == 0xCFFFFu)))
		return;

	/* Ideally only in a true paving mode, which cannot be told quickly or
	 * accurately: all the sprites the same size will do (Tekken 5). */
	s         = &gs->m_vertex.buff[0];
	first_dpX = s[1].f.XYZ.X - s[0].f.XYZ.X;
	first_dpU = s[1].f.U - s[0].f.U;
	for (i = 0; i < gs->m_vertex.next; i += 2)
	{
		const int dpX = s[i + 1].f.XYZ.X - s[i].f.XYZ.X;
		const int dpU = s[i + 1].f.U - s[i].f.U;
		if (dpX != first_dpX || dpU != first_dpU)
			return;
	}

	/* All of them one sprite, the whole of what they cover */
	{
		const gs_rectf* const mnp = HWG_V4F(gs->m_vt.m_min.p);
		const gs_rectf* const mxp = HWG_V4F(gs->m_vt.m_max.p);
		const gs_rectf* const mnt = HWG_V4F(gs->m_vt.m_min.t);
		const gs_rectf* const mxt = HWG_V4F(gs->m_vt.m_max.t);
		const GIFRegXYOFFSET* const o = &gs->m_context->XYOFFSET;

		s[0].f.XYZ.X = (u16)gs_f2i((16.0f * mnp->x) + o->OFX);
		s[1].f.XYZ.X = (u16)gs_f2i((16.0f * mxp->x) + o->OFX);
		s[0].f.XYZ.Y = (u16)gs_f2i((16.0f * mnp->y) + o->OFY);
		s[1].f.XYZ.Y = (u16)gs_f2i((16.0f * mxp->y) + o->OFY);

		s[0].f.U = (u16)gs_f2i(16.0f * mnt->x);
		s[0].f.V = (u16)gs_f2i(16.0f * mnt->y);
		s[1].f.U = (u16)gs_f2i(16.0f * mxt->x);
		s[1].f.V = (u16)gs_f2i(16.0f * mxt->y);
	}

	gs->m_vertex.head = gs->m_vertex.tail = gs->m_vertex.next = 2;
	gs->m_index.tail = 2;
}

void gs_hw_get_valid_size(gs_renderer_hw* r, const gs_tc_source* tex, int size[2])
{
	struct gs_state* const gs        = &r->gs;
	const GIFRegFRAME* const F       = &r->hw.m_cached_ctx.FRAME;
	const gs_recti* const scissor    = HWG_RECT(gs->m_context->scissor.in);
	const gs_recti* const mr         = HWG_RECT(gs->m_r);
	const u32 vm_bytes               = gs->m_mem.lm.m_vm_bytes;
	const u32 frame_bp               = gs_frame_block_for_memory(F, vm_bytes);
	const gs_psm_attr* const frame_psm = &gs_psm[F->PSM];
	const int valid_max_size         = 2047;
	int height, width, pages;
	bool possible_texture_shuffle;

	/* Not blindly out to the scissor if not drawn to it (Burnout 3, God
	 * of War II) */
	height = pcsx2_min_i(scissor->w, mr->w);

	/* The next draw the same on the next page: likely a per line clear
	 * (Battlefield 2) */
	pages = (int)(((gs_psm_end_block_for_memory(frame_bp, F->FBW, F->PSM, mr->z, mr->w, vm_bytes) + 1) - frame_bp) >> 5);
	if (F->FBW > 1 && (mr->w - mr->y) <= 64 && (pages % (int)F->FBW) == 0
		&& (int)gs->m_env.CTXT[gs->m_backed_up_ctx].FRAME.FBP == ((int)F->FBP + pages) && gs_hw_next_draw_matches_shuffle(r))
		height = pcsx2_max_i(scissor->w, height);

	/* Less than a page high, FBW 0 is FBW 1 */
	width = pcsx2_min_i(pcsx2_max_i((int)F->FBW, 1) * 64, scissor->z);

	/* A channel shuffle is likely one page: the whole screen assumed. A
	 * shuffle of one page goes to that page of the target it is in and
	 * asks nothing of the size; a wider one is laid out as its source. */
	if (gs->m_channel_shuffle && !gs_hw_shuffle_keeps_layout(r))
	{
		const int page_x = frame_psm->pgs.x - 1;
		const int page_y = frame_psm->pgs.y - 1;
		/* rounded up to pages; the source may be 8 bits a pixel */
		int src_width  = tex->m_from_target ? tex->m_from_target->m_unscaled_size.x : tex->m_unscaled_size.x;
		int src_height = tex->m_from_target ? tex->m_from_target->m_unscaled_size.y : tex->m_unscaled_size.y;

		if (!tex->m_from_target && gs_psm[tex->m_TEX0.PSM].bpp == 8)
		{
			src_width >>= 1;
			src_height >>= 1;
		}

		width  = (pcsx2_max_i(src_width, width) + page_x) & ~page_x;
		height = (pcsx2_max_i(src_height, height) + page_y) & ~page_y;
	}

	/* To the page: FRAME and Z start on one, so none should overlap */
	width  = (int)pcsx2_align_up_pow2_u32((u32)width, (u32)frame_psm->pgs.x);
	height = (int)pcsx2_align_up_pow2_u32((u32)height, (u32)frame_psm->pgs.y);

	/* Texture shuffles caught early: 64x32 C32 pages read as 64x64 C16
	 * would double the height (Yumeria's text, God of War at 512x448) */
	possible_texture_shuffle = tex && gs->m_vt.m_primclass == GS_SPRITE_CLASS && frame_psm->bpp == 16
		&& gs_psm[r->hw.m_cached_ctx.TEX0.PSM].bpp == 16
		&& (tex->m_32_bits_fmt
			|| (r->hw.m_cached_ctx.TEX0.TBP0 != frame_bp && hwg_is_opaque(r) && !(gs->m_context->TEX1.MMIN & 1)
				&& F->FBMSK && hwg_has_32bit_target(frame_bp)));
	if (possible_texture_shuffle)
	{
		const u32 tex_width_pgs      = tex->m_target ? tex->m_from_target_TEX0.TBW : tex->m_TEX0.TBW;
		const u32 half_draw_width_pgs = (u32)(((width + (frame_psm->pgs.x - 1)) / frame_psm->pgs.x) >> 1);

		/* Midnight Club 3's headlights double the width, not the height */
		if (tex_width_pgs == half_draw_width_pgs)
			width /= 2;
		else
			height /= 2;
	}

	/* Within 2048, which should hold anyway: clamped so nothing crashes */
	if (width > valid_max_size || height > valid_max_size)
	{
		width  = pcsx2_min_i(width, valid_max_size);
		height = pcsx2_min_i(height, valid_max_size);
	}

	size[0] = width;
	size[1] = height;
}

void gs_hw_get_target_size(gs_renderer_hw* r, const gs_tc_source* tex, bool can_expand, int size[2])
{
	const GIFRegFRAME* const F = &r->hw.m_cached_ctx.FRAME;
	const u32 frame_bp         = gs_frame_block_for_memory(F, r->gs.m_mem.lm.m_vm_bytes);
	int valid[2];

	gs_hw_get_valid_size(r, tex, valid);
	if (g_tc->host.mem->m_vm_bytes == 2u * VM_SIZE)
		gs_tc_target_size_at(&g_tc->heights, frame_bp, F->FBW, F->PSM, valid[0], valid[1], can_expand, size);
	else
		gs_tc_target_size(&g_tc->heights, frame_bp, F->FBW, F->PSM, valid[0], valid[1], can_expand, size);
}

gs_point gs_renderer_hw_target_size(gs_renderer_hw* r)
{
	int size[2];
	gs_point p;
	gs_hw_get_target_size(r, NULL, true, size);
	p.x = size[0];
	p.y = size[1];
	return p;
}
