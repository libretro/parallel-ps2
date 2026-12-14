/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawPrims.c against the C++ it replaces (reference.cpp). A
 * draw is put together onto a target, a depth buffer or both, with a
 * texture or not, from registers, a trace, target alphas and a draw
 * config all random, with every mix of device features, dithering and
 * half-pixel modes. What the draw asks of the rest of the renderer (depth,
 * shuffles, blending, the alpha test, the sampler, the bounding box, the
 * vertices, the runs) are stand-ins that answer the same for both sides
 * and change what DrawPrims reads after. Both sides take the same call
 * from the same state; the draw config each leaves and sends, the
 * targets' and the texture's fields, the trace's alpha, the overlap and
 * every call made must match. */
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
#include "GS/Renderers/HW/GSHWEmulate.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureBase.h"

void ref_draw_prims(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_target* ds, gs_tc_source* tex, const gs_tex_minmax* tmm);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
gs_device* g_gs_device_c;
int gs_state_n;
static void RETRO_CALLCONV hwd_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwd_log;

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

/* rt, ds, the texture's, the target's after an unscale, the temporary
 * depth buffer, the sampler's copy */
#define HWD_NTEX 6
typedef struct hwd_side
{
	gs_renderer_hw* r;
	gs_device* dev;
	gs_texture* tex[HWD_NTEX];
	gs_tc_target* tgt[3]; /* rt, ds, another */
	gs_tc_source* src;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
	u32* drawlist;
} hwd_side;
static hwd_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	int overlap;
	int amin, amax;
	bool coverage, opaque, as_in_blend, depth_passing;
	u8 ztst, zwe, toa, channel;
	bool b_primid, b_barrier, b_scale, b_enable, b_multi, b_unscale;
	bool sampler_copy, ds_made;
	int box[4];
} s_a;

/* What each side sent */
typedef struct hwd_sent
{
	bool sent;
	gs_hw_draw_config conf;
} hwd_sent;
static hwd_sent s_sent[2];

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hhf(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	hh(u);
}
static u32 hwd_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWD_NTEX; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hwd_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < 3; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static gs_renderer_hw* hwd_r(void) { return s_side[s_cur].r; }

