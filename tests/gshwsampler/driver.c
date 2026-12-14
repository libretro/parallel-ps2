/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWSampler.c against the C++ it replaces (reference.cpp). A
 * draw's texture is set up for sampling: a target's, a depth buffer's or
 * one of its own, from a target or not, with a palette or not, a region
 * or not, the texture the target or the depth buffer being drawn or not.
 * The hazards are steered through each of their ways (read in place, as
 * runs, the depth buffer read, a copy of what is read or of the whole, a
 * copy that cannot be made, a read outside the target), and the sampler
 * through every clamp, shuffle, palette, depth, filter, mipmap and
 * half-pixel mode. Both sides take the same call from the same state; the
 * draw config each leaves, the copy made and the runs' copy, the texture's
 * mipmap flag and every call made into the device and the renderer must
 * match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS.h"
#include "GS/GSDrawQuery.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureBase.h"
#include "GS/Renderers/Common/GSTextureFormat.h"

void ref_emulate_texture_sampler(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_target* ds, gs_tc_source* tex,
	const gs_tex_minmax* tmm, GS_TC_TEX** src_copy);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
gs_device* g_gs_device_c;
static void RETRO_CALLCONV hws_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hws_log;

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }
static float rnd_f(float lo, float hi) { return lo + (hi - lo) * (float)rnd_n(1u << 16) / 65536.0f; }

/* rt, ds, its own, a palette, the copy made, a copy left from before */
#define HWS_NTEX 6
#define HWS_NTGT 3
typedef struct hws_side
{
	gs_renderer_hw* r;
	gs_device* dev;
	gs_texture* tex[HWS_NTEX];
	gs_tc_target* tgt[HWS_NTGT]; /* rt, ds, another */
	gs_tc_source* src;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
} hws_side;
static hws_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static bool s_tex_is_fb, s_magnifies, s_sample_map, s_mipmap_draw, s_copy_made;
static float s_realign[4];

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hhf(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	hh(u);
}
static u32 hws_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWS_NTEX; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hws_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < HWS_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}

/* The renderer's, the draw's and the device's, as stand-ins */
bool gs_hw_can_use_tex_is_fb(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex, const gs_tex_minmax* tmm)
{
	hh(1u);
	hh(r == s_side[s_cur].r);
	hh(hws_tgt_id(rt));
	hh(tex == s_side[s_cur].src);
	hh((u32)tmm->coverage.x);
	hh((u32)tmm->coverage.y);
	hh((u32)tmm->coverage.z);
	hh((u32)tmm->coverage.w);
	hh(tmm->uses_boundary);
	return s_tex_is_fb;
}
bool gs_hw_magnifies_texture(const gs_renderer_hw* r)
{
	hh(2u);
	hh(r == s_side[s_cur].r);
	return s_magnifies;
}
bool gs_hw_is_sample_map_draw(gs_renderer_hw* r, const gs_tc_source* tex)
{
	hh(3u);
	hh(r == s_side[s_cur].r);
	hh(tex == s_side[s_cur].src);
	return s_sample_map;
}
void gs_hw_realign_target_texture_coordinate(gs_renderer_hw* r, const gs_tc_source* tex, float half_offset[4])
{
	hh(4u);
	hh(r == s_side[s_cur].r);
	hh(tex == s_side[s_cur].src);
	memcpy(half_offset, s_realign, sizeof(s_realign));
}
void gs_hw_handle_manual_deswizzle(gs_renderer_hw* r)
{
	hh(5u);
	hh(r == s_side[s_cur].r);
}
bool gs_draw_is_mipmap_draw(const gs_draw_query* q)
{
	hh(6u);
	hh(q->prim == s_side[s_cur].prim);
	hh((u32)q->index_count);
	return s_mipmap_draw;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	hh(7u);
	hh(dev == s_side[s_cur].dev);
	hh(hws_tex_id(t));
}
static gs_texture* hws_create(gs_device* dev, u32 kind, int w, int h, unsigned format, bool clear)
{
	hh(kind);
	hh(dev == s_side[s_cur].dev);
	hh((u32)w);
	hh((u32)h);
	hh(format);
	hh(clear);
	return s_copy_made ? s_side[s_cur].tex[4] : NULL;
}
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return hws_create(dev, 8u, w, h, format, clear);
}
gs_texture* gs_device_create_depth_stencil(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return hws_create(dev, 9u, w, h, format, clear);
}
static void hws_stretch_rect(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex, const gs_rectf* dRect,
	int shader, bool linear)
{
	hh(10u);
	hh(dev == s_side[s_cur].dev);
	hh(hws_tex_id(sTex));
	hh(hws_tex_id(dTex));
	hhf(sRect->x);
	hhf(sRect->y);
	hhf(sRect->z);
	hhf(sRect->w);
	hhf(dRect->x);
	hhf(dRect->y);
	hhf(dRect->z);
	hhf(dRect->w);
	hh((u32)shader);
	hh(linear);
}
static void hws_generate_mipmap(gs_texture* t)
{
	hh(11u);
	hh(hws_tex_id(t));
}
/* (GSTCSurface.c's: the region's size and rect) */
void gs_tc_region_size(gs_tc_region r, int tw, int th, int out[2])
{
	out[0] = gs_tc_region_has_x(r) ? gs_tc_region_max_x(r) - gs_tc_region_min_x(r) : tw;
	out[1] = gs_tc_region_has_y(r) ? gs_tc_region_max_y(r) - gs_tc_region_min_y(r) : th;
}
void gs_tc_region_rect(gs_tc_region r, int tw, int th, int out[4])
{
	out[0] = gs_tc_region_has_x(r) ? gs_tc_region_min_x(r) : 0;
	out[1] = gs_tc_region_has_y(r) ? gs_tc_region_min_y(r) : 0;
	out[2] = gs_tc_region_has_x(r) ? gs_tc_region_max_x(r) : tw;
	out[3] = gs_tc_region_has_y(r) ? gs_tc_region_max_y(r) : th;
}

