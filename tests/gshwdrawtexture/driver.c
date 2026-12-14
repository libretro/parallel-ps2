/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawTexture.c and GSTCSourceFind.c against the C++ they
 * replace (reference.cpp). A draw that has passed its start and its
 * preparation finds its texture, from registers, a trace, two vertices
 * and the earlier parts' masks all random: mipmapped or not, at every
 * mip mode, LOD (constant, rounded, trilinear) and clamp; a texture region
 * estimated from the UVs or not; a 16-bit shuffle found by a 32-bit
 * target there or by the sprites' coordinates; colour and alpha read or
 * not; looked up as colour or as depth (a depth buffer's looked up as
 * colour after), with RR5's texture base or not; the alpha test tried
 * again on the source's alpha, the buffers written and the draw dropped
 * as it follows. What the texture part asks of the rest of the renderer
 * and the texture cache are stand-ins that answer the same for both
 * sides. Both take the same call from the same state; whether the draw
 * goes on, what is handed on, the registers, the LOD, the trace, the
 * texture flag and every call made, every argument of a lookup with it,
 * must match. */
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
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCLookup.h"
#include "GS/Renderers/HW/GSTCSources.h"
#include "GS/Renderers/HW/GSTCSurface.h"

bool ref_draw_texture(gs_renderer_hw* r, gs_hw_draw_start* d);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static gs_local_memory s_lm;
static const int s_env_tag[2] = {1, 2};
static void RETRO_CALLCONV hwt_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwt_log;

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
static void rnd_bytes(void* p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		((u8*)p)[i] = (u8)rnd();
}

typedef struct hwt_side
{
	gs_renderer_hw* r;
	gs_tc_target* frame_tgt;
	gs_tc_source* src;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
	union gs_vertex* verts;
} hwt_side;
static hwt_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	bool mipmap_draw, discard_alpha, possible, rt_written, as_in_blend, cs_in_blend;
	GIFRegTEX0 layer;
	gs_tex_minmax tmm;
	float tex_scale;
	bool frame_tgt, frame_32;
	bool src_found, as_colour;
	bool try_alpha;
	u32 fm_flip, zm_set;
} s_a;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hhf(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	hh(u);
}
static void hh64(u64 v)
{
	hh((u32)v);
	hh((u32)(v >> 32));
}
static gs_renderer_hw* hwt_r(void) { return s_side[s_cur].r; }
static void hh_r(const gs_renderer_hw* r) { hh(r == hwt_r()); }
static void hh_q(const gs_draw_query* q) { hh(q->prim == s_side[s_cur].prim); }

