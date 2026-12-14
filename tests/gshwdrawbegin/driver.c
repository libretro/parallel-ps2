/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawBegin.c against the C++ it replaces (reference.cpp). The
 * start of a draw runs from registers, a trace and a renderer state all
 * random: RR5's native depth view refreshed or not (its targets there or
 * not, made or not), bad frames, channel shuffles repeated or not, DATE
 * on 24 bits, the alpha test made a no-op and the coverage alpha's tests
 * folded, VR's buffers, the colour clip target resolved, the CPU's
 * sprites and the draw's rect, points and empty ranges included. What the
 * start asks of the rest of the renderer and the texture cache are
 * stand-ins that answer the same for both sides. Both take the same call
 * from the same state; whether the draw goes on, what is handed on, the
 * registers cached, the rects, the renderer's and the targets' fields
 * changed and every call made must match. */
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
#include "GS/Renderers/HW/GSTCCreate.h"
#include "GS/Renderers/HW/GSTCLookup.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureBase.h"

bool ref_draw_begin(gs_renderer_hw* r, gs_hw_draw_start* d);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
gs_device* g_gs_device_c;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static gs_local_memory s_lm;
static const int s_env_tag[2] = {1, 2};
static void RETRO_CALLCONV hwb_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwb_log;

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

/* the full depth, its colour, the native view, the colour clip target,
 * the colour clip's old target */
#define HWB_NTEX 5
#define HWB_NTGT 4
typedef struct hwb_side
{
	gs_renderer_hw* r;
	gs_device* dev;
	gs_texture* tex[HWB_NTEX];
	gs_tc_target* tgt[HWB_NTGT];
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
} hwb_side;
static hwb_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	bool full, colour, native, made, bad, possible, identity, covered, gpu_clut, alpha_test, coverage, vr_rt, rt_written,
		depth_passing, cpu, cpu_done;
	u32 fm_flip, zm_set;
	float tex_scale;
} s_a;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hhf(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	hh(u);
}
static u32 hwb_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWB_NTEX; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hwb_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < HWB_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static gs_renderer_hw* hwb_r(void) { return s_side[s_cur].r; }
static void hwb_tex0(const GIFRegTEX0* t)
{
	hh(t->TBP0);
	hh(t->TBW);
	hh(t->PSM);
}

