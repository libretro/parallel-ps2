/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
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

/* The games' fixes the game database names (GSHWFixes): draws skipped
 * (GSC), drawn some other way (OI), and moves done some other way (MV). */

#include <string.h>

#include "GSRendererHWState.h"
#include "../Common/GSDeviceBase.h"
#include "../../GSBackend.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"

static bool s_nativeres;

/* The registers a draw uses, as the renderer has copied them */
#define RPRIM r->gs.PRIM
#define RCONTEXT r->gs.m_context

#define RTEX0 r->hw.m_cached_ctx.TEX0
#define RTEST r->hw.m_cached_ctx.TEST
#define RFRAME r->hw.m_cached_ctx.FRAME
#define RZBUF r->hw.m_cached_ctx.ZBUF
#define RCLAMP r->hw.m_cached_ctx.CLAMP

#define RTME RPRIM->TME
#define RTBP0 RTEX0.TBP0
#define RTBW RTEX0.TBW
#define RTPSM RTEX0.PSM
#define RFBP ((u32)RFRAME.FBP << 5)
#define RFBW RFRAME.FBW
#define RFPSM RFRAME.PSM
#define RFBMSK RFRAME.FBMSK
#define RZBP gs_zbuf_block_for_memory(&RZBUF, GS_STATE_LM(&r->gs)->m_vm_bytes)
#define RZMSK RZBUF.ZMSK

/* A vector's lanes (the core builds without strict aliasing) */
#define V4I(v) ((gs_recti*)&(v))
#define V4F(v) ((gs_rectf*)&(v))

static GIFRegTEX0 hw_tex0(u32 bp, u32 bw, u32 psm)
{
	GIFRegTEX0 t;
	memset(&t, 0, sizeof(t));
	t.TBP0 = bp;
	t.TBW = bw;
	t.PSM = psm;
	return t;
}

static gs_point hw_point(int x, int y)
{
	gs_point p;
	p.x = x;
	p.y = y;
	return p;
}

static void hw_rect(int out[4], int x, int y, int z, int w)
{
	out[0] = x;
	out[1] = y;
	out[2] = z;
	out[3] = w;
}

static int hw_min(int a, int b) { return a < b ? a : b; }
static int hw_max(int a, int b) { return a > b ? a : b; }

/* A target's texture cleared when next drawn */
static void hw_clear_color(GS_TC_TEX* t, u32 c)
{
	gs_texture* tex = (gs_texture*)t;
	tex->m_state = GS_TEXSTATE_CLEARED;
	tex->m_clear_value.color = c;
}

static void hw_clear_depth(GS_TC_TEX* t, float d)
{
	gs_texture* tex = (gs_texture*)t;
	tex->m_state = GS_TEXSTATE_CLEARED;
	tex->m_clear_value.depth = d;
}

static gs_tc_target* hw_lookup(gs_renderer_hw* r, const GIFRegTEX0* TEX0, gs_point size, int type)
{
	return gs_tc_lookup_target(TEX0, size, gs_renderer_hw_texture_scale_factor(r), type);
}

/* A target's whole drawn: what UpdateDrawn(m_valid) does */
static void hw_target_drawn_valid(gs_tc_target* t)
{
	int rc[4];
	memcpy(rc, &t->m_valid, sizeof(rc));
	gs_tc_target_update_drawn(t, rc, true);
}

/* -------------------------------------------------------------------------- */
/* Partial level, broken on all renderers.                                   */
/* -------------------------------------------------------------------------- */

static bool GSC_GiTS(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		if (RTME && RFBP == 0x03000 && RFPSM == PSMCT32 && RTPSM == PSMT8)
		{
			/* Channel effect not properly supported yet */
			*skip = 9;
		}
	}

	return true;
}

/* Channel effect not properly supported yet: the game reads the RT back
 * as an 8-bit index texture to correct each channel through a palette
 * (blue at 0x3C08, green 0x3C04, red 0x3C00), page by page rather than
 * channel by channel, which is hard to detect. Skipped whole. */
static bool GSC_Manhunt2(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		if (RTME && RFBP == 0x03c20 && RFPSM == PSMCT32 && RTBP0 == 0x01400 && RTPSM == PSMT8)
			*skip = 640;
	}

	return true;
}