/* --- the stand-ins ------------------------------------------------------- */
bool gs_draw_is_mipmap_draw(const gs_draw_query* q)
{
	hh(1u);
	hh_q(q);
	return s_a.mipmap_draw;
}
GIFRegTEX0 gs_draw_tex0_layer(const gs_draw_query* q, u32 lod)
{
	hh(2u);
	hh_q(q);
	hh(lod);
	return s_a.layer;
}
gs_tex_minmax gs_draw_texture_min_max(const gs_draw_query* q, GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, bool clamp_to_tsize)
{
	hh(3u);
	hh_q(q);
	hh64(TEX0.U64);
	hh64(CLAMP.U64);
	hh(linear);
	hh(clamp_to_tsize);
	return s_a.tmm;
}
void gs_draw_calc_alpha_min_max(const gs_draw_query* q, int tex_min, int tex_max)
{
	hh(4u);
	hh_q(q);
	hh((u32)tex_min);
	hh((u32)tex_max);
}
bool gs_draw_try_alpha_test(const gs_draw_query* q, u32* fm, u32* zm)
{
	hh(5u);
	hh_q(q);
	hh(*fm);
	hh(*zm);
	*fm ^= s_a.fm_flip;
	*zm = s_a.zm_set;
	return s_a.try_alpha;
}
void gs_hw_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src)
{
	hh(6u);
	hh_r(r);
	hh(invalidate_temp_src);
}
bool gs_hw_is_discarding_dst_alpha(const gs_renderer_hw* r)
{
	hh(7u);
	hh_r(r);
	return s_a.discard_alpha;
}
bool gs_hw_is_possible_channel_shuffle(const gs_renderer_hw* r)
{
	hh(8u);
	hh_r(r);
	return s_a.possible;
}
bool gs_hw_is_rt_written(gs_renderer_hw* r)
{
	hh(9u);
	hh_r(r);
	return s_a.rt_written;
}
bool gs_hw_is_using_as_in_blend(gs_renderer_hw* r)
{
	hh(10u);
	hh_r(r);
	return s_a.as_in_blend;
}
bool gs_hw_is_using_cs_in_blend(gs_renderer_hw* r)
{
	hh(11u);
	hh_r(r);
	return s_a.cs_in_blend;
}
float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r)
{
	hh(12u);
	hh_r(r);
	return s_a.tex_scale;
}
const gs_tc_lookup_env* gs_tc_lookup_env_of(gs_tc* tc)
{
	hh(13u);
	hh(tc == &s_tc);
	return (const gs_tc_lookup_env*)(const void*)&s_env_tag[0];
}
const gs_tc_sources_env* gs_tc_sources_env_of(gs_tc* tc)
{
	hh(14u);
	hh(tc == &s_tc);
	return (const gs_tc_sources_env*)(const void*)&s_env_tag[1];
}
gs_tc_target* gs_tc_find_target(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a)
{
	u32 i;
	hh(15u);
	hh((const void*)e == (const void*)&s_env_tag[0]);
	hh(a->TEX0.TBP0);
	hh(a->TEX0.TBW);
	hh(a->TEX0.PSM);
	hh(a->base_block);
	hh(a->vm_bytes);
	hh((u32)a->size[0]);
	hh((u32)a->size[1]);
	hhf(a->scale);
	hh((u32)a->type);
	hh(a->used);
	hh(a->fbmask);
	hh(a->is_frame);
	hh(a->preload);
	hh(a->preserve_rgb);
	hh(a->preserve_alpha);
	for (i = 0; i < 4; i++)
		hh((u32)a->draw_rect[i]);
	hh(a->is_shuffle);
	hh(a->possible_clear);
	hh(a->preserve_scale);
	hh(a->keep != NULL);
	hh(a->in_use != NULL);
	return s_a.frame_tgt ? s_side[s_cur].frame_tgt : NULL;
}
static void hwt_source_args(const gs_tc_source_args* a)
{
	u32 i;
	hh64(a->TEX0.U64);
	hh(a->physical_base_plus_one);
	hh64(a->TEXA.U64);
	hh64(a->CLAMP.U64);
	for (i = 0; i < 4; i++)
		hh((u32)a->r[i]);
	hh(a->linear);
	hh(a->lod != NULL);
	if (a->lod)
	{
		hh((u32)a->lod[0]);
		hh((u32)a->lod[1]);
	}
	hh(a->possible_shuffle);
	hh(a->frame_fbp);
	hh(a->req_color);
	hh(a->req_alpha);
}
gs_tc_source* gs_tc_lookup_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_color)
{
	hh(16u);
	hh((const void*)e == (const void*)&s_env_tag[1]);
	hwt_source_args(a);
	hh(is_color);
	return s_a.src_found ? s_side[s_cur].src : NULL;
}
gs_tc_source* gs_tc_lookup_depth_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_depth, bool palette,
	bool* as_colour)
{
	hh(17u);
	hh((const void*)e == (const void*)&s_env_tag[1]);
	hwt_source_args(a);
	hh(is_depth);
	hh(palette);
	*as_colour = s_a.as_colour;
	return s_a.src_found ? s_side[s_cur].src : NULL;
}