/* --- the stand-ins ------------------------------------------------------- */
void gs_hw_reset_states(gs_renderer_hw* r)
{
	hh(1u);
	hh(r == hwd_r());
}
void gs_hw_emulate_zbuffer(gs_renderer_hw* r, const gs_tc_target* ds)
{
	hh(2u);
	hh(r == hwd_r());
	hh(hwd_tgt_id(ds));
	r->hw.m_conf.depth.ztst = s_a.ztst;
	r->hw.m_conf.depth.zwe = s_a.zwe;
}
bool gs_hw_emulate_channel_shuffle(gs_renderer_hw* r, gs_tc_target* src, bool test_only)
{
	hh(3u);
	hh(r == hwd_r());
	hh(hwd_tgt_id(src));
	hh(test_only);
	r->hw.m_conf.ps.tales_of_abyss_hle = s_a.toa;
	r->hw.m_conf.ps.channel = s_a.channel;
	return true;
}
void gs_hw_merge_sprite(gs_renderer_hw* r, const gs_tc_source* tex)
{
	hh(4u);
	hh(r == hwd_r());
	hh(tex == s_side[s_cur].src);
}
int gs_draw_primitive_overlap(const gs_draw_query* q, gs_array_t* drawlist)
{
	hh(5u);
	hh(q->prim == s_side[s_cur].prim);
	hh(drawlist == &hwd_r()->gs.m_drawlist);
	return s_a.overlap;
}
void gs_hw_emulate_texture_shuffle_and_fbmask(gs_renderer_hw* r, gs_tc_target* rt, const gs_tc_source* tex)
{
	hh(6u);
	hh(r == hwd_r());
	hh(hwd_tgt_id(rt));
	hh(tex == s_side[s_cur].src);
}
void gs_draw_calc_alpha_min_max(const gs_draw_query* q, int tex_min, int tex_max)
{
	struct gs_vertex_trace* const vt = (struct gs_vertex_trace*)(void*)q->vt;
	hh(7u);
	hh(vt == &hwd_r()->gs.m_vt);
	hh((u32)tex_min);
	hh((u32)tex_max);
	vt->m_alpha.min = s_a.amin;
	vt->m_alpha.max = s_a.amax;
	vt->m_alpha.valid = true;
}
void gs_draw_correct_ate_alpha_min_max(const gs_draw_query* q, u32 atst, int aref)
{
	struct gs_vertex_trace* const vt = (struct gs_vertex_trace*)(void*)q->vt;
	hh(8u);
	hh(atst);
	hh((u32)aref);
	/* (a range still, min to max: an alpha range always is) */
	vt->m_alpha.min = (vt->m_alpha.min + aref) & 0xff;
	vt->m_alpha.max = (vt->m_alpha.max ^ (int)atst) & 0xff;
	if (vt->m_alpha.max < vt->m_alpha.min)
		vt->m_alpha.max = vt->m_alpha.min;
}
bool gs_draw_is_coverage_alpha(const gs_draw_query* q)
{
	hh(9u);
	hh(q->prim == s_side[s_cur].prim);
	return s_a.coverage;
}
bool gs_draw_is_opaque(const gs_draw_query* q)
{
	hh(10u);
	hh(q->prim == s_side[s_cur].prim);
	return s_a.opaque;
}
bool gs_hw_is_using_as_in_blend(gs_renderer_hw* r)
{
	hh(11u);
	hh(r == hwd_r());
	return s_a.as_in_blend;
}
bool gs_hw_is_depth_always_passing(const gs_renderer_hw* r)
{
	hh(12u);
	hh(r == hwd_r());
	return s_a.depth_passing;
}
void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale)
{
	hh(13u);
	hh(hwd_tgt_id(t));
	hh(scale);
	t->m_rt_alpha_scale = scale;
	t->m_texture = (GS_TC_TEX*)s_side[s_cur].tex[3];
}
void gs_hw_emulate_blending(gs_renderer_hw* r, int rt_alpha_min, int rt_alpha_max, bool DATE, bool* DATE_PRIMID,
	bool* DATE_BARRIER, gs_tc_target* rt, bool can_scale_rt_alpha, bool* new_rt_alpha_scale)
{
	hh(14u);
	hh(r == hwd_r());
	hh((u32)rt_alpha_min);
	hh((u32)rt_alpha_max);
	hh(DATE);
	hh(*DATE_PRIMID);
	hh(*DATE_BARRIER);
	hh(hwd_tgt_id(rt));
	hh(can_scale_rt_alpha);
	hh(*new_rt_alpha_scale);
	*DATE_PRIMID = s_a.b_primid;
	*DATE_BARRIER = s_a.b_barrier;
	*new_rt_alpha_scale = s_a.b_scale;
	r->hw.m_conf.blend.enable = s_a.b_enable;
	r->hw.m_conf.blend_multi_pass.enable = s_a.b_multi;
	/* (the blend can unscale the target's alpha, onto another texture) */
	if (s_a.b_unscale)
		rt->m_texture = (GS_TC_TEX*)s_side[s_cur].tex[3];
}
void gs_hw_emulate_atst(const gs_renderer_hw* r, float* aref, u32* atst, bool pass_2)
{
	hh(15u);
	hh(r == hwd_r());
	hhf(*aref);
	hh(*atst);
	hh(pass_2);
	*aref = *aref * 0.5f + 1.5f;
	*atst = (*atst + 1u + pass_2) & 7u;
}
void gs_hw_emulate_texture_sampler(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_target* ds, gs_tc_source* tex,
	const gs_tex_minmax* tmm, GS_TC_TEX** src_copy)
{
	hh(16u);
	hh(r == hwd_r());
	hh(hwd_tgt_id(rt));
	hh(hwd_tgt_id(ds));
	hh(tex == s_side[s_cur].src);
	hh((u32)tmm->coverage.x);
	hh((u32)tmm->coverage.w);
	hh(tmm->uses_boundary);
	hh(hwd_tex_id(*src_copy));
	*src_copy = s_a.sampler_copy ? (GS_TC_TEX*)s_side[s_cur].tex[5] : NULL;
	r->hw.m_conf.ps.tfx = 2;
}
void gs_hw_compute_bounding_box(gs_renderer_hw* r, const int rtsize[2], float rtscale, int box[4])
{
	hh(17u);
	hh(r == hwd_r());
	hh((u32)rtsize[0]);
	hh((u32)rtsize[1]);
	hhf(rtscale);
	memcpy(box, s_a.box, sizeof(s_a.box));
}
void gs_hw_setup_ia(gs_renderer_hw* r, float target_scale, float sx, float sy)
{
	hh(18u);
	hh(r == hwd_r());
	hhf(target_scale);
	hhf(sx);
	hhf(sy);
}
/* (GSRendererHWQuery.c's, as it is) */
const struct gs_vt_alpha* gs_hw_alpha_min_max(gs_renderer_hw* r)
{
	if (!r->gs.m_vt.m_alpha.valid)
	{
		const gs_draw_query q = gs_state_draw_query(&r->gs);
		gs_draw_calc_alpha_min_max(&q, 0, GS_INVALID_ALPHA_MINMAX);
	}
	return &r->gs.m_vt.m_alpha;
}
static void hwd_capture(const gs_hw_draw_config* c);
void gs_hw_render_runs(gs_renderer_hw* r)
{
	hh(19u);
	hh(r == hwd_r());
	hwd_capture(&r->hw.m_conf);
}
gs_texture* gs_device_create_depth_stencil(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	hh(20u);
	hh(dev == s_side[s_cur].dev);
	hh((u32)w);
	hh((u32)h);
	hh(format);
	hh(clear);
	return s_a.ds_made ? s_side[s_cur].tex[4] : NULL;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	hh(21u);
	hh(dev == s_side[s_cur].dev);
	hh(hwd_tex_id(t));
}
static void hwd_render_hw(gs_device* dev, struct GSHWDrawConfig* config)
{
	hh(22u);
	hh(dev == s_side[s_cur].dev);
	hwd_capture((const gs_hw_draw_config*)(const void*)config);
}