static bool GSC_SandGrainGames(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		/* A manual shuffle of a Z16S into a C16S's alpha (the depth's upper
		 * 8 bits, green in 32 bits), read back as PSMT8H through a palette
		 * for a depth blur: done as a green to alpha channel shuffle, then
		 * the target read through the palette onto itself. */
		const int get_next_ctx = r->gs.m_env.PRIM.CTXT;
		const gs_drawing_context* next_ctx = &r->gs.m_env.CTXT[get_next_ctx];

		if (RPRIM->PRIM == GS_SPRITE && RTME && RFPSM == PSMCT16S && RTPSM == PSMZ16S &&
			next_ctx->TEX0.TBP0 == RFBP && next_ctx->TEX0.PSM == PSMT8H)
		{
			GIFRegTEX0 desc;
			gs_tc_target* texsrc;
			gs_tc_target* rt;
			GS_TC_TEX* palette;
			gs_hw_draw_config* config;
			gs_hw_draw_config* modulate_config;
			int rect[4];
			int pages;

			desc = hw_tex0(RTBP0, RTBW, RTPSM);
			texsrc = hw_lookup(r, &desc, hw_point(1, 1), GS_TC_DEPTH_STENCIL);
			if (!texsrc)
				return false;

			desc = hw_tex0((u32)next_ctx->FRAME.FBP << 5, next_ctx->FRAME.FBW, next_ctx->FRAME.PSM);
			rt = hw_lookup(r, &desc, hw_point(1, 1), GS_TC_RENDER_TARGET);
			if (!rt)
				return false;

			gs_clut_read32_gpu(&r->gs.m_mem.m_clut.m_c, &next_ctx->TEX0, &r->gs.m_env.TEXA);
			palette = gs_tc_lookup_palette_object(r->gs.m_mem.m_clut.m_c.buff32, gs_psm[next_ctx->TEX0.PSM].pal, true);
			if (!palette)
				return false;

			/* The green depth channel into the target's alpha */
			hw_rect(rect, 0, 0, texsrc->m_unscaled_size.x, texsrc->m_unscaled_size.y);
			config = gs_renderer_hw_begin_hle_draw(r, rt->m_texture, NULL, rt->m_scale, texsrc->m_texture,
				texsrc->m_scale, rect);
			config->ps.channel = ChannelFetch_GXBY;
			config->cb_ps.ChannelShuffle.x = 0;
			config->cb_ps.ChannelShuffle.y = 0;
			config->cb_ps.ChannelShuffle.z = 0xFF;
			config->cb_ps.ChannelShuffle.w = 0;
			config->ps.depth_fmt = 2;
			config->colormask.wrgba = 8;
			config->ps.tfx = TFX_DECAL;
			config->ps.tcc = true;
			gs_renderer_hw_end_hle_draw(r, true);

			/* Over itself through the palette, for the alpha */
			hw_rect(rect, 0, 0, rt->m_unscaled_size.x, rt->m_unscaled_size.y);
			modulate_config = gs_renderer_hw_begin_hle_draw(r, rt->m_texture, NULL, rt->m_scale, rt->m_texture,
				rt->m_scale, rect);
			modulate_config->pal = (gs_texture*)palette;
			modulate_config->ps.aem_fmt = 0;
			modulate_config->ps.aem = 0;
			modulate_config->ps.pal_fmt = 3;
			modulate_config->colormask.wrgba = 8;
			modulate_config->ps.tfx = TFX_DECAL;
			modulate_config->ps.tcc = true;
			gs_renderer_hw_end_hle_draw(r, true);

			rt->m_alpha_min = 0;
			rt->m_alpha_max = 128;
			rt->m_rt_alpha_scale = false;
			gs_tc_target_scale_rt_alpha(rt);

			pages = (V4I(rt->m_valid)->w / 32) * (int)rt->m_TEX0.TBW;
			*skip = pages;
		}
	}

	return true;
}

static bool GSC_SacredBlaze(gs_renderer_hw* r, int* skip)
{
	/* The battles' glow mask is drawn at an offset into the target, which
	 * the texture cache cannot place: drawn on the CPU */
	if (*skip == 0)
	{
		if ((RFBP == 0x2680 || RFBP == 0x26c0 || RFBP == 0x2780 || RFBP == 0x2880 || RFBP == 0x2a80) &&
			RTPSM == PSMCT32 && RFBW <= 2 && (!RTME || (RTBP0 == 0x0 || RTBP0 == 0xe00 || RTBP0 == 0x3e00)))
		{
			gs_renderer_hw_sw_prim_render(r, RTBP0 > 0x1000, false);
			*skip = 1;
		}
	}

	return true;
}

static bool GSC_DTGames(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		/* A shuffle of what was copied from the depth buffer: the red and
		 * green (a shadow stencil) go to alpha. The 255 written is kept
		 * as if the target's alpha were scaled. */
		if (RTME && RFPSM == PSMCT32 && RTBP0 == RFBP && RTPSM == PSMCT16 && RTEST.ATE && RTEST.ATST == ATST_NEVER &&
			RTEST.AFAIL == AFAIL_FB_ONLY && RFBMSK == 0xFFFFFF)
		{
			GIFRegTEX0 desc = hw_tex0(RTBP0, RFBW, RFPSM);
			gs_tc_target* rt = hw_lookup(r, &desc, hw_point(1, 1), GS_TC_RENDER_TARGET);
			gs_hw_draw_config* clear;
			gs_hw_draw_config* config;
			int rect[4];

			if (!rt)
				return false;

			hw_rect(rect, 0, 0, rt->m_unscaled_size.x, rt->m_unscaled_size.y);

			/* The alpha cleared first */
			clear = gs_renderer_hw_begin_hle_draw(r, rt->m_texture, NULL, rt->m_scale, NULL, rt->m_scale, rect);
			clear->colormask.wrgba = 0;
			clear->colormask.wa = 1;
			gs_renderer_hw_end_hle_draw(r, false);

			/* The green into alpha */
			config = gs_renderer_hw_begin_hle_draw(r, rt->m_texture, NULL, rt->m_scale, rt->m_texture, rt->m_scale,
				rect);
			config->ps.shuffle = 1;
			config->ps.dst_fmt = GS_PSM_FMT_32;
			config->ps.write_rg = 0;
			config->ps.shuffle_same = 0;
			config->ps.real16src = 0;
			config->ps.shuffle_across = 1;
			config->ps.process_rg = GS_HW_SHUFFLE_READ;
			config->ps.process_ba = GS_HW_SHUFFLE_WRITE;
			config->colormask.wrgba = 0;
			config->colormask.wa = 1;
			config->ps.rta_correction = 1;
			config->ps.tfx = TFX_DECAL;
			config->ps.tcc = true;
			gs_renderer_hw_end_hle_draw(r, true);

			rt->m_alpha_min = 0;
			rt->m_alpha_max = 255;
			*skip = 69;
		}
	}
	else
	{
		if (RTPSM != PSMCT16)
			*skip = 0;
	}

	return true;
}