/* --- the stand-ins ------------------------------------------------------- */
void gs_hw_restore_scissor(gs_renderer_hw* r)
{
	hh(1u);
	hh(r == hwb_r());
}
gs_tc_target* gs_tc_find_depth_target(gs_fast_list* dss, u32 BP)
{
	hh(2u);
	hh(dss == s_tc.lists[1]);
	hh(BP);
	return s_a.full ? s_side[s_cur].tgt[0] : NULL;
}
gs_tc_target* gs_tc_get_exact_target(gs_fast_list* l, u32 BP, u32 BW, u32 end_bp)
{
	hh(3u);
	hh(l == &s_tc.dst[GS_TC_RENDER_TARGET]);
	hh(BP);
	hh(BW);
	hh(end_bp);
	return s_a.colour ? s_side[s_cur].tgt[1] : NULL;
}
const gs_tc_lookup_env* gs_tc_lookup_env_of(gs_tc* tc)
{
	hh(4u);
	hh(tc == &s_tc);
	return (const gs_tc_lookup_env*)(const void*)&s_env_tag[0];
}
const gs_tc_create_env* gs_tc_create_env_of(gs_tc* tc)
{
	hh(5u);
	hh(tc == &s_tc);
	return (const gs_tc_create_env*)(const void*)&s_env_tag[1];
}
gs_tc_target* gs_tc_find_target(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a)
{
	u32 i;
	hh(6u);
	hh((const void*)e == (const void*)&s_env_tag[0]);
	hwb_tex0(&a->TEX0);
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
	/* the native view, or the colour clip's old target */
	if (a->type == GS_TC_DEPTH_STENCIL)
		return s_a.native ? s_side[s_cur].tgt[2] : NULL;
	return s_a.native ? s_side[s_cur].tgt[3] : NULL;
}
static gs_tc_target* hwb_new(u32 kind, const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src)
{
	u32 i;
	hh(kind);
	hh((const void*)e == (const void*)&s_env_tag[1]);
	hwb_tex0(&TEX0);
	hh((u32)size[0]);
	hh((u32)size[1]);
	hh((u32)valid_size[0]);
	hh((u32)valid_size[1]);
	hhf(scale);
	hh((u32)type);
	hh(used);
	hh(fbmask);
	hh(is_frame);
	hh(preload);
	hh(preserve_target);
	for (i = 0; i < 4; i++)
		hh((u32)draw_rect[i]);
	hh(src != NULL);
	return s_a.made ? s_side[s_cur].tgt[2] : NULL;
}
gs_tc_target* gs_tc_new_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src)
{
	return hwb_new(7u, e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target, draw_rect, src);
}
gs_tc_target* gs_tc_new_target_at(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src, u32 bp, u32 bytes)
{
	hh(bp);
	hh(bytes);
	return hwb_new(8u, e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target, draw_rect, src);
}
void gs_tc_target_update_validity(gs_tc_target* t, const int r[4], bool can_resize)
{
	hh(9u);
	hh(hwb_tgt_id(t));
	hh((u32)r[0]);
	hh((u32)r[1]);
	hh((u32)r[2]);
	hh((u32)r[3]);
	hh(can_resize);
}
bool gs_renderer_hw_is_bad_frame(gs_renderer_hw* r)
{
	hh(10u);
	hh(r == hwb_r());
	return s_a.bad;
}
bool gs_hw_is_possible_channel_shuffle(const gs_renderer_hw* r)
{
	hh(11u);
	hh(r == hwb_r());
	return s_a.possible;
}
bool gs_hw_is_channel_shuffle_identity(const gs_renderer_hw* r, bool position)
{
	hh(12u);
	hh(r == hwb_r());
	hh(position);
	return s_a.identity;
}
bool gs_hw_channel_shuffle_covered(const gs_renderer_hw* r)
{
	hh(13u);
	hh(r == hwb_r());
	return s_a.covered;
}
void gs_clut_read32_gpu(gs_clut* c, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	hh(14u);
	hh((void*)c == (void*)&hwb_r()->gs.m_mem.m_clut);
	hh((u32)TEX0->U64);
	hh((u32)(TEX0->U64 >> 32));
	hh((u32)TEXA->U64);
	c->gpu_current = s_a.gpu_clut ? (struct gs_texture*)s_side[s_cur].tex[0] : NULL;
}
void gs_draw_calc_alpha_min_max(const gs_draw_query* q, int tex_min, int tex_max)
{
	hh(15u);
	hh(q->prim == s_side[s_cur].prim);
	hh((u32)tex_min);
	hh((u32)tex_max);
}
bool gs_draw_try_alpha_test(const gs_draw_query* q, u32* fm, u32* zm)
{
	hh(16u);
	hh(q->prim == s_side[s_cur].prim);
	hh(*fm);
	hh(*zm);
	*fm ^= s_a.fm_flip;
	*zm = s_a.zm_set;
	return s_a.alpha_test;
}
bool gs_draw_is_coverage_alpha(const gs_draw_query* q)
{
	hh(17u);
	hh(q->prim == s_side[s_cur].prim);
	return s_a.coverage;
}
void gs_hw_vr_depth_drawn(gs_renderer_hw* r, u32 fbp, u32 zbp, u32 zpsm)
{
	hh(18u);
	hh(r == hwb_r());
	hh(fbp);
	hh(zbp);
	hh(zpsm);
}
void gs_hw_vr_color_drawn(gs_renderer_hw* r, u32 fbp)
{
	hh(19u);
	hh(r == hwb_r());
	hh(fbp);
}
bool gs_hw_is_rt_written(gs_renderer_hw* r)
{
	hh(20u);
	hh(r == hwb_r());
	return s_a.rt_written;
}
bool gs_hw_is_depth_always_passing(const gs_renderer_hw* r)
{
	hh(21u);
	hh(r == hwb_r());
	return s_a.depth_passing;
}
float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r)
{
	hh(22u);
	hh(r == hwb_r());
	return s_a.tex_scale;
}
bool gs_hw_can_use_sw_prim_render(gs_renderer_hw* r, bool no_rt, bool no_ds, bool draw_sprite_tex)
{
	hh(23u);
	hh(r == hwb_r());
	hh(no_rt);
	hh(no_ds);
	hh(draw_sprite_tex);
	return s_a.cpu;
}
static bool hwb_sw_prim_render(struct gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer)
{
	hh(24u);
	hh(r == hwb_r());
	hh(invalidate_tc);
	hh(add_ee_transfer);
	return s_a.cpu_done;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	hh(25u);
	hh(dev == s_side[s_cur].dev);
	hh(hwb_tex_id(t));
}
static void hwb_stretch_rect(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex, const gs_rectf* dRect,
	int shader, bool linear)
{
	hh(26u);
	hh(dev == s_side[s_cur].dev);
	hh(hwb_tex_id(sTex));
	hh(hwb_tex_id(dTex));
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

static struct gs_device_ops s_dev_ops;

static void* hwb_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

/* A float of the trace near an edge of a pixel, or anywhere */
static float hwb_pos(void)
{
	static const float frac[] = {-0.5f, 0.0f, 0.25f, 0.4999f, 0.5f, 0.75f};
	const u32 k = rnd_n(4);
	if (k == 0)
		return rnd_f(-64.0f, 1200.0f);
	return (float)((int)rnd_n(1100) - 30) + frac[rnd_n(6)];
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static GSDrawingEnvironment env0;
	static gs_drawing_context ctx0;
	static GIFRegPRIM prim0;
	static gs_hw_draw_config conf0;
	u32 seed, i, fails = 0, calls = 0, gone_on = 0, rr5 = 0, colclip = 0, cpu = 0, shuffles = 0, folded = 0, points = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];
	s_tc.host.mem = &s_lm;
	s_dev_ops.stretch_rect = hwb_stretch_rect;
	for (k = 0; k < 2; k++)
	{
		hwb_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwb_alloc(sizeof(gs_renderer_hw));
		s->dev = (gs_device*)hwb_alloc(sizeof(gs_device));
		s->dev->m_ops = &s_dev_ops;
		for (i = 0; i < HWB_NTEX; i++)
			s->tex[i] = (gs_texture*)hwb_alloc(sizeof(gs_texture));
		for (i = 0; i < HWB_NTGT; i++)
			s->tgt[i] = (gs_tc_target*)hwb_alloc(sizeof(gs_tc_target));
		s->ctx = (gs_drawing_context*)hwb_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hwb_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hwb_alloc(sizeof(GSDrawingEnvironment));
	}

	for (seed = 1; seed <= n; seed++)
	{
		bool rr5_frame, channel_shuffle, partial, page_copy, vr, colclip_on, full_tex;
		u32 last_fbmsk, last_fbp, last_end, vm_bytes, primclass;
		int last_draw[2];
		gs_int2 tsize[HWB_NTEX];
		float pmin[4], pmax[4];
		u64 rr5_drawn;
		int sc[4], area[4];
		struct
		{
			bool ret;
			gs_hw_draw_start d;
			gs_hw_cached_ctx cc;
			int m_r[4], m_r_ns[4];
			gs_vec4i written;
			u64 rr5;
			bool snapped, field_rows, shuffle;
			u32 colclip;
			int last_draw[2];
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the settings, the registers */
		rr5_frame = rnd_n(3) == 0;
		vm_bytes = rnd_n(3) == 0 ? 2u * VM_SIZE : VM_SIZE;
		GSConfig.RR5DisplayWidth = rnd_n(3) == 0 ? 0 : rnd_n(2) ? 720 : 640;
		GSConfig.RR5DisplayMode = rnd_n(3);
		GSConfig.PreloadFrameWithGSData = rnd_n(2);
		rnd_bytes(&env0, sizeof(env0));
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		rnd_bytes(&prim0, sizeof(prim0));
		if (rr5_frame)
		{
			/* a menu: page 140's Z, a frame below 512 */
			static const u32 pages[] = {0, 70, 140, 1, 200, 511, 512, 600};
			ctx0.FRAME.FBP = pages[rnd_n(8)];
			ctx0.ZBUF.ZBP = rnd_n(4) ? 140 : 141;
		}
		ctx0.FRAME.PSM = rnd_n(3) ? (rnd_n(2) ? PSMCT32 : PSMCT24) : rnd_n(64);
		ctx0.TEX0.PSM = rnd_n(2) ? PSMT8 : rnd_n(64);
		ctx0.TEST.ATE = rnd_n(3) != 0;
		ctx0.TEST.ATST = rnd_n(8);
		ctx0.TEST.AREF = rnd_n(2) ? (rnd_n(2) ? 128 : 127 + rnd_n(3)) : rnd_n(256);
		ctx0.TEST.DATE = rnd_n(3) == 0;
		ctx0.TEST.ZTE = rnd_n(4) != 0;
		ctx0.ZBUF.ZMSK = rnd_n(3) == 0;
		if (rnd_n(3) == 0)
			ctx0.FRAME.FBMSK = 0;
		sc[0] = (int)rnd_n(64);
		sc[1] = (int)rnd_n(64);
		sc[2] = sc[0] + (int)rnd_n(1100);
		sc[3] = sc[1] + (int)rnd_n(1100);
		primclass = rnd_n(4);
		for (i = 0; i < 2; i++)
		{
			pmin[i] = hwb_pos();
			pmax[i] = rnd_n(4) == 0 ? pmin[i] : rnd_n(2) ? pmin[i] + rnd_f(0.0f, 2.0f) : hwb_pos();
		}
		pmin[2] = pmin[3] = pmax[2] = pmax[3] = 0.0f;
		channel_shuffle = rnd_n(3) == 0;
		partial = rnd_n(3) == 0;
		page_copy = rnd_n(2) != 0;
		last_fbmsk = rnd_n(2) ? ctx0.FRAME.FBMSK : rnd();
		last_fbp = rnd_n(0x4000);
		last_end = last_fbp + rnd_n(0x2000);
		{
			/* the shuffle's range at the frame's block, its edges exact */
			const u32 fb = gs_frame_block_for_memory(&ctx0.FRAME, vm_bytes);
			const u32 k = rnd_n(4);
			if (k == 1)
				last_fbp = fb;
			else if (k == 2)
				last_end = fb;
			else if (k == 3)
				last_end = fb + 1;
		}
		vr = rnd_n(2) != 0;
		colclip_on = rnd_n(2) != 0;
		full_tex = rnd_n(4) != 0;
		rr5_drawn = rnd_n(2) ? 0 : (u64)(s64)(int)rnd_n(5);
		for (i = 0; i < 2; i++)
			last_draw[i] = (int)rnd_n(5);
		for (i = 0; i < HWB_NTEX; i++)
		{
			tsize[i].x = 1 + (int)rnd_n(2048);
			tsize[i].y = 1 + (int)rnd_n(2048);
		}
		for (i = 0; i < 4; i++)
			area[i] = (int)rnd_n(1024);
		rnd_bytes(&conf0, sizeof(conf0));
		if (rnd_n(2))
			conf0.colclip_frame.FBP = ctx0.FRAME.FBP;
		if (rnd_n(4) == 0)
			ctx0.TEX0.TBP0 = conf0.colclip_frame.FBP << 5;

		/* the answers */
		s_a.full = rnd_n(4) != 0;
		/* (a depth target with no texture is copied into by neither
		 * version: both read its size first) */
		s_a.colour = rnd_n(2) != 0 && full_tex;
		s_a.native = rnd_n(2) != 0;
		s_a.made = rnd_n(3) != 0;
		s_a.bad = rnd_n(16) == 0;
		s_a.possible = rnd_n(2) != 0;
		s_a.identity = rnd_n(2) != 0;
		s_a.covered = rnd_n(2) != 0;
		s_a.gpu_clut = rnd_n(2) != 0;
		s_a.alpha_test = rnd_n(4) == 0;
		s_a.fm_flip = rnd_n(2) ? 0 : rnd();
		s_a.zm_set = rnd_n(2) ? 0 : 0xffffffffu;
		s_a.coverage = rnd_n(2) != 0;
		s_a.rt_written = rnd_n(4) != 0;
		s_a.depth_passing = rnd_n(2) != 0;
		s_a.cpu = rnd_n(6) == 0;
		s_a.cpu_done = rnd_n(2) != 0;
		s_a.tex_scale = rnd_f(1.0f, 4.0f);
		(void)s_a.vr_rt;

		for (k = 0; k < 2; k++)
		{
			hwb_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_hw_draw_start d;

			s->dev->m_colclip_rt = colclip_on ? s->tex[3] : NULL;
			g_gs_device_c = s->dev;
			s_lm.m_vm_bytes = vm_bytes;
			for (i = 0; i < HWB_NTEX; i++)
				s->tex[i]->m_size = tsize[i];
			for (i = 0; i < HWB_NTGT; i++)
			{
				memset(s->tgt[i], 0, sizeof(*s->tgt[i]));
				s->tgt[i]->m_texture = (GS_TC_TEX*)s->tex[i == 3 ? 4 : i];
				s->tgt[i]->m_scale = (float)(1 + i);
			}
			if (!full_tex)
				s->tgt[0]->m_texture = NULL;
			s->tgt[0]->m_last_draw = last_draw[0];
			s->tgt[1]->m_last_draw = last_draw[1];

			*s->env = env0;
			*s->ctx = ctx0;
			memcpy(&s->ctx->scissor.in, sc, sizeof(sc));
			*s->prim = prim0;
			memset(&r->gs.m_mem, 0, sizeof(r->gs.m_mem));
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;
			r->gs.m_draw_env = s->env;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			memcpy(&r->gs.m_vt.m_min.p, pmin, sizeof(pmin));
			memcpy(&r->gs.m_vt.m_max.p, pmax, sizeof(pmax));
			r->gs.m_vt.m_primclass = (GS_PRIM_CLASS)primclass;
			r->gs.m_present.vr_active = vr;
			r->gs.m_channel_shuffle = channel_shuffle;
			memset(&r->gs.m_r, 0x11, sizeof(r->gs.m_r));
			memset(&r->gs.m_r_no_scissor, 0x22, sizeof(r->gs.m_r_no_scissor));

			memset(&r->hw.m_cached_ctx, 0x33, sizeof(r->hw.m_cached_ctx));
			memcpy(&r->hw.m_conf, &conf0, sizeof(conf0));
			memcpy(&r->hw.m_conf.colclip_update_area, area, sizeof(area));
			r->hw.m_rr5_native_depth_draw = rr5_drawn;
			r->hw.m_channel_shuffle_partial = partial;
			r->hw.m_channel_shuffle_page_copy = page_copy;
			memset(&r->hw.m_channel_shuffle_written, 0x44, sizeof(r->hw.m_channel_shuffle_written));
			r->hw.m_last_channel_shuffle_fbmsk = last_fbmsk;
			r->hw.m_last_channel_shuffle_fbp = last_fbp;
			r->hw.m_last_channel_shuffle_end_block = last_end;
			r->hw.m_sprite_edges_snapped = true;
			r->hw.m_field_rows = true;
			r->hw.SwPrimRender = hwb_sw_prim_render;

			s_cur = k;
			s_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			memset(&d, 0, sizeof(d));
			out[k].ret = k == 0 ? gs_hw_draw_begin(r, &d) : ref_draw_begin(r, &d);
			out[k].d = d;
			out[k].cc = r->hw.m_cached_ctx;
			memcpy(out[k].m_r, &r->gs.m_r, sizeof(out[k].m_r));
			memcpy(out[k].m_r_ns, &r->gs.m_r_no_scissor, sizeof(out[k].m_r_ns));
			out[k].written = r->hw.m_channel_shuffle_written;
			out[k].rr5 = r->hw.m_rr5_native_depth_draw;
			out[k].snapped = r->hw.m_sprite_edges_snapped;
			out[k].field_rows = r->hw.m_field_rows;
			out[k].shuffle = r->gs.m_channel_shuffle;
			out[k].colclip = hwb_tex_id(s->dev->m_colclip_rt);
			out[k].last_draw[0] = s->tgt[0]->m_last_draw;
			out[k].last_draw[1] = s->tgt[1]->m_last_draw;
			out[k].calls = s_calls;
		}
		calls++;
		gone_on += out[0].ret;
		rr5 += out[0].rr5 != rr5_drawn;
		colclip += colclip_on && !out[0].colclip;
		cpu += s_a.cpu && s_a.cpu_done && !out[0].ret;
		shuffles += channel_shuffle && !out[0].shuffle;
		folded += ctx0.TEST.ATE && !out[0].cc.TEST.ATE;
		points += out[0].ret && primclass == GS_POINT_CLASS;
		if ((out[0].ret != out[1].ret || (out[0].ret && memcmp(&out[0].d, &out[1].d, sizeof(out[0].d)) != 0)
				|| memcmp(&out[0].cc, &out[1].cc, sizeof(out[0].cc)) != 0
				|| memcmp(out[0].m_r, out[1].m_r, sizeof(out[0].m_r)) != 0
				|| memcmp(out[0].m_r_ns, out[1].m_r_ns, sizeof(out[0].m_r_ns)) != 0
				|| memcmp(&out[0].written, &out[1].written, sizeof(out[0].written)) != 0 || out[0].rr5 != out[1].rr5
				|| out[0].snapped != out[1].snapped || out[0].field_rows != out[1].field_rows
				|| out[0].shuffle != out[1].shuffle || out[0].colclip != out[1].colclip
				|| out[0].last_draw[0] != out[1].last_draw[0] || out[0].last_draw[1] != out[1].last_draw[1]
				|| out[0].calls != out[1].calls)
			&& fails++ < 12)
		{
			printf("FAIL seed %u\n", seed);
			if (getenv("HWB_DEBUG"))
				printf(" ret %d/%d d %d cc %d r %d rns %d wr %d rr5 %d snap %d fr %d sh %d cc %u/%u ld %d calls %d\n", out[0].ret,
					out[1].ret, out[0].ret && memcmp(&out[0].d, &out[1].d, sizeof(out[0].d)) != 0,
					memcmp(&out[0].cc, &out[1].cc, sizeof(out[0].cc)) != 0, memcmp(out[0].m_r, out[1].m_r, 16) != 0,
					memcmp(out[0].m_r_ns, out[1].m_r_ns, 16) != 0, memcmp(&out[0].written, &out[1].written, 16) != 0,
					out[0].rr5 != out[1].rr5, out[0].snapped != out[1].snapped, out[0].field_rows != out[1].field_rows,
					out[0].shuffle != out[1].shuffle, out[0].colclip, out[1].colclip,
					out[0].last_draw[0] != out[1].last_draw[0], out[0].calls != out[1].calls);
		}
	}
	printf("%s: gshwdrawbegin, %u draws (%u go on, %u of points; %u RR5 native depth views made, %u colour clips resolved, %u "
		   "taken by the CPU, %u shuffles ended, %u alpha tests dropped), %u differ\n",
		fails ? "FAIL" : "PASS", calls, gone_on, points, rr5, colclip, cpu, shuffles, folded, fails);
	return fails != 0;
}