static void* hwt_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static GSDrawingEnvironment env0;
	static gs_drawing_context ctx0;
	static GIFRegPRIM prim0;
	static gs_hw_cached_ctx cc0;
	static union gs_vertex v0[2];
	u32 seed, i, fails = 0, calls = 0, gone_on = 0, found = 0, depth = 0, mip = 0, estimated = 0, shuffles = 0, refolded = 0,
		 dropped = 0, no_tex = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];
	s_tc.host.mem = &s_lm;
	for (k = 0; k < 2; k++)
	{
		hwt_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwt_alloc(sizeof(gs_renderer_hw));
		s->frame_tgt = (gs_tc_target*)hwt_alloc(sizeof(gs_tc_target));
		s->src = (gs_tc_source*)hwt_alloc(sizeof(gs_tc_source));
		s->ctx = (gs_drawing_context*)hwt_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hwt_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hwt_alloc(sizeof(GSDrawingEnvironment));
		s->verts = (union gs_vertex*)hwt_alloc(2 * sizeof(union gs_vertex));
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_hw_draw_start d0;
		float lod[2], tmin[4], tmax[4], pmax[4];
		s32 cmax[4];
		u32 vm_bytes, filter;
		bool mipmap, process_texture, src_alpha_valid, alpha_valid0;
		GSAlphaMinMax src_alpha;
		struct
		{
			bool ret;
			gs_hw_draw_start d;
			gs_hw_cached_ctx cc;
			gs_point lod;
			float t[8];
			bool process_texture;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the settings */
		GSConfig.HWMipmapMode = (int)rnd_n(4);
		GSConfig.TriFilter = (int)rnd_n(4) - 1;
		GSConfig.UserHacks_EstimateTextureRegion = rnd_n(2);
		GSConfig.PreloadFrameWithGSData = rnd_n(2);
		GSConfig.RR5DisplayWidth = rnd_n(3) == 0 ? (rnd_n(2) ? 640 : 720) : 0;
		vm_bytes = rnd_n(3) == 0 ? 2u * VM_SIZE : VM_SIZE;

		/* the registers */
		rnd_bytes(&env0, sizeof(env0));
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		rnd_bytes(&prim0, sizeof(prim0));
		rnd_bytes(&cc0, sizeof(cc0));
		ctx0.TEX1.MXL = rnd_n(8);
		ctx0.TEX1.LCM = rnd_n(3) == 0;
		ctx0.TEX1.K = rnd_n(4096);
		ctx0.TEX1.MMIN = rnd_n(8);
		ctx0.XYOFFSET.OFX = rnd_n(2) ? 0 : rnd_n(0x10000);
		ctx0.ALPHA.C = rnd_n(3);
		ctx0.TEX0.PSM = rnd_n(2) ? PSMCT32 : rnd_n(64);
		if (rnd_n(3) == 0)
			ctx0.TEX0.TCC = 1;
		cc0.FRAME.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT16 : PSMCT16S) : rnd_n(64);
		cc0.TEX0.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT16 : PSMCT32) : rnd_n(64);
		cc0.TEX0.TW = rnd_n(3) == 0 ? 9 + rnd_n(2) : rnd_n(11);
		cc0.TEX0.TH = rnd_n(3) == 0 ? 9 + rnd_n(2) : rnd_n(11);
		cc0.TEX0.TFX = rnd_n(4);
		cc0.FRAME.FBP = rnd_n(0x200);
		if (rnd_n(2))
			cc0.TEX0.TBP0 = cc0.FRAME.FBP << 5;
		if (rnd_n(3) == 0)
			cc0.FRAME.FBMSK = rnd_n(2) ? 0 : 0xff000000u;
		if (GSConfig.RR5DisplayWidth && rnd_n(2))
		{
			/* RR5's frame read as a texture: at its pages in the upper bank */
			cc0.TEX0.PSM = PSMCT32;
			cc0.TEX0.TBW = 10;
			cc0.TEX0.TBP0 = rnd_n(2) ? 0 : 2240;
		}
		cc0.CLAMP.WMS = rnd_n(4);
		cc0.CLAMP.WMT = rnd_n(4);
		cc0.TEST.ATE = rnd_n(2);
		cc0.TEST.ATST = rnd_n(8);
		cc0.TEST.ZTE = rnd_n(4) != 0;
		cc0.ZBUF.ZMSK = rnd_n(3) == 0;
		if (rnd_n(3) == 0)
			cc0.ZBUF.ZBP = cc0.FRAME.FBP;
		if (rnd_n(3) == 0)
			ctx0.FRAME.FBMSK = 0;

		/* the trace and the vertices */
		lod[0] = rnd_n(3) == 0 ? (float)(int)rnd_n(8) : rnd_n(3) == 0 ? (float)(int)rnd_n(8) + 0.4375f : rnd_f(-1.0f, 8.0f);
		lod[1] = rnd_n(3) == 0 ? lod[0] : lod[0] + rnd_f(0.0f, 2.0f);
		for (i = 0; i < 4; i++)
		{
			tmin[i] = rnd_f(-16.0f, 600.0f);
			tmax[i] = rnd_n(4) == 0 ? (rnd_n(2) ? 511.75f : 512.0f) : rnd_f(-16.0f, 1100.0f);
			pmax[i] = rnd_f(-16.0f, 1100.0f);
			cmax[i] = rnd_n(3) == 0 ? 0 : (s32)rnd_n(300) - 40;
		}
		if (rnd_n(3) == 0)
		{
			/* one lane at 1, the rest 0: the sign test's edge */
			memset(cmax, 0, sizeof(cmax));
			cmax[rnd_n(4)] = 1;
		}
		filter = rnd_n(16);
		rnd_bytes(v0, sizeof(v0));
		/* (texture coordinates in range: the C++ took abs() of their
		 * difference, which overflows for saturated ones) */
		for (i = 0; i < 2; i++)
		{
			v0[i].f.ST.S = rnd_f(-4.0f, 4.0f);
			v0[i].f.RGBAQ.Q = rnd_n(8) == 0 ? 0.0f : rnd_f(0.25f, 4.0f);
		}
		if (rnd_n(2))
		{
			/* sprites 8 pixels wide over 8 texels, at either half of a
			 * 16-pixel group */
			const u32 x = rnd_n(256) * 16u + (rnd_n(2) ? 8u : 0u);
			v0[0].f.XYZ.X = (u16)((x << 4) + ctx0.XYOFFSET.OFX);
			v0[1].f.XYZ.X = (u16)(v0[0].f.XYZ.X + (rnd_n(3) ? 8 * 16 : 7 * 16));
			v0[0].f.U = (u16)(((x ^ (rnd_n(2) ? 8u : 0u)) << 4));
			v0[1].f.U = (u16)(rnd_n(2) ? v0[0].f.U + 8 * 16 : v0[0].f.U - 8 * 16);
			v0[1].f.RGBAQ.Q = rnd_n(4) ? 1.0f : 0.0f;
			{
				/* (a fraction past the texel, rounding one way or the other) */
				const float frac = rnd_n(2) ? 0.0f : rnd_n(2) ? 0.3f : 0.6f;
				v0[0].f.ST.S = ((float)(v0[0].f.U >> 4) + frac) / (float)(1 << cc0.TEX0.TW);
				v0[1].f.ST.S = ((float)(v0[1].f.U >> 4) + frac) / (float)(1 << cc0.TEX0.TW);
			}
		}
		mipmap = rnd_n(2) != 0;
		process_texture = rnd_n(6) != 0;
		src_alpha_valid = rnd_n(2) != 0;
		src_alpha.min = (u8)rnd_n(256);
		src_alpha.max = (u8)(src_alpha.min + rnd_n(256 - (u32)src_alpha.min));
		alpha_valid0 = rnd_n(2) != 0;

		/* the earlier parts' */
		memset(&d0, 0, sizeof(d0));
		d0.draw_fm = rnd_n(2) ? 0 : rnd();
		d0.draw_zm = rnd_n(2) ? 0 : 0xffffffffu;
		d0.draw_fm_mask = rnd_n(2) ? 0xffffffffu : 0x00ffffffu;
		d0.draw_no_rt = rnd_n(5) == 0;
		d0.draw_no_ds = rnd_n(2) != 0;
		d0.draw_all_depth_tests_pass = rnd_n(2) != 0;

		/* the answers */
		s_a.mipmap_draw = rnd_n(2) != 0;
		s_a.discard_alpha = rnd_n(2) != 0;
		s_a.possible = rnd_n(3) == 0;
		s_a.rt_written = rnd_n(2) != 0;
		s_a.as_in_blend = rnd_n(2) != 0;
		s_a.cs_in_blend = rnd_n(2) != 0;
		rnd_bytes(&s_a.layer, sizeof(s_a.layer));
		s_a.tmm.coverage.x = (int)rnd_n(64);
		s_a.tmm.coverage.y = (int)rnd_n(64);
		s_a.tmm.coverage.z = s_a.tmm.coverage.x + (int)rnd_n(1024);
		s_a.tmm.coverage.w = s_a.tmm.coverage.y + (int)rnd_n(1024);
		s_a.tmm.uses_boundary = (u8)rnd_n(16);
		s_a.tex_scale = rnd_f(1.0f, 4.0f);
		s_a.frame_tgt = rnd_n(2) != 0;
		s_a.frame_32 = rnd_n(2) != 0;
		s_a.src_found = rnd_n(8) != 0;
		s_a.as_colour = rnd_n(3) == 0;
		s_a.try_alpha = rnd_n(2) != 0;
		s_a.fm_flip = rnd_n(3) ? 0 : rnd();
		s_a.zm_set = rnd_n(2) ? 0 : 0xffffffffu;

		for (k = 0; k < 2; k++)
		{
			hwt_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_hw_draw_start d = d0;

			s_lm.m_vm_bytes = vm_bytes;
			memset(s->frame_tgt, 0, sizeof(*s->frame_tgt));
			s->frame_tgt->m_32_bits_fmt = s_a.frame_32;
			memset(s->src, 0, sizeof(*s->src));
			s->src->m_valid_alpha_minmax = src_alpha_valid;
			s->src->m_alpha_minmax = src_alpha;

			*s->env = env0;
			*s->ctx = ctx0;
			*s->prim = prim0;
			memcpy(s->verts, v0, sizeof(v0));
			memset(&r->gs.m_mem, 0, sizeof(r->gs.m_mem));
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;
			r->gs.m_draw_env = s->env;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			r->gs.m_vertex.buff = s->verts;
			memcpy(&r->gs.m_vt.m_lod, lod, sizeof(lod));
			memcpy(&r->gs.m_vt.m_min.t, tmin, sizeof(tmin));
			memcpy(&r->gs.m_vt.m_max.t, tmax, sizeof(tmax));
			memcpy(&r->gs.m_vt.m_max.p, pmax, sizeof(pmax));
			memcpy(&r->gs.m_vt.m_max.c, cmax, sizeof(cmax));
			r->gs.m_vt.m_filter.value = filter;
			r->gs.m_vt.m_alpha.valid = alpha_valid0;
			r->gs.m_mipmap = mipmap;
			r->gs.m_process_texture = process_texture;
			/* (a channel shuffle reading the source before it is looked
			 * up, which the C++ did on a 16-bit frame away from the
			 * texture, is left out: a null read there) */
			r->gs.m_channel_shuffle = false;

			r->hw.m_cached_ctx = cc0;
			r->hw.m_lod.x = r->hw.m_lod.y = 77;

			s_cur = k;
			s_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			out[k].ret = k == 0 ? gs_hw_draw_texture(r, &d) : ref_draw_texture(r, &d);
			if (out[k].ret)
			{
				out[k].d.draw_fm = d.draw_fm;
				out[k].d.draw_zm = d.draw_zm;
				out[k].d.draw_no_rt = d.draw_no_rt;
				out[k].d.draw_no_ds = d.draw_no_ds;
				out[k].d.draw_mipmap_active = d.draw_mipmap_active;
				out[k].d.draw_src = (gs_tc_source*)(size_t)(d.draw_src == s->src ? 1 : d.draw_src ? 2 : 0);
				if (d.draw_src)
				{
					out[k].d.draw_TEX0 = d.draw_TEX0;
					out[k].d.draw_tmm = d.draw_tmm;
				}
			}
			out[k].cc = r->hw.m_cached_ctx;
			out[k].lod = r->hw.m_lod;
			memcpy(out[k].t, &r->gs.m_vt.m_min.t, 16);
			memcpy(out[k].t + 4, &r->gs.m_vt.m_max.t, 16);
			out[k].process_texture = r->gs.m_process_texture;
			out[k].calls = s_calls;
		}
		calls++;
		gone_on += out[0].ret;
		found += out[0].ret && out[0].d.draw_src != NULL;
		depth += out[0].ret && out[0].d.draw_src && gs_psm[cc0.TEX0.PSM].depth;
		mip += out[0].d.draw_mipmap_active;
		estimated += out[0].ret && out[0].d.draw_src && GSConfig.UserHacks_EstimateTextureRegion;
		shuffles += process_texture && gs_psm[cc0.FRAME.PSM].bpp == 16 && gs_psm[cc0.TEX0.PSM].bpp == 16;
		refolded += out[0].ret && out[0].cc.TEST.ATE != cc0.TEST.ATE;
		dropped += !out[0].ret;
		no_tex += process_texture && !out[0].process_texture;
		if (memcmp(&out[0], &out[1], sizeof(out[0])) != 0 && fails++ < 12)
			printf("FAIL seed %u\n", seed);
	}
	printf("%s: gshwdrawtexture, %u draws (%u go on, %u with a source, %u of them depth; %u mipmapped, %u with the region "
		   "estimate on, %u 16-bit on 16-bit, %u alpha tests dropped on the source's alpha, %u dropped, %u without the "
		   "texture), %u differ\n",
		fails ? "FAIL" : "PASS", calls, gone_on, found, depth, mip, estimated, shuffles, refolded, dropped, no_tex, fails);
	return fails != 0;
}