static bool GSC_MidnightClub3(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		if (RTME && (RFBP > 0x01d00 && RFBP <= 0x02a00) && RFPSM == PSMCT32 && (RFBP >= 0x01600 && RFBP < 0x03260) &&
			RTPSM == PSMT8H)
		{
			/* Local memory use (Tokyo default cruise: stop, wait as it
			 * goes down, move again for the spike) */
			*skip = 1;
		}
	}

	return true;
}

static bool GSC_TalesOfLegendia(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		if (RTME && (RFBP == 0x3f80 || RFBP == 0x03fa0) && RFPSM == PSMCT32 && RTPSM == PSMT8)
			*skip = 3; /* 3, 9 */
		if (RTME && RFBP == 0x3800 && RFPSM == PSMCT32 && RTPSM == PSMZ32)
			*skip = 2;
		if (RTME && RFBP && RFPSM == PSMCT32 && RTBP0 == 0x3d80)
			*skip = 1; /* Missing block 2a00 in the upper left */
		if (RTME && RFBP == 0x1c00 && (RTBP0 == 0x2e80 || RTBP0 == 0x2d80) && RTPSM == 0 && RFBMSK == 0xff000000)
			*skip = 1; /* Ghosting */
		if (!RTME && RFBP == 0x2a00 && (RTBP0 == 0x1C00) && RTPSM == 0 && RFBMSK == 0x00FFFFFF)
			*skip = 1; /* Poisoned layer dislocation */
	}

	return true;
}

static bool GSC_UltramanFightingEvolution(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		/* Not at native resolution */
		if (!s_nativeres && RTME && RFBP == 0x2a00 && RFPSM == PSMZ24 && RTBP0 == 0x1c00 && RTPSM == PSMZ24)
			*skip = 5; /* blur */
	}

	return true;
}

static bool GSC_TalesofSymphonia(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		if (RTME && RFPSM == PSMCT32 && (RTBP0 == 0x2bc0 || RTBP0 <= 0x0200) &&
			(RFBMSK == 0xFF000000 || RFBMSK == 0x00FFFFFF))
		{
			*skip = 1; /* an animated black screen that speeds up the battle */
		}
		if (RTME && (RTBP0 == 0x1180 || RTBP0 == 0x1a40 || RTBP0 == 0x2300) && RFBMSK >= 0xFF000000)
			*skip = 1; /* Afterimage */
	}

	return true;
}

static bool GSC_Simple2000Vol114(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		if (!s_nativeres && RTME == 0 && (RFBP == 0x1500) &&
			(RTBP0 == 0x2c97 || RTBP0 == 0x2ace || RTBP0 == 0x03d0 || RTBP0 == 0x2448) && (RFBMSK == 0x0000))
		{
			/* Upscaled only: the glow/blur effect ghosts */
			*skip = 1;
		}
		if (RTME && (RFBP == 0x0e00) && (RTBP0 == 0x1000) && (RFBMSK == 0x0000))
			*skip = 1; /* Depth shadows */
	}

	return true;
}

static bool GSC_UrbanReign(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		const float* t;

		if (RTME && RFBP == 0x0000 && RTBP0 == 0x3980 && RFPSM == RTPSM && RTPSM == PSMCT32 && RFBMSK == 0x0)
			*skip = 1; /* Black shadow */

		/* The framebuffer downsampled a page-wide column at a time, TBP0
		 * moving forward, with texture coordinates one off: the last
		 * column would fit 65 columns (641x448) into the 640x448 target.
		 * The region clamp cut to 64 wide. */
		t = &V4F(r->gs.m_vt.m_max.t)->x;
		if (RTME && RTBP0 != RFBP && RFPSM == PSMCT32 && RTPSM == PSMCT32 && RFRAME.FBW == (RTEX0.TBW / 2) &&
			RCLAMP.WMS == CLAMP_REGION_CLAMP && RCLAMP.WMT == CLAMP_REGION_CLAMP &&
			t[0] == 64.0f && t[1] == 448.0f && !(t[2] == 0.0f) && !(t[3] == 0.0f))
		{
			RCLAMP.MAXU = 63;
		}
	}

	return true;
}

static bool GSC_NFSUndercover(gs_renderer_hw* r, int* skip)
{
	/* A texture shuffle page by page, which makes the texture cache make
	 * source after source: done in one go */
	const GIFRegTEX0* Texture = &RTEX0;
	const GIFRegFRAME* Frame = &RFRAME;

	if (RPRIM->TME && Frame->PSM == PSMCT16S && Frame->FBMSK != 0 && Frame->FBW == 10 && Texture->TBW == 1 &&
		Texture->TBP0 == 0x02800 && Texture->PSM == PSMZ16S)
	{
		gs_recti* rr = V4I(r->gs.m_r);
		gs_recti* in = V4I(RCONTEXT->scissor.in);
		gs_rectf* maxp = V4F(r->gs.m_vt.m_max.p);
		gs_rectf* maxt = V4F(r->gs.m_vt.m_max.t);
		union gs_vertex* v = &r->gs.m_vertex.buff[1];

		v[0].f.XYZ.X = (u16)(RCONTEXT->XYOFFSET.OFX + ((rr->z * 2) << 4));
		v[0].f.XYZ.Y = (u16)(RCONTEXT->XYOFFSET.OFY + (rr->w << 4));
		v[0].f.U = (u16)(rr->z << 4);
		v[0].f.V = (u16)(rr->w << 4);
		in->z = rr->z * 2;
		in->w = rr->w;
		maxp->x = (float)(rr->z * 2);
		maxp->y = (float)rr->w;
		maxt->x = (float)rr->z;
		maxt->y = (float)rr->w;
		r->gs.m_vertex.head = r->gs.m_vertex.tail = r->gs.m_vertex.next = 2;
		r->gs.m_index.tail = 2;
		*skip = 79;
	}
	else
		return *skip > 0;

	return false;
}

