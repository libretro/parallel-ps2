/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawTests.c against the C++ it replaces (reference.cpp):
 * random draws for each of the four checks. A sprite for the CPU, with
 * every setting, a target under its texture with dirty rectangles
 * overlapping what it reads or not, in formats that swizzle alike or not.
 * An FMV past its RT, a scratch target made or not. Rows and columns of
 * paving sprites, broken now and then. Blits from a target scaled up or
 * down, from a region or the target's valid area. Both sides take the
 * same draw; their answers, the vertices left and every call made into
 * the texture cache, the device, the draw queries and the clear tests
 * must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSDrawQuery.h"
#include "GS/GSPCRTC.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCReadback.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSDirtyRect.h"
#include "GS/Renderers/Common/GSTextureBase.h"

bool ref_can_use_sw_prim_render(gs_renderer_hw* r, bool no_rt, bool no_ds, bool draw_sprite_tex);
bool ref_oi_blit_fmv(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_source* tex, const int r_draw[4]);
bool ref_texture_covers_without_gaps_not_equal(gs_renderer_hw* r);
int ref_is_scaling_draw(gs_renderer_hw* r, const gs_tc_source* src, bool no_gaps);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hwd_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwd_log;

#define HWD_NV 16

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

typedef struct hwd_side
{
	gs_renderer_hw* r;
	union gs_vertex* v;
	gs_drawing_context* ctx;
	GIFRegPRIM prim;
	gs_tc_target* tgt[2]; /* the one under the texture, the frame's */
	gs_tc_target* from;   /* the source's */
	gs_tc_target* rt;     /* the draw's */
	gs_tc_source* src;
	gs_texture* tex;      /* the source's texture */
	gs_texture* scratch;  /* the device's new target */
	gs_device* dev;
} hwd_side;
static hwd_side s_side[2];
static int s_cur;

static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
gs_device* g_gs_device_c;
static const int s_rb_tag = 1;

/* The case's answers, the same for both sides */
static int s_pick[2];
static int s_picks;
static int s_cov[4];
static bool s_mipmap_draw, s_opaque, s_sprites_no_gaps, s_disc_rgb, s_disc_alpha, s_low_bank, s_made;
static int s_amin, s_amax;
static bool s_alpha_valid_after;
static gs_point s_res;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hhf(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	hh(u);
}
static void hh_rect(const int r[4])
{
	hh((u32)r[0]);
	hh((u32)r[1]);
	hh((u32)r[2]);
	hh((u32)r[3]);
}
static u32 hwd_tex_id(const gs_texture* t)
{
	return t == s_side[s_cur].tex ? 1u : t == s_side[s_cur].scratch ? 2u : t ? 3u : 0u;
}