static struct gs_device_ops s_dev_ops;
static gs_texture_ops s_tex_ops[2]; /* with a mipmap generator, without */

static void* hws_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

/* A draw config, its pointers as which they are */
static void hws_conf_of(gs_hw_draw_config* out, const gs_hw_draw_config* c)
{
	memcpy(out, c, sizeof(*out));
	out->rt = (gs_texture*)(size_t)hws_tex_id(c->rt);
	out->ds = (gs_texture*)(size_t)hws_tex_id(c->ds);
	out->tex = (gs_texture*)(size_t)hws_tex_id(c->tex);
	out->pal = (gs_texture*)(size_t)hws_tex_id(c->pal);
	out->verts = NULL;
	out->indices = NULL;
	out->drawlist = NULL;
}

/* A region on one axis of a texture that size, or none */
static int hws_region_edge(int size) { return (int)rnd_n((u32)size + 16u) - 8; }

static const u8 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32, PSMZ24,
	PSMZ16, PSMZ16S};
static u8 hws_psm(void) { return s_psms[rnd_n(sizeof(s_psms))]; }

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static gs_hw_draw_config conf0;
	u32 seed, i, fails = 0, calls = 0, fb = 0, runs = 0, depth_read = 0, copies = 0, region_copies = 0, failed = 0,
		 manual = 0, autolod = 0, taps = 0, smap = 0, clamps = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_dev_ops.stretch_rect = hws_stretch_rect;
	s_tex_ops[0].generate_mipmap = hws_generate_mipmap;
	for (k = 0; k < 2; k++)
	{
		hws_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hws_alloc(sizeof(gs_renderer_hw));
		s->dev = (gs_device*)hws_alloc(sizeof(gs_device));
		s->dev->m_ops = &s_dev_ops;
		for (i = 0; i < HWS_NTEX; i++)
			s->tex[i] = (gs_texture*)hws_alloc(sizeof(gs_texture));
		for (i = 0; i < HWS_NTGT; i++)
			s->tgt[i] = (gs_tc_target*)hws_alloc(sizeof(gs_tc_target));
		s->src = (gs_tc_source*)hws_alloc(sizeof(gs_tc_source));
		s->ctx = (gs_drawing_context*)hws_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hws_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hws_alloc(sizeof(GSDrawingEnvironment));
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_device_features feat;
		gs_point tsize[HWS_NTGT];
		float tscale[HWS_NTGT];
		u32 tblock[HWS_NTGT];
		u8 ttype[HWS_NTEX], tfmt[HWS_NTEX], tmipgen[HWS_NTEX], tmiplv[HWS_NTEX], tops[HWS_NTEX];
		bool has_rt, has_ds, steer_runs, rt_alpha[HWS_NTGT];
		int tex_kind, from_kind, pal_kind, copy0_kind;
		gs_tc_region region;
		gs_tex_minmax tmm;
		GIFRegTEX0 s_TEX0, ctx_TEX0, ft_TEX0;
		GIFRegCLAMP CLAMP;
		GIFRegTEST TEST;
		GIFRegZBUF ZBUF;
		GIFRegFRAME FRAME;
		GIFRegTEX1 TEX1;
		GIFRegPRIM PRIM;
		GIFRegTEXA TEXA;
		gs_point src_usize, lod;
		float src_scale, tcx, tcy;
		bool src_target, src_direct, src_32, src_scaled_indexed;
		bool channel_shuffle, downscale, af_skipped, feedback_ok, snapped, field_rows, tco;
		u32 af_seg, overlap, filter, eq, minc, primclass, tail, vm_bytes, ts_type;
		struct
		{
			gs_hw_draw_config conf;
			u32 copy;
			gs_hw_runs_copy rc;
			bool direct;
			gs_point rsz;
			float rsc;
			bool mipgen[HWS_NTEX];
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the device, its textures, the targets */
		memset(&feat, 0, sizeof(feat));
		feat.broken_point_sampler = rnd_n(2);
		feat.texture_feedback = rnd_n(2);
		feat.test_and_sample_depth = rnd_n(2);
		feat.texture_barrier = rnd_n(2);
		has_rt = rnd_n(5) != 0;
		has_ds = !has_rt || rnd_n(2) != 0;
		for (i = 0; i < HWS_NTGT; i++)
		{
			const u32 sz = rnd_n(4);
			tsize[i].x = sz == 0 ? 1 + (int)rnd_n(16) : 1 + (int)rnd_n(1024);
			tsize[i].y = sz == 0 ? 1 + (int)rnd_n(16) : 1 + (int)rnd_n(1024);
			tscale[i] = rnd_n(3) == 0 ? 1.0f : rnd_n(2) ? (float)(2 + rnd_n(3)) : rnd_f(0.5f, 4.0f);
			tblock[i] = rnd_n(0x4000);
			rt_alpha[i] = rnd_n(3) == 0;
		}
		for (i = 0; i < HWS_NTEX; i++)
		{
			ttype[i] = (u8)(i == 1 ? (rnd_n(4) ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET) : i == 0 ? GS_TEXTYPE_RENDER_TARGET
				: rnd_n(4) == 0 ? GS_TEXTYPE_DEPTH_STENCIL : rnd_n(2) ? GS_TEXTYPE_TEXTURE : GS_TEXTYPE_RENDER_TARGET);
			tfmt[i] = (u8)(rnd_n(3) == 0 ? GS_TEX_UNORM8 : rnd_n(8) == 0 ? GS_TEX_BC1 + rnd_n(4) : 1 + rnd_n(4));
			tmipgen[i] = (u8)rnd_n(2);
			tmiplv[i] = (u8)rnd_n(4);
			tops[i] = (u8)rnd_n(2);
		}
		/* what the draw reads: the rt's texture, the ds's, its own */
		tex_kind = (int)rnd_n(3);
		if (tex_kind == 0 && !has_rt)
			tex_kind = 1;
		if (tex_kind == 1 && !has_ds)
			tex_kind = 2;
		/* the target it came from: the rt, the ds, another */
		from_kind = (int)rnd_n(3);
		pal_kind = (int)rnd_n(3); /* none, a palette, none */
		copy0_kind = (int)rnd_n(2); /* no copy before, one */

		/* the source */
		region.bits = 0;
		src_usize.x = 1 + (int)rnd_n(1024);
		src_usize.y = 1 + (int)rnd_n(1024);
		if (tex_kind < 2 && rnd_n(2))
			src_usize = tsize[tex_kind];
		if (rnd_n(2))
			gs_tc_region_set_x(&region, hws_region_edge(src_usize.x / 2), hws_region_edge(src_usize.x));
		if (rnd_n(2))
			gs_tc_region_set_y(&region, hws_region_edge(src_usize.y / 2), hws_region_edge(src_usize.y));
		src_scale = rnd_n(2) ? tscale[from_kind] : rnd_n(2) ? 1.0f : rnd_f(0.5f, 4.0f);
		src_target = rnd_n(3) != 0;
		src_direct = rnd_n(2) != 0;
		src_32 = rnd_n(2) != 0;
		src_scaled_indexed = rnd_n(3) == 0;
		memset(&s_TEX0, 0, sizeof(s_TEX0));
		memset(&ctx_TEX0, 0, sizeof(ctx_TEX0));
		memset(&ft_TEX0, 0, sizeof(ft_TEX0));
		s_TEX0.PSM = hws_psm();
		s_TEX0.TW = rnd_n(11);
		s_TEX0.TH = rnd_n(11);
		ctx_TEX0.PSM = rnd_n(2) ? s_TEX0.PSM : hws_psm();
		ctx_TEX0.CPSM = rnd_n(2) ? PSMCT32 : rnd_n(2) ? PSMCT16 : PSMCT24;
		ctx_TEX0.TW = rnd_n(2) ? s_TEX0.TW : rnd_n(11);
		ctx_TEX0.TH = rnd_n(2) ? s_TEX0.TH : rnd_n(11);
		ctx_TEX0.TCC = rnd_n(2);
		ctx_TEX0.TFX = rnd_n(4);
		ft_TEX0.PSM = hws_psm();

		/* the registers */
		memset(&CLAMP, 0, sizeof(CLAMP));
		CLAMP.WMS = rnd_n(4);
		CLAMP.WMT = rnd_n(4);
		CLAMP.MINU = rnd_n(3) == 0 ? 0 : rnd_n(1024);
		CLAMP.MAXU = rnd_n(3) == 0 ? (1u << ctx_TEX0.TW) - 1u + rnd_n(2) : rnd_n(1024);
		CLAMP.MINV = rnd_n(3) == 0 ? 0 : rnd_n(1024);
		CLAMP.MAXV = rnd_n(3) == 0 ? (1u << ctx_TEX0.TH) - 1u + rnd_n(2) : rnd_n(1024);
		if (rnd_n(4) == 0)
		{
			/* a repeat the texture's size */
			CLAMP.MAXU = 0;
			CLAMP.MINU = (1u << ctx_TEX0.TW) - 1u;
		}
		if (rnd_n(4) == 0)
		{
			CLAMP.MAXV = 0;
			CLAMP.MINV = (1u << ctx_TEX0.TH) - 1u;
		}
		memset(&TEST, 0, sizeof(TEST));
		TEST.ZTST = rnd_n(4);
		memset(&ZBUF, 0, sizeof(ZBUF));
		ZBUF.ZMSK = rnd_n(2);
		ZBUF.ZBP = rnd_n(512);
		ZBUF.PSM = rnd_n(4);
		memset(&FRAME, 0, sizeof(FRAME));
		FRAME.FBP = rnd_n(2) ? ZBUF.ZBP : rnd_n(512);
		memset(&TEX1, 0, sizeof(TEX1));
		TEX1.MXL = rnd_n(7);
		TEX1.MMIN = rnd_n(8);
		TEX1.LCM = rnd_n(2);
		TEX1.L = rnd_n(4);
		TEX1.K = rnd_n(4096);
		memset(&PRIM, 0, sizeof(PRIM));
		PRIM.FST = rnd_n(2);
		PRIM.TME = rnd_n(2);
		memset(&TEXA, 0, sizeof(TEXA));
		TEXA.TA0 = rnd_n(256);
		TEXA.AEM = rnd_n(2);
		TEXA.TA1 = rnd_n(256);
		memset(&tmm, 0, sizeof(tmm));
		steer_runs = has_rt && rnd_n(4) == 0;
		if (steer_runs)
		{
			/* a batch read as runs: the texture the target's, every texel
			 * read inside both */
			tex_kind = 0;
			region.bits = 0;
		}
		if (steer_runs && rnd_n(4) != 0)
		{
			const int lx = (1 << ctx_TEX0.TW) < tsize[0].x ? (1 << ctx_TEX0.TW) : tsize[0].x;
			const int ly = (1 << ctx_TEX0.TH) < tsize[0].y ? (1 << ctx_TEX0.TH) : tsize[0].y;
			tmm.coverage.x = (int)rnd_n((u32)lx / 2u + 1u);
			tmm.coverage.y = (int)rnd_n((u32)ly / 2u + 1u);
			tmm.coverage.z = tmm.coverage.x + (int)rnd_n((u32)(lx - tmm.coverage.x) + 1u);
			tmm.coverage.w = tmm.coverage.y + (int)rnd_n((u32)(ly - tmm.coverage.y) + 1u);
			tmm.uses_boundary = (u8)rnd_n(16);
		}
		else
		{
			const int cw = tex_kind < 2 ? tsize[tex_kind].x : src_usize.x;
			const int ch = tex_kind < 2 ? tsize[tex_kind].y : src_usize.y;
			tmm.coverage.x = (int)rnd_n((u32)cw + 4u) - 2;
			tmm.coverage.y = (int)rnd_n((u32)ch + 4u) - 2;
			tmm.coverage.z = rnd_n(4) == 0 ? tmm.coverage.x : tmm.coverage.x + (int)rnd_n((u32)cw + 4u);
			tmm.coverage.w = rnd_n(4) == 0 ? tmm.coverage.y + (int)rnd_n(2) : tmm.coverage.y + (int)rnd_n((u32)ch + 4u);
			tmm.uses_boundary = (u8)rnd_n(16);
		}

		/* the state */
		channel_shuffle = rnd_n(4) == 0;
		downscale = rnd_n(6) == 0;
		af_skipped = rnd_n(3) == 0;
		feedback_ok = rnd_n(2) != 0;
		af_seg = rnd_n(2) && !steer_runs ? 0 : 1 + rnd_n(8);
		if (steer_runs)
		{
			feat.texture_feedback = rnd_n(4) != 0;
			channel_shuffle = rnd_n(6) == 0;
			downscale = rnd_n(6) == 0;
		}
		overlap = rnd_n(3);
		filter = rnd_n(16);
		eq = rnd_n(2) ? (rnd() & ~0xFFFFu) | 0xFFFFu : rnd();
		minc = rnd_n(2) ? 128 : rnd_n(256);
		primclass = rnd_n(2) ? GS_SPRITE_CLASS : rnd_n(4);
		tail = rnd_n(9);
		vm_bytes = rnd_n(2) ? 4u << 20 : 8u << 20;
		ts_type = rnd_n(2) || (steer_runs && rnd_n(4)) ? 0 : rnd_n(4);
		snapped = rnd_n(2) != 0;
		field_rows = rnd_n(2) != 0;
		tco = rnd_n(2) != 0;
		tcx = rnd_n(2) ? 0.0f : rnd_f(-2.0f, 0.0f);
		tcy = rnd_n(2) ? 0.0f : rnd_f(-2.0f, 0.0f);
		lod.x = (int)rnd_n(7);
		lod.y = (int)rnd_n(7);

		/* the settings */
		GSConfig.UserHacks_HalfPixelOffset = (int)rnd_n(5);
		GSConfig.TriFilter = (int)rnd_n(4) - 1;
		GSConfig.HWMipmapMode = (int)rnd_n(4);
		GSConfig.PGSDisableMipmaps = rnd_n(3) == 0;
		GSConfig.GPUPaletteConversion = rnd_n(2) != 0;

		/* the answers */
		s_tex_is_fb = rnd_n(3) == 0 && !(steer_runs && rnd_n(4));
		if (steer_runs && rnd_n(4))
			af_skipped = false;
		s_magnifies = rnd_n(2) != 0;
		s_sample_map = rnd_n(3) == 0;
		s_mipmap_draw = rnd_n(3) == 0;
		s_copy_made = rnd_n(8) != 0;
		for (i = 0; i < 4; i++)
			s_realign[i] = rnd_f(-1.0f, 1.0f);

		memset(&conf0, 0, sizeof(conf0));
		for (i = 0; i < sizeof(conf0); i += 3)
			((u8*)&conf0)[i] = (u8)rnd();
		conf0.ps.shuffle = rnd_n(4) == 0;
		conf0.ps.tex_is_fb = 0;
		conf0.ps.depth_fmt = 0;

		for (k = 0; k < 2; k++)
		{
			hws_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_tc_source* const src = s->src;
			GS_TC_TEX* copy;

			s->dev->m_features = feat;
			g_gs_device_c = s->dev;
			for (i = 0; i < HWS_NTEX; i++)
			{
				gs_texture* const t = s->tex[i];
				t->m_type = ttype[i];
				t->m_format = tfmt[i];
				t->m_needs_mipmaps_generated = tmipgen[i];
				t->m_mipmap_levels = tmiplv[i];
				t->m_ops = &s_tex_ops[tops[i]];
			}
			for (i = 0; i < HWS_NTGT; i++)
			{
				gs_tc_target* const t = s->tgt[i];
				t->m_texture = (GS_TC_TEX*)s->tex[i == 2 ? 2 : i];
				t->m_unscaled_size = tsize[i];
				t->m_scale = tscale[i];
				t->m_base_block = tblock[i];
				t->m_rt_alpha_scale = rt_alpha[i];
			}
			memset(src, 0, sizeof(*src));
			src->m_texture = (GS_TC_TEX*)s->tex[tex_kind];
			src->m_palette = pal_kind == 1 ? (GS_TC_TEX*)s->tex[3] : NULL;
			src->m_region = region;
			src->m_unscaled_size = src_usize;
			src->m_scale = src_scale;
			src->m_TEX0 = s_TEX0;
			src->m_32_bits_fmt = src_32;
			src->m_target = src_target;
			src->m_target_direct = src_direct;
			src->m_scaled_indexed = src_scaled_indexed;
			src->m_from_target = s->tgt[from_kind];
			src->m_from_target_TEX0 = ft_TEX0;

			s->ctx->TEX1 = TEX1;
			*s->prim = PRIM;
			s->env->TEXA = TEXA;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			r->gs.m_draw_env = s->env;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_downscale_source = downscale;
			r->gs.m_af_skipped = af_skipped;
			r->gs.m_pixel_feedback_ok = feedback_ok;
			r->gs.m_af_seg_count = af_seg;
			r->gs.m_prim_overlap = (int)overlap;
			r->gs.m_vt.m_filter.value = filter;
			r->gs.m_vt.m_eq.value = eq;
			{
				const s32 c[4] = {128, 128, 128, 0};
				memcpy(&r->gs.m_vt.m_min.c, c, sizeof(c));
				memcpy((u8*)&r->gs.m_vt.m_min.c + 12, &minc, 4);
			}
			r->gs.m_vt.m_primclass = (GS_PRIM_CLASS)primclass;
			r->gs.m_index.tail = tail;
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;

			r->hw.m_cached_ctx.TEX0 = ctx_TEX0;
			r->hw.m_cached_ctx.CLAMP = CLAMP;
			r->hw.m_cached_ctx.TEST = TEST;
			r->hw.m_cached_ctx.ZBUF = ZBUF;
			r->hw.m_cached_ctx.FRAME = FRAME;
			r->hw.m_texture_shuffle_info.type = (int)ts_type;
			r->hw.m_sprite_edges_snapped = snapped;
			r->hw.m_field_rows = field_rows;
			r->hw.m_userhacks_tcoffset = tco;
			r->hw.m_userhacks_tcoffset_x = tcx;
			r->hw.m_userhacks_tcoffset_y = tcy;
			r->hw.m_lod = lod;
			memset(&r->hw.m_runs_copy, 0x5a, sizeof(r->hw.m_runs_copy));
			r->hw.m_runs_copy.src = r->hw.m_runs_copy.dst = (GS_TC_TEX*)s->tex[5];
			r->hw.m_runs_direct = true;
			r->hw.m_runs_rt_size.x = r->hw.m_runs_rt_size.y = 7;
			r->hw.m_runs_rt_scale = 3.0f;
			memcpy(&r->hw.m_conf, &conf0, sizeof(conf0));
			r->hw.m_conf.rt = has_rt ? s->tex[0] : NULL;
			r->hw.m_conf.ds = has_ds ? s->tex[1] : NULL;
			r->hw.m_conf.tex = s->tex[5];
			r->hw.m_conf.pal = NULL;
			r->hw.m_conf.verts = NULL;
			r->hw.m_conf.indices = NULL;
			r->hw.m_conf.drawlist = NULL;
			copy = copy0_kind ? (GS_TC_TEX*)s->tex[5] : NULL;

			s_cur = k;
			s_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			if (k == 0)
				gs_hw_emulate_texture_sampler(r, has_rt ? s->tgt[0] : NULL, has_ds ? s->tgt[1] : NULL, src, &tmm, &copy);
			else
				ref_emulate_texture_sampler(r, has_rt ? s->tgt[0] : NULL, has_ds ? s->tgt[1] : NULL, src, &tmm, &copy);
			hws_conf_of(&out[k].conf, &r->hw.m_conf);
			out[k].copy = hws_tex_id(copy);
			out[k].rc = r->hw.m_runs_copy;
			out[k].rc.src = (GS_TC_TEX*)(size_t)hws_tex_id(r->hw.m_runs_copy.src);
			out[k].rc.dst = (GS_TC_TEX*)(size_t)hws_tex_id(r->hw.m_runs_copy.dst);
			out[k].direct = r->hw.m_runs_direct;
			out[k].rsz = r->hw.m_runs_rt_size;
			out[k].rsc = r->hw.m_runs_rt_scale;
			for (i = 0; i < HWS_NTEX; i++)
				out[k].mipgen[i] = s->tex[i]->m_needs_mipmaps_generated;
			out[k].calls = s_calls;
		}
		calls++;
		fb += out[0].conf.ps.tex_is_fb;
		runs += out[0].direct;
		depth_read += has_ds && tex_kind == 1 && out[0].conf.tex == (gs_texture*)(size_t)2;
		copies += out[0].conf.tex == (gs_texture*)(size_t)5;
		region_copies += out[0].conf.tex == (gs_texture*)(size_t)5 && region.bits && src_target;
		failed += !s_copy_made && !out[0].conf.tex && !out[0].conf.ps.tex_is_fb && !out[0].direct && tex_kind < 2;
		manual += out[0].conf.ps.manual_lod;
		autolod += out[0].conf.ps.automatic_lod;
		taps += out[0].conf.ps.native_taps;
		smap += out[0].conf.ps.sample_map;
		clamps += out[0].conf.ps.wms >= 2 || out[0].conf.ps.wmt >= 2;
		if ((memcmp(&out[0].conf, &out[1].conf, sizeof(out[0].conf)) != 0 || out[0].copy != out[1].copy
				|| memcmp(&out[0].rc, &out[1].rc, sizeof(out[0].rc)) != 0 || out[0].direct != out[1].direct
				|| out[0].rsz.x != out[1].rsz.x || out[0].rsz.y != out[1].rsz.y || out[0].rsc != out[1].rsc
				|| memcmp(out[0].mipgen, out[1].mipgen, sizeof(out[0].mipgen)) != 0 || out[0].calls != out[1].calls)
			&& fails++ < 12)
			printf("FAIL seed %u\n", seed);
	}
	printf("%s: gshwsampler, %u calls (%u reading the target in place, %u as runs, %u the depth buffer in place, %u through "
		   "a copy, %u of a region, %u without a copy made, %u manual LOD, %u automatic, %u native taps, %u sample maps, %u "
		   "region clamps), %u differ\n",
		fails ? "FAIL" : "PASS", calls, fb, runs, depth_read, copies, region_copies, failed, manual, autolod, taps, smap,
		clamps, fails);
	return fails != 0;
}