static bool GSC_BlueTongueGames(gs_renderer_hw* r, int* skip)
{
	gs_drawing_context* context = r->gs.m_context;
	const gs_point res = gs_pcrtc_resolution(&r->gs.PCRTCDisplays);

	/* Nicktoons' dithered depth pattern during FMVs, whose frame is
	 * wider: the draw stretched to the display's width */
	if (RPRIM->TME && RTEX0.TW == 3 && RTEX0.TH == 3 && RTEX0.PSM == 0 && RFRAME.FBMSK == 0x00FFFFFF &&
		RFRAME.FBW == 8 && res.x > 512)
	{
		gs_recti* rr = V4I(r->gs.m_r);
		gs_recti* in = V4I(context->scissor.in);
		gs_rectf* minp = V4F(r->gs.m_vt.m_min.p);
		gs_rectf* maxp = V4F(r->gs.m_vt.m_max.p);
		gs_rectf* maxt = V4F(r->gs.m_vt.m_max.t);
		union gs_vertex* buff = r->gs.m_vertex.buff;
		u32 i;
		int vert;

		/* stripes only */
		for (i = 1; i < r->gs.m_vertex.tail; i += 2)
		{
			const int value = (((buff[i].f.XYZ.X - buff[i - 1].f.XYZ.X) + 8) >> 4);
			if (value != 32)
				return false;
		}

		rr->x = (int)minp->x;
		rr->y = (int)minp->y;
		rr->z = res.x;
		rr->w = res.y;

		for (vert = 32; vert < 40; vert += 2)
		{
			buff[vert].f.XYZ.X = (u16)(context->XYOFFSET.OFX + (((vert * 16) << 4) - 8));
			buff[vert].f.XYZ.Y = (u16)context->XYOFFSET.OFY;
			buff[vert].f.U = (u16)((vert * 16) << 4);
			buff[vert].f.V = 0;
			buff[vert + 1].f.XYZ.X = (u16)(context->XYOFFSET.OFX + ((((vert * 16) + 32) << 4) - 8));
			buff[vert + 1].f.XYZ.Y = (u16)(context->XYOFFSET.OFY + (res.y << 4) + 8);
			buff[vert + 1].f.U = (u16)(((vert * 16) + 32) << 4);
			buff[vert + 1].f.V = (u16)(res.y << 4);
		}

		maxp->x = (float)rr->z;
		maxp->y = (float)rr->w;
		maxt->x = (float)rr->z;
		maxt->y = (float)rr->w;
		in->z = rr->z;
		in->w = rr->w;

		RFRAME.FBW = 10;
	}

	/* A stipple pattern drawn to a frame buffer is the depth buffer of
	 * textures drawn over each other at slight offsets, the depth test
	 * picking the pixels. Those with mipmaps (16, 24 and 32-bit, up to
	 * 320 wide: Barnyard, Jurassic Park, Nicktoons Unite) draw their
	 * levels to the right of the base, which the texture cache cannot
	 * handle: drawn on the CPU. */
	if ((context->FRAME.PSM == PSMCT16S || context->FRAME.PSM <= PSMCT24) && context->FRAME.FBW <= 5)
	{
		gs_renderer_hw_sw_prim_render(r, true, false);
		*skip = 1;
		return true;
	}

	/* The pattern itself, needed on the CPU and the GPU */
	if (context->FRAME.FBW == 8 && r->gs.m_index.tail == 32 && r->gs.PRIM->TME && context->TEX0.TBW == 1)
	{
		gs_renderer_hw_sw_prim_render(r, false, false);
		return false;
	}

	return false;
}

static bool GSC_MetalGearSolid3(gs_renderer_hw* r, int* skip)
{
	/* A 256x224 Z24 copy from 0x2000 to 0x2080 (BW 8, half the screen)
	 * used as the depth buffer of the depth of field: colour left, depth
	 * right in one buffer, which the texture cache takes for one target.
	 * The copy's FBP moved to 0x2080 and its vertices back by the 256
	 * pixels instead. (Z24 frames are unlikely elsewhere.) */
	int w_sub;
	u32 w_sub_fp;
	u32 i;
	gs_recti* rr;

	(void)skip;

	if (RFPSM != PSMZ24 || RTPSM != PSMZ24 || !RTME)
		return false;

	/* Masked with AFAIL rather than ZMSK */
	if (!RZMSK)
	{
		u32 fm = 0, zm = 0;
		gs_draw_query q;

		if (!r->hw.m_cached_ctx.TEST.ATE)
			return false;
		q = gs_state_draw_query(&r->gs);
		if (!gs_draw_try_alpha_test(&q, &fm, &zm) || zm == 0)
			return false;
	}

	w_sub = (int)(RFBW / 2) * 64;
	w_sub_fp = (u32)w_sub << 4;
	r->hw.m_cached_ctx.FRAME.FBP += RFBW / 2;

	for (i = 0; i < r->gs.m_vertex.next; i++)
		r->gs.m_vertex.buff[i].f.XYZ.X = (u16)(r->gs.m_vertex.buff[i].f.XYZ.X - w_sub_fp);

	/* the scissor expands anyway; the draw rect moves */
	rr = V4I(r->gs.m_r);
	rr->x -= w_sub;
	rr->y -= w_sub;
	rr->z -= w_sub;
	rr->w -= w_sub;
	return true;
}