/* A draw config, its pointers as which they are */
static void hwd_conf_of(gs_hw_draw_config* out, const gs_hw_draw_config* c)
{
	memcpy(out, c, sizeof(*out));
	out->rt = (gs_texture*)(size_t)hwd_tex_id(c->rt);
	out->ds = (gs_texture*)(size_t)hwd_tex_id(c->ds);
	out->tex = (gs_texture*)(size_t)hwd_tex_id(c->tex);
	out->pal = (gs_texture*)(size_t)hwd_tex_id(c->pal);
	out->verts = NULL;
	out->indices = NULL;
	out->drawlist = (const u32*)(size_t)(c->drawlist == s_side[s_cur].drawlist ? 1 : c->drawlist ? 2 : 0);
}
static void hwd_capture(const gs_hw_draw_config* c)
{
	hh(c == &hwd_r()->hw.m_conf);
	s_sent[s_cur].sent = true;
	hwd_conf_of(&s_sent[s_cur].conf, c);
}

static struct gs_device_ops s_dev_ops;

static void* hwd_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

/* What a target holds that the draw reads and changes */
typedef struct hwd_tgt_in
{
	int amin, amax;
	bool arange, b32, rta, hps;
	int last_draw;
	u8 psm;
	float scale;
	gs_point usize;
	int valid[4];
} hwd_tgt_in;

static void hwd_tgt_rand(hwd_tgt_in* t, const int r[4])
{
	t->amin = (int)rnd_n(256);
	t->amax = rnd_n(4) == 0 ? t->amin : t->amin + (int)rnd_n(256 - (u32)t->amin);
	t->arange = rnd_n(2) != 0;
	t->b32 = rnd_n(3) != 0;
	t->rta = rnd_n(2) != 0;
	t->hps = rnd_n(2) != 0;
	t->last_draw = (int)rnd_n(3);
	t->psm = (u8)(rnd_n(3) ? (rnd_n(2) ? PSMCT32 : PSMCT24) : rnd_n(64));
	t->scale = rnd_n(3) == 0 ? 1.0f : rnd_n(2) ? (float)(2 + rnd_n(3)) : rnd_f(0.5f, 4.0f);
	t->usize.x = 1 + (int)rnd_n(1024);
	t->usize.y = 1 + (int)rnd_n(1024);
	if (rnd_n(2))
	{
		/* inside the draw's rect, or on its edges */
		t->valid[0] = r[0] + (int)rnd_n(4);
		t->valid[1] = r[1] + (int)rnd_n(4);
		t->valid[2] = r[2] - (int)rnd_n(4);
		t->valid[3] = r[3] - (int)rnd_n(4);
		if (rnd_n(4) == 0)
			t->valid[rnd_n(4)] += rnd_n(2) ? 1 : -1;
	}
	else
	{
		t->valid[0] = (int)rnd_n(512);
		t->valid[1] = (int)rnd_n(512);
		t->valid[2] = t->valid[0] + (int)rnd_n(512);
		t->valid[3] = t->valid[1] + (int)rnd_n(512);
	}
}
static void hwd_tgt_set(gs_tc_target* t, const hwd_tgt_in* in, gs_texture* tex)
{
	memset(t, 0, sizeof(*t));
	t->m_texture = (GS_TC_TEX*)tex;
	t->m_alpha_min = in->amin;
	t->m_alpha_max = in->amax;
	t->m_alpha_range = in->arange;
	t->m_32_bits_fmt = in->b32;
	t->m_rt_alpha_scale = in->rta;
	t->m_half_pixel_shift = in->hps;
	t->m_last_draw = in->last_draw;
	t->m_TEX0.PSM = in->psm;
	t->m_scale = in->scale;
	t->m_unscaled_size = in->usize;
	memcpy(&t->m_valid, in->valid, sizeof(in->valid));
}