gs_tc_target* gs_tc_target_with_shared_bits(gs_fast_list* const lists[2], u32 BP, u32 PSM)
{
	const int k = s_picks < 2 ? s_pick[s_picks] : -1;
	s_picks++;
	hh(1u);
	hh(lists == s_tc.lists);
	hh(BP);
	hh(PSM);
	return k < 0 ? NULL : s_side[s_cur].tgt[k];
}
gs_vec4i gs_dirty_rect_get(const gs_dirty_rect* d, u32 tex_psm, int align)
{
	gs_vec4i v;
	hh(2u);
	hh(tex_psm);
	hh((u32)align);
	memcpy(&v, &d->r, sizeof(v));
	return v;
}
gs_tex_minmax gs_draw_texture_min_max(const gs_draw_query* q, GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, bool clamp_to_tsize)
{
	gs_tex_minmax m;
	hh(3u);
	hh(q->prim == &s_side[s_cur].prim);
	hh((u32)TEX0.U64);
	hh((u32)(TEX0.U64 >> 32));
	hh((u32)CLAMP.U64);
	hh(linear);
	hh(clamp_to_tsize);
	memset(&m, 0, sizeof(m));
	memcpy(&m.coverage, s_cov, sizeof(s_cov));
	return m;
}
bool gs_draw_is_mipmap_draw(const gs_draw_query* q)
{
	hh(4u);
	hh(q->prim == &s_side[s_cur].prim);
	return s_mipmap_draw;
}
bool gs_draw_is_opaque(const gs_draw_query* q)
{
	hh(5u);
	hh(q->prim == &s_side[s_cur].prim);
	return s_opaque;
}
void gs_draw_calc_alpha_min_max(const gs_draw_query* q, int tex_min, int tex_max)
{
	hh(6u);
	hh((u32)tex_min);
	hh((u32)tex_max);
	q->vt->m_alpha.min = s_amin;
	q->vt->m_alpha.max = s_amax;
	q->vt->m_alpha.valid = s_alpha_valid_after;
}
/* (GSRendererHWQuery.c's, as GSState::GetAlphaMinMax is) */
const struct gs_vt_alpha* gs_hw_alpha_min_max(gs_renderer_hw* r)
{
	if (!r->gs.m_vt.m_alpha.valid)
	{
		const gs_draw_query q = gs_state_draw_query(&r->gs);
		gs_draw_calc_alpha_min_max(&q, 0, GS_INVALID_ALPHA_MINMAX);
	}
	return &r->gs.m_vt.m_alpha;
}
bool gs_draw_sprites_without_gaps(const gs_draw_query* q)
{
	hh(7u);
	hh(q->prim == &s_side[s_cur].prim);
	return s_sprites_no_gaps;
}
gs_point gs_pcrtc_resolution(const gs_pcrtc* p)
{
	hh(8u);
	hh(p == &s_side[s_cur].r->gs.PCRTCDisplays);
	return s_res;
}
bool gs_hw_is_discarding_dst_rgb(gs_renderer_hw* r)
{
	hh(9u);
	hh(r == s_side[s_cur].r);
	return s_disc_rgb;
}
bool gs_hw_is_discarding_dst_alpha(const gs_renderer_hw* r)
{
	hh(10u);
	hh(r == s_side[s_cur].r);
	return s_disc_alpha;
}
bool gs_renderer_hw_is_low_bank_sprite_data(const gs_renderer_hw* r)
{
	hh(11u);
	hh(r == s_side[s_cur].r);
	return s_low_bank;
}
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	hh(12u);
	hh(dev == s_side[s_cur].dev);
	hh((u32)w);
	hh((u32)h);
	hh(format);
	hh(clear);
	return s_made ? s_side[s_cur].scratch : NULL;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	hh(13u);
	hh(dev == s_side[s_cur].dev);
	hh(hwd_tex_id(t));
}
static void hwd_copy_rect(gs_device* dev, gs_texture* sTex, gs_texture* dTex, const gs_recti* r, u32 destX, u32 destY)
{
	hh(14u);
	hh(dev == s_side[s_cur].dev);
	hh(hwd_tex_id(sTex));
	hh(hwd_tex_id(dTex));
	hh_rect((const int*)(const void*)r);
	hh(destX);
	hh(destY);
}
static void hwd_stretch_rect(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex, const gs_rectf* dRect,
	int shader, bool linear)
{
	hh(15u);
	hh(dev == s_side[s_cur].dev);
	hh(hwd_tex_id(sTex));
	hhf(sRect->x);
	hhf(sRect->y);
	hhf(sRect->z);
	hhf(sRect->w);
	hh(hwd_tex_id(dTex));
	hhf(dRect->x);
	hhf(dRect->y);
	hhf(dRect->z);
	hhf(dRect->w);
	hh((u32)shader);
	hh(linear);
}
gs_tc_readback* gs_tc_rb_of(gs_tc* tc)
{
	hh(tc == &s_tc ? 16u : 17u);
	return (gs_tc_readback*)(void*)&s_rb_tag;
}
void gs_tc_read_source(gs_tc_readback* rb, gs_tc_source* s, const int r[4])
{
	hh(18u);
	hh((void*)rb == (void*)&s_rb_tag);
	hh(s == s_side[s_cur].src);
	hh_rect(r);
}
void gs_tc_drop_sub_targets(gs_tc* tc, const gs_tc_target* rt)
{
	hh(19u);
	hh(tc == &s_tc);
	hh(rt == s_side[s_cur].rt);
}
void gs_tc_region_size(gs_tc_region r, int tw, int th, int out[2])
{
	hh(20u);
	out[0] = (int)(r.bits & 0x3ff) + tw / 3;
	out[1] = (int)((r.bits >> 32) & 0x3ff) + th / 3;
}