static bool GSC_BigMuthaTruckers(gs_renderer_hw* r, int* skip)
{
	/* The interlaced (half height) display buffer at 0x0 has its green
	 * pushed into its alpha for a depth effect, half the height at a
	 * time for want of memory: drawn whole as one texture shuffle */
	const GIFRegTEX0* Texture = &RTEX0;
	GIFRegTEX0 Frame;
	const gs_rectf* minp = V4F(r->gs.m_vt.m_min.p);
	const gs_rectf* maxp = V4F(r->gs.m_vt.m_max.p);
	const int frame_offset_pal = (int)gs_psm_end_block(0xa00, 10, PSMCT32, 640, 256) + 1;
	const int frame_offset_ntsc = (int)gs_psm_end_block(0xa00, 10, PSMCT32, 640, 224) + 1;
	int rect[4];

	(void)skip;

	memset(&Frame, 0, sizeof(Frame));
	Frame.TBW = RFRAME.FBW;
	Frame.TBP0 = RFBP;
	hw_rect(rect, (int)minp->x, (int)minp->y, (int)maxp->x, (int)maxp->y);

	if (RPRIM->TME && Frame.TBW == 10 && Texture->TBW == 10 && Texture->PSM == PSMCT16 &&
		((rect[3] == 512 && (int)Frame.TBP0 == frame_offset_pal) || ((int)Frame.TBP0 == frame_offset_ntsc && rect[3] == 448)))
	{
		/* 224 NTSC, 256 PAL: the bottom half */
		const size_t count = r->gs.m_vertex.next;
		union gs_vertex* v = &r->gs.m_vertex.buff[0];
		const u16 offset = (u16)((u16)rect[3] * 16);
		size_t i;

		for (i = 0; i < count; i++)
			v[i].f.XYZ.Y = (u16)(v[i].f.XYZ.Y + offset);

		V4F(r->gs.m_vt.m_min.p)->y += (float)rect[3];
		V4F(r->gs.m_vt.m_max.p)->y += (float)rect[3];
		r->hw.m_cached_ctx.FRAME.FBP = 0x50; /* 0xA00 >> 5 */
	}

	return true;
}

static bool OI_DBZBTGames(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, gs_tc_source* t)
{
	const gs_recti* rr = V4I(r->gs.m_r);

	(void)rt;
	(void)ds;

	if (t && t->m_from_target) /* no slow frame buffer readback */
		return true;

	/* 16x16 or 64x64 sprites only */
	if (!(rr->x == 0 && rr->y == 0 && ((rr->z == 16 && rr->w == 16) || (rr->z == 64 && rr->w == 64))))
		return true;

	if (!gs_renderer_hw_can_use_sw_sprite_render(r))
		return true;

	gs_renderer_hw_sw_sprite_render(r);

	return false; /* drawn */
}

static bool OI_RozenMaidenGebetGarden(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, gs_tc_source* t)
{
	(void)rt;
	(void)ds;
	(void)t;

	if (!RPRIM->TME)
	{
		const u32 FBP = RFBP;
		const u32 ZBP = RZBP;

		if (FBP == 0x008c0 && ZBP == 0x01a40)
		{
			/* A frame buffer clear (ATST fail, AFAIL Z only, the Z buffer
			 * pointing at the frame buffer) */
			GIFRegTEX0 TEX0;
			gs_tc_target* tmp_rt;

			memset(&TEX0, 0, sizeof(TEX0));
			TEX0.TBP0 = ZBP;
			TEX0.TBW = RFRAME.FBW;
			TEX0.PSM = RFRAME.PSM;

			tmp_rt = hw_lookup(r, &TEX0, gs_renderer_hw_target_size(r), GS_TC_RENDER_TARGET);
			if (tmp_rt)
			{
				hw_clear_color(tmp_rt->m_texture, 0);
				hw_target_drawn_valid(tmp_rt);
				tmp_rt->m_alpha_max = 0;
				tmp_rt->m_alpha_min = 0;
				tmp_rt->m_alpha_range = false;
			}

			return false;
		}
		else if (FBP == 0x00000 && RZBP == 0x01180)
		{
			/* A Z buffer clear, the frame buffer pointing at it */
			GIFRegTEX0 TEX0;
			gs_tc_target* tmp_ds;

			memset(&TEX0, 0, sizeof(TEX0));
			TEX0.TBP0 = FBP;
			TEX0.TBW = RFRAME.FBW;
			TEX0.PSM = RZBUF.PSM;

			tmp_ds = hw_lookup(r, &TEX0, gs_renderer_hw_target_size(r), GS_TC_DEPTH_STENCIL);
			if (tmp_ds)
				hw_clear_depth(tmp_ds->m_texture, 0.0f);

			return false;
		}
	}

	return true;
}