/* A target's fields the draw may change */
typedef struct hwd_tgt_out
{
	int amin, amax;
	bool arange, rta;
	u32 tex;
} hwd_tgt_out;
static void hwd_tgt_get(hwd_tgt_out* o, const gs_tc_target* t)
{
	o->amin = t->m_alpha_min;
	o->amax = t->m_alpha_max;
	o->arange = t->m_alpha_range;
	o->rta = t->m_rt_alpha_scale;
	o->tex = hwd_tex_id(t->m_texture);
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static gs_hw_draw_config conf0;
	static GSDrawingEnvironment env0;
	static gs_drawing_context ctx0;
	static gs_hw_cached_ctx cc0;
	u32 seed, i, fails = 0, calls = 0, sent = 0, runs = 0, date = 0, date_one = 0, primid = 0, barrier = 0, second = 0,
		 dropped = 0, unscaled = 0, temp = 0, blended = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_dev_ops.render_hw = hwd_render_hw;
	for (k = 0; k < 2; k++)
	{
		hwd_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwd_alloc(sizeof(gs_renderer_hw));
		s->dev = (gs_device*)hwd_alloc(sizeof(gs_device));
		s->dev->m_ops = &s_dev_ops;
		for (i = 0; i < HWD_NTEX; i++)
			s->tex[i] = (gs_texture*)hwd_alloc(sizeof(gs_texture));
		for (i = 0; i < 3; i++)
			s->tgt[i] = (gs_tc_target*)hwd_alloc(sizeof(gs_tc_target));
		s->src = (gs_tc_source*)hwd_alloc(sizeof(gs_tc_source));
		s->ctx = (gs_drawing_context*)hwd_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hwd_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hwd_alloc(sizeof(GSDrawingEnvironment));
		s->drawlist = (u32*)hwd_alloc(64 * sizeof(u32));
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_device_features feat;
		GIFRegPRIM PRIM;
		hwd_tgt_in tin[3];
		gs_int2 tsize[2];
		gs_tex_minmax tmm;
		int m_r[4];
		float pmin[4], pmax[4];
		u32 eq, primclass, tail, dl_count, gaps, af_seg, s_n;
		bool has_rt, has_ds, has_tex, tex_is_rt, src_target, src_direct, from_rt, channel_shuffle, process_texture,
			alpha_valid, snapped, page_copy, runs_dst, runs_direct;
		int alpha_min0, alpha_max0;
		gs_hw_shuffle_info tsi;
		struct
		{
			gs_hw_draw_config conf;
			hwd_sent sent;
			hwd_tgt_out t[3];
			u32 src_tex;
			int amin, amax;
			bool avalid;
			int overlap;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the device and the settings */
		memset(&feat, 0, sizeof(feat));
		feat.framebuffer_fetch = rnd_n(4) == 0;
		feat.texture_barrier = rnd_n(2);
		feat.stencil_buffer = rnd_n(4) != 0;
		feat.primitive_id = rnd_n(2);
		feat.dual_source_blend = rnd_n(4) != 0;
		GSConfig.Dithering = (int)rnd_n(4);
		GSConfig.UserHacks_HalfPixelOffset = (int)rnd_n(5);

		/* the registers */
		rnd_bytes(&env0, sizeof(env0));
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		memset(&ctx0.scissor, 0, sizeof(ctx0.scissor));
		{
			int sc[4];
			sc[0] = (int)rnd_n(1100) - 30;
			sc[1] = (int)rnd_n(1100) - 30;
			sc[2] = sc[0] + (int)rnd_n(1100);
			sc[3] = sc[1] + (int)rnd_n(1100);
			memcpy(&ctx0.scissor.in, sc, sizeof(sc));
		}
		ctx0.ALPHA.C = rnd_n(4) == 0 ? 1 : ctx0.ALPHA.C;
		rnd_bytes(&PRIM, sizeof(PRIM));
		rnd_bytes(&cc0, sizeof(cc0));
		cc0.TEST.ATE = rnd_n(2);
		cc0.TEST.DATE = rnd_n(3) != 0;
		cc0.TEST.AFAIL = rnd_n(4);
		cc0.TEST.ATST = rnd_n(8);
		if (rnd_n(3) == 0)
			cc0.FRAME.FBMSK = 0;
		cc0.FRAME.PSM = rnd_n(3) ? (rnd_n(2) ? PSMCT32 : rnd_n(2) ? PSMCT24 : PSMCT16) : rnd_n(64);

		/* the draw config, as the stand-ins and the reset leave it */
		rnd_bytes(&conf0, sizeof(conf0));
		conf0.ps.dst_fmt = rnd_n(3);
		if (rnd_n(2))
			conf0.ps.fbmask = 0;
		if (rnd_n(2))
			conf0.cb_ps.FbMask.w = rnd_n(2) ? 0xFF : 0;
		if (rnd_n(3) == 0)
			conf0.colormask.wrgba = rnd_n(2) ? 0xf : 0;
		if (rnd_n(2))
			conf0.ps.scanmsk = 0;
		conf0.require_one_barrier = conf0.require_full_barrier = false;
		conf0.ps.dither = 0;
		conf0.blend_multi_pass.dither = rnd_n(4) == 0;
		{
			float f = rnd_f(-2.0f, 200.0f);
			conf0.cb_ps.FogColor_AREF.w = f;
		}

		/* the state */
		m_r[0] = (int)rnd_n(256);
		m_r[1] = (int)rnd_n(256);
		m_r[2] = m_r[0] + (int)rnd_n(512);
		m_r[3] = m_r[1] + (int)rnd_n(512);
		for (i = 0; i < 4; i++)
		{
			pmin[i] = rnd_n(2) ? (float)rnd_n(1024) : rnd_f(-16.0f, 1024.0f);
			pmax[i] = pmin[i] + rnd_f(0.0f, 1024.0f);
		}
		if (rnd_n(2))
		{
			/* a shuffle over all the target */
			pmin[0] = (float)m_r[0];
			pmin[1] = (float)m_r[1];
			pmax[0] = (float)m_r[2];
			pmax[1] = (float)m_r[3];
		}
		pmin[2] = rnd_n(2) ? rnd_f(0.0f, 4294967040.0f) : (float)rnd_n(1u << 24);
		pmax[2] = rnd_n(2) ? rnd_f(0.0f, 4294967040.0f) : pmin[2] + (float)rnd_n(1u << 24);
		eq = rnd();
		primclass = rnd_n(2) ? GS_SPRITE_CLASS : rnd_n(4);
		tail = rnd_n(4) == 0 ? 30 : rnd_n(2) ? rnd_n(30) : rnd_n(100);
		dl_count = rnd_n(4) == 0 ? 10 : rnd_n(2) ? rnd_n(10) : rnd_n(64);
		gaps = rnd_n(2) ? GS_GAPS_FULL_COVER : rnd_n(4);
		af_seg = rnd_n(3) ? 0 : 1 + rnd_n(4);
		s_n = rnd_n(3);
		channel_shuffle = rnd_n(4) == 0;
		process_texture = rnd_n(2) != 0;
		alpha_valid = rnd_n(2) != 0;
		alpha_min0 = (int)rnd_n(256);
		alpha_max0 = alpha_min0 + (int)rnd_n(256 - (u32)alpha_min0);
		memset(&tsi, 0, sizeof(tsi));
		tsi.type = rnd_n(2) ? 0 : (int)rnd_n(4);
		tsi.channels = rnd_n(2) ? GS_HW_TSC_BLUE_TO_ALPHA : rnd_n(0x200);
		tsi.real_16_bit_source = rnd_n(2) != 0;
		snapped = rnd_n(2) != 0;
		page_copy = rnd_n(2) != 0;
		runs_dst = rnd_n(2) != 0;
		runs_direct = rnd_n(2) != 0;

		/* the targets and the texture */
		has_rt = rnd_n(5) != 0;
		has_ds = !has_rt || rnd_n(2) != 0;
		has_tex = rnd_n(3) != 0;
		for (i = 0; i < 3; i++)
			hwd_tgt_rand(&tin[i], m_r);
		for (i = 0; i < 2; i++)
		{
			tsize[i].x = 1 + (int)rnd_n(2048);
			tsize[i].y = 1 + (int)rnd_n(2048);
		}
		tex_is_rt = rnd_n(2) != 0;
		src_target = rnd_n(2) != 0;
		src_direct = rnd_n(2) != 0;
		from_rt = rnd_n(2) != 0;
		memset(&tmm, 0, sizeof(tmm));
		tmm.coverage.x = (int)rnd_n(64);
		tmm.coverage.w = (int)rnd_n(64);
		tmm.uses_boundary = (u8)rnd_n(16);

		/* the answers */
		s_a.overlap = (int)rnd_n(3);
		s_a.amin = (int)rnd_n(256);
		s_a.amax = rnd_n(3) == 0 ? s_a.amin : s_a.amin + (int)rnd_n(256 - (u32)s_a.amin);
		if (rnd_n(3) == 0)
		{
			/* the boundaries: 1 in the test, all ones in a mask */
			static const int edges[] = {127, 128, 255};
			s_a.amax = edges[rnd_n(3)];
			s_a.amin = rnd_n(2) ? s_a.amax : (int)rnd_n((u32)s_a.amax + 1u);
		}
		s_a.coverage = rnd_n(3) == 0;
		s_a.opaque = rnd_n(2) != 0;
		s_a.as_in_blend = rnd_n(2) != 0;
		s_a.depth_passing = rnd_n(3) != 0;
		s_a.ztst = (u8)rnd_n(4);
		s_a.zwe = (u8)rnd_n(2);
		s_a.toa = (u8)rnd_n(2);
		s_a.channel = (u8)rnd_n(7);
		s_a.b_primid = rnd_n(2) != 0;
		s_a.b_barrier = rnd_n(2) != 0;
		s_a.b_scale = rnd_n(2) != 0;
		s_a.b_enable = rnd_n(2) != 0;
		s_a.b_multi = rnd_n(2) != 0;
		s_a.b_unscale = rnd_n(3) == 0;
		s_a.sampler_copy = rnd_n(2) != 0;
		s_a.ds_made = rnd_n(6) != 0;
		for (i = 0; i < 4; i++)
			s_a.box[i] = (int)rnd_n(2048) - 64;

		for (k = 0; k < 2; k++)
		{
			hwd_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_tc_source* const src = s->src;

			s->dev->m_features = feat;
			g_gs_device_c = s->dev;
			gs_state_n = (int)s_n;
			for (i = 0; i < 2; i++)
				s->tex[i]->m_size = tsize[i];
			for (i = 0; i < 3; i++)
				hwd_tgt_set(s->tgt[i], &tin[i], s->tex[i < 2 ? i : 2]);
			memset(src, 0, sizeof(*src));
			src->m_texture = (GS_TC_TEX*)(tex_is_rt ? s->tex[0] : s->tex[2]);
			src->m_target = src_target;
			src->m_target_direct = src_direct;
			src->m_from_target = from_rt ? s->tgt[0] : s->tgt[2];

			*s->env = env0;
			*s->ctx = ctx0;
			*s->prim = PRIM;
			r->gs.m_draw_env = s->env;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			memcpy(&r->gs.m_r, m_r, sizeof(m_r));
			memcpy(&r->gs.m_vt.m_min.p, pmin, sizeof(pmin));
			memcpy(&r->gs.m_vt.m_max.p, pmax, sizeof(pmax));
			r->gs.m_vt.m_eq.value = eq;
			r->gs.m_vt.m_primclass = (GS_PRIM_CLASS)primclass;
			r->gs.m_vt.m_alpha.min = alpha_min0;
			r->gs.m_vt.m_alpha.max = alpha_max0;
			r->gs.m_vt.m_alpha.valid = alpha_valid;
			r->gs.m_index.tail = tail;
			r->gs.m_drawlist.items = (u8*)s->drawlist;
			r->gs.m_drawlist.count = dl_count;
			r->gs.m_primitive_covers_without_gaps = (int)gaps;
			r->gs.m_af_seg_count = af_seg;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_process_texture = process_texture;
			r->gs.m_prim_overlap = 7;

			r->hw.m_cached_ctx = cc0;
			r->hw.m_texture_shuffle_info = tsi;
			r->hw.m_sprite_edges_snapped = snapped;
			r->hw.m_channel_shuffle_page_copy = page_copy;
			r->hw.m_runs_copy.dst = runs_dst ? (GS_TC_TEX*)s->tex[5] : NULL;
			r->hw.m_runs_direct = runs_direct;
			memcpy(&r->hw.m_conf, &conf0, sizeof(conf0));
			r->hw.m_conf.rt = r->hw.m_conf.ds = r->hw.m_conf.tex = r->hw.m_conf.pal = NULL;
			r->hw.m_conf.verts = NULL;
			r->hw.m_conf.indices = NULL;
			r->hw.m_conf.drawlist = NULL;

			s_cur = k;
			s_calls = 0;
			memset(&s_sent[k], 0, sizeof(s_sent[k]));
			memset(&out[k], 0, sizeof(out[k]));
			if (k == 0)
				gs_hw_draw_prims(r, has_rt ? s->tgt[0] : NULL, has_ds ? s->tgt[1] : NULL, has_tex ? src : NULL, &tmm);
			else
				ref_draw_prims(r, has_rt ? s->tgt[0] : NULL, has_ds ? s->tgt[1] : NULL, has_tex ? src : NULL, &tmm);
			hwd_conf_of(&out[k].conf, &r->hw.m_conf);
			out[k].sent = s_sent[k];
			for (i = 0; i < 3; i++)
				hwd_tgt_get(&out[k].t[i], s->tgt[i]);
			out[k].src_tex = hwd_tex_id(src->m_texture);
			out[k].amin = r->gs.m_vt.m_alpha.min;
			out[k].amax = r->gs.m_vt.m_alpha.max;
			out[k].avalid = r->gs.m_vt.m_alpha.valid;
			out[k].overlap = r->gs.m_prim_overlap;
			out[k].calls = s_calls;
		}
		calls++;
		sent += out[0].sent.sent;
		runs += out[0].sent.sent && af_seg && (runs_dst || runs_direct);
		date += out[0].sent.sent && out[0].sent.conf.destination_alpha != GS_HW_DATE_OFF;
		date_one += out[0].sent.sent && out[0].sent.conf.destination_alpha == GS_HW_DATE_STENCIL_ONE;
		primid += out[0].sent.sent && out[0].sent.conf.destination_alpha == GS_HW_DATE_PRIMID;
		barrier += out[0].sent.sent && out[0].sent.conf.destination_alpha == GS_HW_DATE_FULL;
		second += out[0].sent.sent && out[0].sent.conf.alpha_second_pass.enable;
		dropped += !out[0].sent.sent;
		unscaled += out[0].t[0].tex == 4;
		temp += out[0].sent.sent && out[0].sent.conf.ds == (gs_texture*)(size_t)5;
		blended += (out[0].calls != 0) && out[0].sent.sent && out[0].sent.conf.blend.enable;
		if ((memcmp(&out[0].conf, &out[1].conf, sizeof(out[0].conf)) != 0
				|| memcmp(&out[0].sent, &out[1].sent, sizeof(out[0].sent)) != 0
				|| memcmp(out[0].t, out[1].t, sizeof(out[0].t)) != 0 || out[0].src_tex != out[1].src_tex
				|| out[0].amin != out[1].amin || out[0].amax != out[1].amax || out[0].avalid != out[1].avalid
				|| out[0].overlap != out[1].overlap || out[0].calls != out[1].calls)
			&& fails++ < 12)
			printf("FAIL seed %u\n", seed);
	}
	printf("%s: gshwdrawprims, %u draws (%u sent, %u as runs, %u dropped; DATE %u: %u stencil one, %u primitive ID, %u "
		   "barriers, %u on a temporary depth buffer; %u second alpha passes, %u targets unscaled, %u blended), %u differ\n",
		fails ? "FAIL" : "PASS", calls, sent, runs, dropped, date, date_one, primid, barrier, temp, second, unscaled, blended,
		fails);
	return fails != 0;
}