static struct gs_device_ops s_ops;

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMZ32, PSMZ16};
#define HWD_NPSM (sizeof(s_psms) / sizeof(s_psms[0]))

static void* hwd_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 200000;
	u32 seed, i, fails = 0, calls = 0, sw = 0, fmv = 0, paved = 0, scaled[4] = {0, 0, 0, 0};
	int k;

	gs_psm_init();
	gs_util_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];
	s_ops.copy_rect = hwd_copy_rect;
	s_ops.stretch_rect = hwd_stretch_rect;
	for (k = 0; k < 2; k++)
	{
		hwd_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwd_alloc(sizeof(gs_renderer_hw));
		s->v = (union gs_vertex*)hwd_alloc(sizeof(union gs_vertex) * HWD_NV);
		s->ctx = (gs_drawing_context*)hwd_alloc(sizeof(gs_drawing_context));
		s->tgt[0] = (gs_tc_target*)hwd_alloc(sizeof(gs_tc_target));
		s->tgt[1] = (gs_tc_target*)hwd_alloc(sizeof(gs_tc_target));
		s->from = (gs_tc_target*)hwd_alloc(sizeof(gs_tc_target));
		s->rt = (gs_tc_target*)hwd_alloc(sizeof(gs_tc_target));
		s->src = (gs_tc_source*)hwd_alloc(sizeof(gs_tc_source));
		s->tex = (gs_texture*)hwd_alloc(sizeof(gs_texture));
		s->scratch = (gs_texture*)hwd_alloc(sizeof(gs_texture));
		s->dev = (gs_device*)hwd_alloc(sizeof(gs_device));
		s->dev->m_ops = &s_ops;
		s->tgt[0]->m_dirty.items = s->tgt[0]->m_dirty.inl;
		s->tgt[0]->m_dirty.capacity = GS_DIRTY_MAX;
		s->r->gs.m_vertex.buff = s->v;
		s->r->gs.m_context = s->ctx;
		s->r->gs.PRIM = &s->prim;
		s->r->gs.m_draw_env = &s->r->gs.m_env;
	}

	for (seed = 1; seed <= n; seed++)
	{
		const u32 op = rnd_n(4);
		const bool no_rt = rnd_n(4) == 0, no_ds = rnd_n(4) != 0, sprite_tex = rnd_n(2) != 0, no_gaps = rnd_n(2) != 0;
		gs_hw_cached_ctx cc;
		gs_drawing_context ctx, next_ctx;
		GIFRegPRIM prim, env_prim;
		struct gs_vertex_trace vt;
		union gs_vertex v[HWD_NV];
		gs_dirty_rect dr[3];
		gs_tc_target tgt0, from;
		gs_tc_source src;
		gs_point tex_size;
		gs_recti mr;
		int r_draw[4], gaps;
		u32 nv, itail, ndr, vm;
		bool has_src, mipmap, process_texture, alpha_valid;
		gs_rectf *pn, *px, *tn, *tx;
		struct
		{
			int v;
			union gs_vertex verts[HWD_NV];
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the settings */
		GSConfig.UserHacks_CPUSpriteRenderBW = rnd_n(4) ? (int)rnd_n(8) : 0;
		GSConfig.UserHacks_CPUSpriteRenderLevel = (int)rnd_n(3);
		GSConfig.RR5DisplayWidth = rnd_n(2) ? 0 : 640;
		GSConfig.UserHacks_NativeScaling = (int)rnd_n(4);
		vm = rnd_n(8) ? VM_SIZE : 2u * VM_SIZE;

		/* the draw */
		memset(&cc, 0, sizeof(cc));
		cc.FRAME.FBP = rnd_n(0x200);
		cc.FRAME.FBW = rnd_n(4) ? rnd_n(8) : (rnd_n(2) ? 32 : rnd_n(64));
		cc.FRAME.PSM = s_psms[rnd_n(HWD_NPSM)];
		cc.TEX0.TBP0 = rnd_n(3) ? (cc.FRAME.FBP << 5) + 32 * (1 + rnd_n(2048)) : rnd_n(0x4000);
		cc.TEX0.TBP0 &= 0x3fff;
		cc.TEX0.TBW = rnd_n(11);
		cc.TEX0.PSM = s_psms[rnd_n(HWD_NPSM)];
		cc.TEX0.TW = 1 + rnd_n(10);
		cc.TEX0.TH = 1 + rnd_n(10);
		memset(&ctx, 0, sizeof(ctx));
		ctx.TEX1.MMAG = rnd_n(2);
		ctx.ALPHA.U64 = (u64)rnd() << 32 | rnd();
		if (rnd_n(2))
		{
			ctx.ALPHA.A = 0;
			ctx.ALPHA.B = rnd_n(2) ? 0 : 2;
			ctx.ALPHA.D = ctx.ALPHA.B;
			ctx.ALPHA.C = 2;
			ctx.ALPHA.FIX = rnd_n(2) ? 255 : rnd_n(2) ? 0x80 : 0;
		}
		memset(&next_ctx, 0, sizeof(next_ctx));
		next_ctx.TEX0.TBP0 = rnd_n(2) ? gs_frame_block_for_memory(&cc.FRAME, vm) & 0x3fff : rnd_n(0x4000);
		next_ctx.TEX1.MMAG = rnd_n(2);
		memset(&prim, 0, sizeof(prim));
		prim.TME = rnd_n(4) != 0;
		prim.ABE = rnd_n(2);
		memset(&env_prim, 0, sizeof(env_prim));
		env_prim.TME = rnd_n(2);
		env_prim.CTXT = rnd_n(2);
		memset(&vt, 0, sizeof(vt));
		vt.m_primclass = (GS_PRIM_CLASS)(rnd_n(3) ? GS_SPRITE_CLASS : rnd_n(4));
		vt.m_eq.value = rnd_n(2) ? 0xFFFFu | (rnd() << 16) : rnd();
		vt.m_filter.value = rnd_n(16);
		pn = (gs_rectf*)(void*)&vt.m_min.p;
		px = (gs_rectf*)(void*)&vt.m_max.p;
		tn = (gs_rectf*)(void*)&vt.m_min.t;
		tx = (gs_rectf*)(void*)&vt.m_max.t;
		pn->x = rnd_f(0.0f, 64.0f);
		pn->y = rnd_f(0.0f, 64.0f);
		px->x = pn->x + (float)(rnd_n(8) ? rnd_n(1024) : 0);
		px->y = pn->y + (float)(rnd_n(8) ? rnd_n(1024) : 0);
		/* a texture of the draw's size give or take one, half or quarter
		 * of it, or four times it */
		switch (rnd_n(6))
		{
			case 0: tex_size.x = (int)(px->x - pn->x) + (int)rnd_n(3) - 1; tex_size.y = (int)(px->y - pn->y) + (int)rnd_n(3) - 1; break;
			case 1: tex_size.x = 2 * (int)(px->x - pn->x); tex_size.y = 2 * (int)(px->y - pn->y); break;
			case 2: tex_size.x = (int)(px->x - pn->x) / 4; tex_size.y = (int)(px->y - pn->y) / 4; break;
			case 3: tex_size.x = (int)(px->x - pn->x) * 4 / 3; tex_size.y = (int)(px->y - pn->y) * 4 / 3; break;
			case 4: tex_size.x = 2 * (int)(px->x - pn->x); tex_size.y = (int)(px->y - pn->y) / 4; break; /* (down in x, up in y) */
			default: tex_size.x = (int)rnd_n(2048); tex_size.y = (int)rnd_n(2048); break;
		}
		tn->x = rnd_f(0.0f, 64.0f);
		tn->y = rnd_f(0.0f, 64.0f);
		tx->x = tn->x + (float)tex_size.x + (rnd_n(4) ? 0.0f : rnd_f(0.0f, 0.9f));
		tx->y = tn->y + (float)tex_size.y;
		if (rnd_n(32) == 0)
			tx->x = 3.0e9f;
		mipmap = rnd_n(2) != 0;
		process_texture = rnd_n(4) != 0;
		gaps = (int)rnd_n(4);

		/* the vertices: rows or columns of paving sprites, or not */
		nv = 2 + 2 * rnd_n(HWD_NV / 2);
		itail = rnd_n(4) ? nv : 2;
		memset(v, 0, sizeof(v));
		{
			const int dpx = 16 * (1 + (int)rnd_n(64)), dpy = 16 * (1 + (int)rnd_n(64));
			const int dt = 16 * (1 + (int)rnd_n(32));
			const bool row = rnd_n(2) != 0;
			for (i = 0; i < HWD_NV; i += 2)
			{
				v[i].f.XYZ.X = (u16)(row ? (int)(i / 2) * dpx : 0);
				v[i].f.XYZ.Y = (u16)(row ? 0 : (int)(i / 2) * dpy);
				v[i + 1].f.XYZ.X = (u16)(v[i].f.XYZ.X + dpx);
				v[i + 1].f.XYZ.Y = (u16)(v[i].f.XYZ.Y + dpy);
				v[i].f.U = (u16)(row ? 0 : (i ? v[i - 1].f.U + (rnd_n(3) ? (int)rnd_n(15) - 7 : 0) : 0));
				v[i].f.V = (u16)(row ? (i ? v[i - 1].f.V + (rnd_n(3) ? (int)rnd_n(15) - 7 : 0) : 0) : 0);
				v[i + 1].f.U = (u16)(v[i].f.U + (row ? dt : dt + (rnd_n(4) ? 0 : (int)rnd_n(40))));
				v[i + 1].f.V = (u16)(v[i].f.V + (row ? dt + (rnd_n(4) ? 0 : (int)rnd_n(40)) : dt));
				if (row && i)
					v[i].f.XYZ.Y = (u16)(v[i - 1].f.V + (rnd_n(4) ? (int)rnd_n(31) - 15 : 0));
				if (!row && i && rnd_n(8) == 0)
				{
					/* (a column stepping back, or starting where the last did) */
					switch (rnd_n(3))
					{
						case 0: v[i].f.U = (u16)rnd_n(16); break;
						case 1: v[i].f.U = v[i - 2].f.U; v[i + 1].f.U = (u16)(v[i].f.U + dt); break;
						default:
							if (v[i - 2].f.U > 32)
							{
								v[i].f.U = (u16)(16 + rnd_n(v[i - 2].f.U - 16));
								v[i + 1].f.U = (u16)(v[i].f.U + v[i - 2].f.U + (int)rnd_n(9) - 4);
							}
							break;
					}
				}
			}
			/* (a column all from one small U, of small spans) */
			if (!row && rnd_n(4) == 0)
			{
				const u16 u0 = (u16)rnd_n(16);
				for (i = 0; i < HWD_NV; i += 2)
				{
					v[i].f.U = u0;
					v[i + 1].f.U = (u16)(u0 + 1 + rnd_n(31));
				}
			}
			mr.x = 0;
			mr.y = 0;
			mr.z = rnd_n(4) ? dpx >> 4 : (int)rnd_n(64);
			mr.w = rnd_n(4) ? dpy >> 4 : (int)rnd_n(64);
		}
		r_draw[0] = (int)rnd_n(64);
		r_draw[1] = (int)rnd_n(2048);
		r_draw[2] = r_draw[0] + (int)rnd_n(1024);
		r_draw[3] = rnd_n(8) ? r_draw[1] + (int)rnd_n(2048) : 1024 + (int)rnd_n(2);

		/* the target under the texture and its dirty rectangles; the
		 * source, the target it is from */
		s_pick[0] = (int)rnd_n(3) - 1;
		s_pick[1] = (int)rnd_n(3) - 1;
		memset(&tgt0, 0, sizeof(tgt0));
		tgt0.m_TEX0.PSM = rnd_n(2) ? cc.TEX0.PSM : s_psms[rnd_n(HWD_NPSM)];
		tgt0.m_TEX0.TBW = rnd_n(2) ? cc.TEX0.TBW : rnd_n(11);
		tgt0.m_base_block = rnd_n(2) ? cc.TEX0.TBP0 : rnd_n(0x4000);
		tgt0.m_32_bits_fmt = rnd_n(2) != 0;
		ndr = rnd_n(4);
		memset(dr, 0, sizeof(dr));
		for (i = 0; i < ndr; i++)
		{
			int d[4];
			d[0] = (int)rnd_n(128);
			d[1] = (int)rnd_n(128);
			d[2] = d[0] + (int)rnd_n(rnd_n(2) ? 64 : 1024);
			d[3] = d[1] + (int)rnd_n(rnd_n(2) ? 64 : 1024);
			memcpy(&dr[i].r, d, sizeof(d));
		}
		s_cov[0] = (int)rnd_n(128);
		s_cov[1] = (int)rnd_n(128);
		s_cov[2] = s_cov[0] + (int)rnd_n(256);
		s_cov[3] = s_cov[1] + (int)rnd_n(256);
		memset(&from, 0, sizeof(from));
		from.m_downscaled = rnd_n(2) != 0;
		{
			gs_recti* const valid = (gs_recti*)(void*)&from.m_valid;
			valid->x = 0;
			valid->y = 0;
			valid->z = (int)rnd_n(2048);
			valid->w = rnd_n(2) ? (int)rnd_n(2048) : 2 * tex_size.y + (int)rnd_n(2);
		}
		memset(&src, 0, sizeof(src));
		has_src = rnd_n(8) != 0;
		src.m_target = rnd_n(3) == 0;
		src.m_region.bits = rnd_n(2) ? 0 : ((u64)rnd() << 32 | rnd());
		src.m_unscaled_size.x = (int)rnd_n(2048);
		src.m_unscaled_size.y = (int)rnd_n(2048);

		/* the answers */
		s_mipmap_draw = rnd_n(4) == 0;
		s_opaque = rnd_n(4) != 0;
		s_sprites_no_gaps = rnd_n(2) != 0;
		s_disc_rgb = rnd_n(2) != 0;
		s_disc_alpha = rnd_n(2) != 0;
		s_low_bank = rnd_n(2) != 0;
		s_made = rnd_n(4) != 0;
		s_amin = rnd_n(2) ? 0x80 : (int)rnd_n(256);
		s_amax = rnd_n(2) ? 0x80 : rnd_n(2) ? 0 : (int)rnd_n(256);
		s_alpha_valid_after = rnd_n(2) != 0;
		alpha_valid = rnd_n(2) != 0;
		s_res.x = rnd_n(2) ? (int)rnd_n(1024) : 4096;
		/* (a downscale that passes every gate up to whether it may be one) */
		if (op == 3 && rnd_n(2))
		{
			ctx.TEX1.MMAG = 0;
			env_prim.TME = 1;
			next_ctx.TEX0.TBP0 = gs_frame_block_for_memory(&cc.FRAME, vm) & 0x3fff;
			next_ctx.TEX1.MMAG = 1;
			from.m_downscaled = rnd_n(4) == 0;
			cc.TEX0.TBW = cc.FRAME.FBW + rnd_n(2);
			cc.TEX0.PSM = rnd_n(2) ? PSMCT32 : PSMCT16;
			prim.TME = 1;
			s_mipmap_draw = false;
			vt.m_primclass = GS_SPRITE_CLASS;
			if (cc.TEX0.TBP0 == gs_frame_block_for_memory(&cc.FRAME, vm))
				cc.TEX0.TBP0 ^= 32;
		}
		/* (a dirty rectangle of the first block read) */
		if (ndr && rnd_n(2))
		{
			int d[4];
			d[0] = s_cov[0];
			d[1] = s_cov[1];
			d[2] = s_cov[0] + 1;
			d[3] = s_cov[1] + 1;
			memcpy(&dr[0].r, d, sizeof(d));
			tgt0.m_base_block = cc.TEX0.TBP0;
			tgt0.m_TEX0.TBW = cc.TEX0.TBW;
			tgt0.m_TEX0.PSM = cc.TEX0.PSM;
		}
		s_res.y = (int)rnd_n(1024);

		for (k = 0; k < 2; k++)
		{
			hwd_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_tc_target* const tgt_dirty = s->tgt[0];
			r->hw.m_cached_ctx = cc;
			*s->ctx = ctx;
			r->gs.m_env.CTXT[0] = next_ctx;
			r->gs.m_env.CTXT[1] = next_ctx;
			r->gs.m_env.CTXT[1].TEX0.TBP0 ^= 1; /* (the other context another) */
			r->gs.m_env.CTXT[1].TEX1.MMAG ^= 1;
			r->gs.m_env.PRIM = env_prim;
			s->prim = prim;
			r->gs.m_vt = vt;
			r->gs.m_vt.m_alpha.valid = alpha_valid;
			r->gs.m_vt.m_alpha.min = 7;
			r->gs.m_vt.m_alpha.max = 9;
			memcpy(s->v, v, sizeof(v));
			r->gs.m_vertex.next = nv;
			r->gs.m_index.tail = itail;
			*(gs_recti*)(void*)&r->gs.m_r = mr;
			r->gs.m_mem.lm.m_vm_bytes = vm;
			r->gs.m_mipmap = mipmap;
			r->gs.m_process_texture = process_texture;
			r->gs.m_primitive_covers_without_gaps = gaps;
			*tgt_dirty = tgt0;
			tgt_dirty->m_dirty.items = tgt_dirty->m_dirty.inl;
			tgt_dirty->m_dirty.capacity = GS_DIRTY_MAX;
			tgt_dirty->m_dirty.count = ndr;
			memcpy(tgt_dirty->m_dirty.inl, dr, sizeof(dr));
			*s->from = from;
			*s->src = src;
			s->src->m_texture = (GS_TC_TEX*)s->tex;
			s->src->m_from_target = (seed & 3) ? s->from : NULL;
			s->tex->m_size.x = 1 << cc.TEX0.TW;
			s->tex->m_size.y = 1 << cc.TEX0.TH;
			g_gs_device_c = s->dev;

			s_cur = k;
			s_calls = 0;
			s_picks = 0;
			switch (op)
			{
				case 0:
					out[k].v = k == 0 ? gs_hw_can_use_sw_prim_render(r, no_rt, no_ds, sprite_tex) : ref_can_use_sw_prim_render(r, no_rt, no_ds, sprite_tex);
					break;
				case 1:
					out[k].v = k == 0 ? gs_hw_oi_blit_fmv(r, s->rt, has_src ? s->src : NULL, r_draw)
						: ref_oi_blit_fmv(r, s->rt, has_src ? s->src : NULL, r_draw);
					break;
				case 2:
					out[k].v = k == 0 ? gs_hw_texture_covers_without_gaps_not_equal(r) : ref_texture_covers_without_gaps_not_equal(r);
					break;
				default:
					out[k].v = k == 0 ? gs_hw_is_scaling_draw(r, has_src ? s->src : NULL, no_gaps)
						: ref_is_scaling_draw(r, has_src ? s->src : NULL, no_gaps);
					break;
			}
			memcpy(out[k].verts, s->v, sizeof(v));
			out[k].calls = s_calls;
		}
		calls++;
		sw += op == 0 && out[0].v;
		fmv += op == 1 && !out[0].v;
		paved += op == 2 && out[0].v;
		if (op == 3)
			scaled[out[0].v + 1]++;
		if ((out[0].v != out[1].v || memcmp(out[0].verts, out[1].verts, sizeof(v)) != 0 || out[0].calls != out[1].calls)
			&& fails++ < 12)
			printf("FAIL seed %u op %u (%d against %d)\n", seed, op, out[0].v, out[1].v);
	}
	printf("%s: gshwdrawtests, %u draws (%u for the CPU, %u FMVs blitted, %u paved, scaling: %u at size, %u down, %u up), "
		   "%u differ\n",
		fails ? "FAIL" : "PASS", calls, sw, fmv, paved, scaled[0], scaled[2], scaled[3], fails);
	return fails != 0;
}