static bool OI_SonicUnleashed(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, gs_tc_source* t)
{
	/* The RG saved by a kind of texture shuffle (a copy here), the shadow
	 * computed in RG and saved in alpha by a shuffle, the RG restored */
	const GIFRegTEX0* Texture = &RTEX0;
	GIFRegTEX0 Frame;
	gs_tc_target* src;
	gs_point src_size;
	gs_point rt_size;
	gs_point copy_size;
	gs_rectf sRect;
	gs_rectf dRect;

	(void)ds;
	(void)t;

	memset(&Frame, 0, sizeof(Frame));
	Frame.TBW = RFRAME.FBW;
	Frame.TBP0 = RFBP;
	Frame.PSM = RFRAME.PSM;

	if ((!rt) || (!RPRIM->TME) || (gs_psm[Texture->PSM].bpp != 16) || (gs_psm[Frame.PSM].bpp != 16) ||
		(Texture->TBP0 == Frame.TBP0) || (Frame.TBW != 16 && Texture->TBW != 16))
	{
		return true;
	}

	/* the draw replaced by a copy */
	src = hw_lookup(r, Texture, hw_point(1, 1), GS_TC_RENDER_TARGET);
	if (!src)
		return true;

	src_size = hw_point(((gs_texture*)src->m_texture)->m_size.x, ((gs_texture*)src->m_texture)->m_size.y);
	rt_size = hw_point(((gs_texture*)rt)->m_size.x, ((gs_texture*)rt)->m_size.y);

	/* a texture shuffle split horizontally rather than vertically */
	if (rt_size.x < src_size.x || rt_size.y < src_size.y)
	{
		gs_tc_target* rt_again = gs_tc_lookup_target(&Frame, src_size, src->m_scale, GS_TC_RENDER_TARGET);
		if (rt_again &&
			(rt_again->m_unscaled_size.x < src->m_unscaled_size.x || rt_again->m_unscaled_size.y < src->m_unscaled_size.y))
		{
			const gs_point new_size = hw_point(hw_max(rt_again->m_unscaled_size.x, src->m_unscaled_size.x),
				hw_max(rt_again->m_unscaled_size.y, src->m_unscaled_size.y));
			const int scale = (int)src->m_scale;
			int drawn[4];

			gs_tc_target_resize_texture(rt_again, new_size.x, new_size.y);
			rt = rt_again->m_texture;
			rt_size = hw_point(new_size.x * scale, new_size.y * scale);
			hw_rect(drawn, 0, 0, new_size.x, new_size.y);
			gs_tc_target_update_drawn(rt_again, drawn, true);
		}
	}

	copy_size = hw_point(hw_min(rt_size.x, src_size.x), hw_min(rt_size.y, src_size.y));

	sRect.x = 0.0f;
	sRect.y = 0.0f;
	sRect.z = (float)copy_size.x / (float)src_size.x;
	sRect.w = (float)copy_size.y / (float)src_size.y;
	dRect.x = 0.0f;
	dRect.y = 0.0f;
	dRect.z = (float)copy_size.x;
	dRect.w = (float)copy_size.y;

	g_gs_device_c->m_ops->stretch_rect_mask(g_gs_device_c, (gs_texture*)src->m_texture, &sRect, (gs_texture*)rt,
		&dRect, true, true, true, false, GS_SHADER_CONVERT_COPY);

	return false;
}

static bool OI_ArTonelico2(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, gs_tc_source* t)
{
	/* The world map's clipping: a sprite clears the Z buffer, 10 pages
	 * wide and 640x448 at 16 bits (70 pages), which the draws after it
	 * read 6 pages wide (384x746). The whole of it cleared. */
	const union gs_vertex* v = &r->gs.m_vertex.buff[0];

	(void)rt;
	(void)t;

	if (ds && r->gs.m_vertex.next == 2 && !RPRIM->TME && RFRAME.FBW == 10 && v->f.XYZ.Z == 0 &&
		RTEST.ZTST == ZTST_ALWAYS)
	{
		hw_clear_depth(ds, 0.0f);
	}

	return true;
}

static bool GSC_Battlefield2(gs_renderer_hw* r, int* skip)
{
	if (*skip == 0)
	{
		if (RZBP >= RFBP && RFBP >= 0x2000 && RZBP >= 0x2700 && ((RZBP - RFBP) == 0x700))
		{
			GIFRegTEX0 TEX0;
			gs_tc_target* dst;

			*skip = 7;

			memset(&TEX0, 0, sizeof(TEX0));
			TEX0.TBP0 = RFBP;
			TEX0.TBW = 8;
			dst = hw_lookup(r, &TEX0, gs_renderer_hw_target_size(r), GS_TC_DEPTH_STENCIL);
			if (dst)
				hw_clear_depth(dst->m_texture, 0.0f);
		}
	}

	return true;
}

static bool OI_Battlefield2(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, gs_tc_source* t)
{
	(void)ds;

	if (!RPRIM->TME || RFBP > 0xD00 || RTEX0.TBP0 > 0x1D00)
		return true;

	if (rt && t && RFBP == 0 && RTEX0.TBP0 == 0x1000)
	{
		const gs_texture* d = (const gs_texture*)rt;
		const gs_texture* s = (const gs_texture*)t->m_texture;
		gs_recti rc;

		rc.x = 0;
		rc.y = 0;
		rc.z = hw_min(d->m_size.x, s->m_size.x);
		rc.w = hw_min(d->m_size.y, s->m_size.y);
		g_gs_device_c->m_ops->copy_rect(g_gs_device_c, (gs_texture*)t->m_texture, (gs_texture*)rt, &rc, 0, 0);
	}

	gs_tc_invalidate_temporary_source();
	return false;
}

/* -------------------------------------------------------------------------- */
/* Moves: the transfer's registers                                           */
/* -------------------------------------------------------------------------- */

#define RSBP r->gs.m_env.BITBLTBUF.SBP
#define RSBW r->gs.m_env.BITBLTBUF.SBW
#define RSPSM r->gs.m_env.BITBLTBUF.SPSM
#define RDBP r->gs.m_env.BITBLTBUF.DBP
#define RDBW r->gs.m_env.BITBLTBUF.DBW
#define RDPSM r->gs.m_env.BITBLTBUF.DPSM
#define RWIDTH r->gs.m_env.TRXREG.RRW
#define RHEIGHT r->gs.m_env.TRXREG.RRH

/* A move's source target, which must exist, and its destination, made
 * when missing unless req_target */
static bool GetMoveTargetPair(gs_renderer_hw* r, gs_tc_target** src, const GIFRegTEX0* src_desc, gs_tc_target** dst,
	const GIFRegTEX0* dst_desc, bool req_target, bool preserve_target)
{
	const int src_type = gs_psm[src_desc->PSM].depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
	const int dst_type = gs_psm[dst_desc->PSM].depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
	gs_tc_target* tsrc = hw_lookup(r, src_desc, hw_point(1, 1), src_type);
	gs_tc_target* tdst;
	int rc[4];

	if (!tsrc)
		return false;

	hw_rect(rc, 0, 0, tsrc->m_unscaled_size.x, tsrc->m_unscaled_size.y);
	tdst = gs_tc_lookup_target_ex(dst_desc, tsrc->m_unscaled_size, tsrc->m_scale, dst_type, true, 0, false, false,
		preserve_target, preserve_target, rc);
	if (!tdst)
	{
		if (req_target)
			return false;

		tdst = gs_tc_create_target(dst_desc, tsrc->m_unscaled_size, tsrc->m_unscaled_size, tsrc->m_scale, dst_type,
			true, 0, false, false, true, rc);
		if (!tdst)
			return false;
	}

	if (!preserve_target)
	{
		gs_tc_invalidate_video_mem_type(
			(dst_type == GS_TC_RENDER_TARGET) ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET, dst_desc->TBP0);

		tdst->m_dirty.count = 0;
	}
	else
	{
		gs_tc_target_update(tdst, false);
	}

	*src = tsrc;
	*dst = tdst;

	hw_target_drawn_valid(tdst);

	return true;
}

static int s_last_hacked_move_n = 0;

static bool MV_Growlanser(gs_renderer_hw* r)
{
	/* Precomputed backgrounds and depth, a page at a time drawn to FBP 0
	 * and moved a quarter page at a time to 0x1C00 in C32. The moves
	 * would read back, lose the upscale, and leave the depth target
	 * cleared (depth is not preloaded): the first prefills it at 0x1C00
	 * as Z32 and the rest are skipped. */
	gs_tc_target* src;
	gs_tc_target* dst;
	GIFRegTEX0 sdesc;
	GIFRegTEX0 ddesc;
	int rc[4];
	gs_rectf sRect;
	gs_rectf dRect;
	float sw, sh;

	/* 32x16 moves in C32 only */
	if (RWIDTH != 32 || RHEIGHT != 16 || RSPSM != PSMCT32 || RDPSM != PSMCT32)
		return false;

	/* they all fall between two draws */
	if (gs_state_n == s_last_hacked_move_n)
		return true;

	sdesc = hw_tex0(RSBP, RSBW, RSPSM);
	ddesc = hw_tex0(RDBP, RDBW, PSMZ32);
	if (!GetMoveTargetPair(r, &src, &sdesc, &dst, &ddesc, false, false))
		return false;

	hw_rect(rc, 0, 0, hw_min(src->m_unscaled_size.x, dst->m_unscaled_size.x),
		hw_min(src->m_unscaled_size.y, dst->m_unscaled_size.y));
	dst->m_TEX0.TBW = src->m_TEX0.TBW;
	gs_tc_target_update_validity(dst, rc, true);

	sw = (float)src->m_unscaled_size.x;
	sh = (float)src->m_unscaled_size.y;
	sRect.x = (float)rc[0] / sw;
	sRect.y = (float)rc[1] / sh;
	sRect.z = (float)rc[2] / sw;
	sRect.w = (float)rc[3] / sh;
	dRect.x = (float)rc[0] * dst->m_scale;
	dRect.y = (float)rc[1] * dst->m_scale;
	dRect.z = (float)rc[2] * dst->m_scale;
	dRect.w = (float)rc[3] * dst->m_scale;

	g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, (gs_texture*)src->m_texture, &sRect,
		(gs_texture*)dst->m_texture, &dRect, GS_SHADER_CONVERT_RGBA8_TO_FLOAT32, false);

	s_last_hacked_move_n = gs_state_n;
	return true;
}

/* -------------------------------------------------------------------------- */
/* The tables the game database names them in                               */
/* -------------------------------------------------------------------------- */

typedef struct hw_skip_entry
{
	const char* name;
	gs_hw_skip_fn ptr;
} hw_skip_entry;

typedef struct hw_before_draw_entry
{
	const char* name;
	gs_hw_before_draw_fn ptr;
} hw_before_draw_entry;

typedef struct hw_move_entry
{
	const char* name;
	gs_hw_move_fn ptr;
} hw_move_entry;

#define CRC_F(name) { #name, name }

static const hw_skip_entry s_get_skip_count_functions[] = {
	CRC_F(GSC_Manhunt2),
	CRC_F(GSC_MidnightClub3),
	CRC_F(GSC_SacredBlaze),
	CRC_F(GSC_SandGrainGames),
	CRC_F(GSC_Simple2000Vol114),
	CRC_F(GSC_DTGames),
	CRC_F(GSC_TalesOfLegendia),
	CRC_F(GSC_TalesofSymphonia),
	CRC_F(GSC_UrbanReign),
	CRC_F(GSC_BlueTongueGames),
	CRC_F(GSC_Battlefield2),
	CRC_F(GSC_NFSUndercover),
	CRC_F(GSC_MetalGearSolid3),

	/* Channel effect */
	CRC_F(GSC_GiTS),

	/* Texture shuffle */
	CRC_F(GSC_BigMuthaTruckers),

	/* Upscaling */
	CRC_F(GSC_UltramanFightingEvolution),
};

static const hw_before_draw_entry s_before_draw_functions[] = {
	CRC_F(OI_DBZBTGames),
	CRC_F(OI_RozenMaidenGebetGarden),
	CRC_F(OI_SonicUnleashed),
	CRC_F(OI_ArTonelico2),
	CRC_F(OI_Battlefield2),
};

static const hw_move_entry s_move_handler_functions[] = {
	CRC_F(MV_Growlanser),
};

#undef CRC_F

static bool hw_name_is(const char* candidate, const char* name, size_t length)
{
	return strlen(candidate) == length && memcmp(candidate, name, length) == 0;
}

s16 GSLookupGetSkipCountFunctionId(const char* name, size_t length)
{
	u32 i;
	for (i = 0; i < C89_ARRAY_SIZE(s_get_skip_count_functions); i++)
	{
		if (hw_name_is(s_get_skip_count_functions[i].name, name, length))
			return (s16)i;
	}

	return -1;
}

s16 GSLookupBeforeDrawFunctionId(const char* name, size_t length)
{
	u32 i;
	for (i = 0; i < C89_ARRAY_SIZE(s_before_draw_functions); i++)
	{
		if (hw_name_is(s_before_draw_functions[i].name, name, length))
			return (s16)i;
	}

	return -1;
}

s16 GSLookupMoveHandlerFunctionId(const char* name, size_t length)
{
	u32 i;
	for (i = 0; i < C89_ARRAY_SIZE(s_move_handler_functions); i++)
	{
		if (hw_name_is(s_move_handler_functions[i].name, name, length))
			return (s16)i;
	}

	return -1;
}

void gs_renderer_hw_update_render_fixes(gs_renderer_hw* r)
{
	r->gs.m_nativeres = (GSConfig.UpscaleMultiplier == 1.0f);
	s_nativeres = r->gs.m_nativeres;

	r->hw.m_gsc = NULL;
	r->hw.m_oi = NULL;

	if (!GSConfig.UserHacks_DisableRenderFixes)
	{
		if (GSConfig.GetSkipCountFunctionId >= 0 &&
			(size_t)GSConfig.GetSkipCountFunctionId < C89_ARRAY_SIZE(s_get_skip_count_functions))
		{
			r->hw.m_gsc = s_get_skip_count_functions[GSConfig.GetSkipCountFunctionId].ptr;
		}

		if (GSConfig.BeforeDrawFunctionId >= 0 &&
			(size_t)GSConfig.BeforeDrawFunctionId < C89_ARRAY_SIZE(s_before_draw_functions))
		{
			r->hw.m_oi = s_before_draw_functions[GSConfig.BeforeDrawFunctionId].ptr;
		}

		if (GSConfig.MoveHandlerFunctionId >= 0 &&
			(size_t)GSConfig.MoveHandlerFunctionId < C89_ARRAY_SIZE(s_move_handler_functions))
		{
			r->hw.m_mv = s_move_handler_functions[GSConfig.MoveHandlerFunctionId].ptr;
		}
	}
}

bool gs_renderer_hw_is_bad_frame(gs_renderer_hw* r)
{
	gs_hw_state* hw = &r->hw;

	if (hw->m_gsc)
	{
		if (!hw->m_gsc(r, &hw->m_skip))
			return false;
	}

	if (hw->m_skip == 0 && GSConfig.SkipDrawEnd > 0)
	{
		if (r->gs.PRIM->TME)
		{
			/* depth textures (Bully, MGS3 S1 intro, Front Mission 5), and
			 * post processing reading its own frame */
			const gs_drawing_context* ctx = r->gs.m_context;
			if (gs_psm[ctx->TEX0.PSM].depth ||
				gs_util_has_shared_bits_bp((u32)ctx->FRAME.FBP << 5, ctx->FRAME.PSM, ctx->TEX0.TBP0, ctx->TEX0.PSM))
			{
				hw->m_skip_offset = GSConfig.SkipDrawStart;
				hw->m_skip = GSConfig.SkipDrawEnd;
			}
		}
	}

	if (hw->m_skip > 0)
	{
		hw->m_skip--;

		if (hw->m_skip_offset > 1)
			hw->m_skip_offset--;
		else
			return true;
	}

	return false;
}
