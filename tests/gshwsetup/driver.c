/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWSetup.c against the C++ it replaces (reference.cpp): random
 * draws of every primitive class, with every mix of device features and
 * settings, Ridge Racer V's display surface, indices flat, paired, or
 * not, a texture read from the target in every clamp mode, and the draw's
 * clean up with or without a moved scissor or changed buffers. Both sides
 * take the same call from the same state; what each leaves (the draw's
 * configuration, its vertices, the contexts, the cached registers) and
 * what it answers must match, with every call made into the texture
 * cache, the scissor and the vertex rewriting. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSDrawQuery.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/Common/GSDeviceBase.h"

bool ref_verify_indices(gs_renderer_hw* r);
void ref_setup_ia(gs_renderer_hw* r, float target_scale, float sx, float sy);
bool ref_can_use_tex_is_fb(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex, const gs_tex_minmax* tmm);
void ref_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src);
void ref_reset_states(gs_renderer_hw* r);
void ref_offset_draw(gs_renderer_hw* r, s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hwu_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwu_log;

#define HWU_NV 24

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

typedef struct hwu_side
{
	gs_renderer_hw* r;
	union gs_vertex* v;
	u16* index;
	gs_drawing_context* ctx;
	gs_drawing_context* moved;
	GIFRegPRIM prim;
	gs_tc_source* src;
	gs_tc_target* rt;
} hwu_side;
static hwu_side s_side[2];
static int s_cur;

static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
gs_device* g_gs_device_c;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }

void gs_tc_drop_temporary(gs_tc* tc)
{
	hh(1u);
	hh(tc == &s_tc);
}
void gs_ctx_scissor(const GIFRegSCISSOR* scissor, const GIFRegXYOFFSET* xyoffset, int in[4], int cull[4], int xyof[4])
{
	int i;
	hh(2u);
	hh(scissor == &s_side[s_cur].ctx->SCISSOR ? 3u : scissor == &s_side[s_cur].moved->SCISSOR ? 4u : 5u);
	hh(xyoffset == &s_side[s_cur].ctx->XYOFFSET ? 3u : xyoffset == &s_side[s_cur].moved->XYOFFSET ? 4u : 5u);
	for (i = 0; i < 4; i++)
	{
		in[i] = (int)(scissor->U32[i & 1] >> (i * 3)) + (int)xyoffset->OFX;
		cull[i] = in[i] ^ 0x55;
		xyof[i] = (int)xyoffset->OFY + i;
	}
}
void gs_hw_expand_line_indices(gs_renderer_hw* r)
{
	hh(6u);
	hh(r == s_side[s_cur].r);
}
void gs_hw_lines_to_sprites(gs_renderer_hw* r)
{
	hh(7u);
	hh(r == s_side[s_cur].r);
}

static void side_init(hwu_side* s)
{
	s->r = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	s->v = (union gs_vertex*)memalign_alloc(32, sizeof(union gs_vertex) * HWU_NV);
	s->index = (u16*)memalign_alloc(32, sizeof(u16) * HWU_NV * 3);
	s->ctx = (gs_drawing_context*)memalign_alloc(32, sizeof(gs_drawing_context));
	s->moved = (gs_drawing_context*)memalign_alloc(32, sizeof(gs_drawing_context));
	s->src = (gs_tc_source*)memalign_alloc(64, sizeof(gs_tc_source));
	s->rt = (gs_tc_target*)memalign_alloc(64, sizeof(gs_tc_target));
	s->r->gs.m_vertex.buff = s->v;
	s->r->gs.m_index.buff = s->index;
	s->r->gs.m_context = s->ctx;
	s->r->gs.PRIM = &s->prim;
}
static void side_free(hwu_side* s)
{
	memalign_free(s->rt);
	memalign_free(s->src);
	memalign_free(s->moved);
	memalign_free(s->ctx);
	memalign_free(s->index);
	memalign_free(s->v);
	memalign_free(s->r);
}

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMZ32, PSMZ16};
#define HWU_NPSM (sizeof(s_psms) / sizeof(s_psms[0]))

/* What a side left, its own pointers as which they are */
typedef struct hwu_out
{
	bool b;
	gs_hw_draw_config conf;
	union gs_vertex v[HWU_NV];
	gs_drawing_context ctx, moved;
	u32 moved_left;
	GIFRegFRAME frame;
	GIFRegZBUF zbuf;
	u32 calls;
} hwu_out;
static void hwu_out_of(const hwu_side* s, hwu_out* o)
{
	memcpy(&o->conf, &s->r->hw.m_conf, sizeof(o->conf));
	o->conf.verts = (const union gs_vertex*)(size_t)(s->r->hw.m_conf.verts == s->v ? 1 : s->r->hw.m_conf.verts ? 2 : 0);
	o->conf.indices = (const u16*)(size_t)(s->r->hw.m_conf.indices == s->index ? 1 : s->r->hw.m_conf.indices ? 2 : 0);
	memcpy(o->v, s->v, sizeof(o->v));
	memcpy(&o->ctx, s->ctx, sizeof(o->ctx));
	memcpy(&o->moved, s->moved, sizeof(o->moved));
	o->moved_left = s->r->hw.m_scissor_moved == s->moved ? 1u : s->r->hw.m_scissor_moved ? 2u : 0u;
	o->frame = s->r->hw.m_cached_ctx.FRAME;
	o->zbuf = s->r->hw.m_cached_ctx.ZBUF;
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static hwu_out out[2];
	static gs_hw_draw_config conf0;
	u32 seed, i, fails = 0, calls = 0, expanded = 0, verified = 0, texfb = 0, offsets = 0, divided = 0;
	int k;
	gs_device* dev;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	dev = (gs_device*)memalign_alloc(64, sizeof(gs_device));
	memset(dev, 0, sizeof(gs_device));
	g_gs_device_c = dev;
	side_init(&s_side[0]);
	side_init(&s_side[1]);

	for (seed = 1; seed <= n; seed++)
	{
		const u32 op = rnd_n(7);
		const u32 nv = 1 + rnd_n(HWU_NV);
		const u32 vm = rnd_n(4) ? VM_SIZE : 2u * VM_SIZE;
		const bool invalidate = rnd_n(2) != 0;
		const bool moved = rnd_n(2) != 0;
		const float target_scale = rnd_n(3) ? 1.0f : (float)(1 + rnd_n(4));
		const float sx = rnd_f(0.5f, 4.0f), sy = rnd_f(0.5f, 4.0f);
		const s32 fbp_off = (s32)rnd_n(9) - 4, zbp_off = (s32)rnd_n(9) - 4, xo = (s32)rnd_n(129) - 64, yo = (s32)rnd_n(129) - 64;
		union gs_vertex v[HWU_NV];
		u16 index[HWU_NV * 3];
		u32 itail;
		GIFRegPRIM prim;
		struct gs_vertex_trace vt;
		gs_drawing_context ctx, mctx;
		gs_hw_cached_ctx cc;
		gs_tex_minmax tmm;
		gs_tc_source src;
		gs_tc_target rt;
		int shuffle_type, overlap;
		bool channel_shuffle, packed_uv, process_texture;

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the settings and the device */
		GSConfig.UserHacks_ForceEvenSpritePosition = rnd_n(2) != 0;
		GSConfig.UserHacks_DisableSafeFeatures = rnd_n(4) == 0;
		GSConfig.AccurateBlendingUnit = (int)rnd_n(4);
		GSConfig.RR5DisplayWidth = rnd_n(3) ? 0 : (rnd_n(2) ? 640 : 720);
		dev->m_features.vs_expand = rnd_n(2);
		dev->m_features.point_expand = rnd_n(2);
		dev->m_features.line_expand = rnd_n(2);
		dev->m_features.provoking_vertex_last = rnd_n(2);
		dev->m_features.texture_barrier = rnd_n(4) != 0;

		/* the primitives: their class, vertices and indices */
		memset(&prim, 0, sizeof(prim));
		prim.FST = rnd_n(2);
		prim.TME = rnd_n(2);
		memset(&vt, 0, sizeof(vt));
		vt.m_primclass = (GS_PRIM_CLASS)rnd_n(5);
		vt.m_accurate_stq = rnd_n(2) != 0;
		vt.m_eq.value = rnd_n(2) ? rnd() : rnd() & ~(0xFu << 20);
		vt.m_filter.value = rnd_n(16);
		{
			gs_rectf* const pn = (gs_rectf*)(void*)&vt.m_min.p;
			gs_rectf* const px = (gs_rectf*)(void*)&vt.m_max.p;
			gs_rectf* const tn = (gs_rectf*)(void*)&vt.m_min.t;
			gs_rectf* const tx = (gs_rectf*)(void*)&vt.m_max.t;
			const bool near = rnd_n(2) != 0;
			pn->x = rnd_f(-4.0f, 512.0f);
			pn->y = rnd_f(-4.0f, 512.0f);
			px->x = pn->x + rnd_f(0.0f, 256.0f);
			px->y = pn->y + rnd_f(0.0f, 256.0f);
			if (rnd_n(8) == 0)
				pn->y = -rnd_f(0.0f, 1.0f);
			tn->x = near ? pn->x + rnd_f(-1.5f, 1.5f) : rnd_f(-4.0f, 512.0f);
			tn->y = near ? pn->y + rnd_f(-1.5f, 1.5f) : rnd_f(-4.0f, 512.0f);
			tx->x = near ? px->x + rnd_f(-1.5f, 1.5f) : tn->x + rnd_f(0.0f, 256.0f);
			tx->y = near ? px->y + rnd_f(-1.5f, 1.5f) : tn->y + rnd_f(0.0f, 256.0f);
			if (near && rnd_n(4) == 0)
				tn->x = pn->x + (rnd_n(2) ? 1.0f : -1.0f);
		}
		memset(v, 0, sizeof(v));
		for (i = 0; i < HWU_NV; i++)
		{
			v[i].f.XYZ.X = (u16)rnd();
			v[i].f.XYZ.Y = (u16)rnd();
			v[i].f.U = (u16)rnd();
			v[i].f.V = (u16)rnd();
			v[i].f.ST.S = rnd_f(-2.0f, 2.0f);
			v[i].f.ST.T = rnd_f(-2.0f, 2.0f);
			v[i].f.RGBAQ.R = (u8)rnd();
			v[i].f.RGBAQ.A = (u8)rnd();
			v[i].f.RGBAQ.Q = rnd_n(16) ? rnd_f(0.25f, 4.0f) : 0.0f;
		}
		/* flat, paired either way, or not; of a length the class takes or not */
		itail = rnd_n(4) ? nv : 1 + rnd_n(HWU_NV * 3 - 1);
		switch (rnd_n(4))
		{
			case 0:
				for (i = 0; i < itail; i++)
					index[i] = (u16)i;
				break;
			case 1:
				for (i = 0; i < itail; i++)
					index[i] = (u16)(i ^ 1);
				break;
			case 2:
				for (i = 0; i < itail; i++)
					index[i] = (u16)i;
				if (itail > 1)
					index[rnd_n(itail)] ^= (u16)(1 + rnd_n(3));
				break;
			default:
				for (i = 0; i < itail; i++)
					index[i] = (u16)rnd_n(nv);
				break;
		}
		for (i = itail; i < HWU_NV * 3; i++)
			index[i] = 0;
		if (rnd_n(4) == 0)
			itail &= ~1u;

		/* the registers: Ridge Racer V's surface now and then */
		memset(&cc, 0, sizeof(cc));
		cc.FRAME.U64 = (u64)rnd() << 32 | rnd();
		if (GSConfig.RR5DisplayWidth && rnd_n(2))
		{
			cc.FRAME.U64 &= ~(u64)0x3F03FF;
			cc.FRAME.U64 |= (rnd_n(2) ? 512u : 512u + (GSConfig.RR5DisplayWidth == 720 ? 23u : 20u))
				| ((u64)(GSConfig.RR5DisplayWidth == 720 ? 12 : 10) << 16);
		}
		cc.ZBUF.U64 = (u64)rnd() << 32 | rnd();
		cc.CLAMP.WMS = rnd_n(4);
		cc.CLAMP.WMT = rnd_n(4);
		cc.CLAMP.MINU = rnd_n(2) ? rnd_n(1024) : (rnd_n(2) ? 0x3FF : (1u << rnd_n(11)) - 1);
		cc.CLAMP.MAXU = rnd_n(1024);
		cc.CLAMP.MINV = rnd_n(2) ? rnd_n(1024) : (rnd_n(2) ? 0x3FF : (1u << rnd_n(11)) - 1);
		cc.CLAMP.MAXV = rnd_n(1024);
		cc.FRAME.FBMSK = rnd_n(2) ? 0x00FFFFFF : rnd();
		memset(&ctx, 0, sizeof(ctx));
		ctx.XYOFFSET.OFX = rnd_n(65536);
		ctx.XYOFFSET.OFY = rnd_n(65536);
		ctx.SCISSOR.U64 = (u64)rnd() << 32 | rnd();
		ctx.FRAME.U64 = rnd_n(2) ? cc.FRAME.U64 : ((u64)rnd() << 32 | rnd());
		ctx.ZBUF.U64 = rnd_n(2) ? cc.ZBUF.U64 : ((u64)rnd() << 32 | rnd());
		/* (or the draw's with one bit changed) */
		if (rnd_n(3) == 0)
			ctx.FRAME.U64 = cc.FRAME.U64 ^ ((u64)1 << rnd_n(32));
		if (rnd_n(3) == 0)
			ctx.ZBUF.U64 = cc.ZBUF.U64 ^ ((u64)1 << rnd_n(32));
		mctx = ctx;
		mctx.SCISSOR.U64 ^= rnd();
		mctx.XYOFFSET.OFX ^= 16;

		/* the texture, its target, and what it reads */
		memset(&src, 0, sizeof(src));
		memset(&rt, 0, sizeof(rt));
		src.m_TEX0.PSM = s_psms[rnd_n(HWU_NPSM)];
		src.m_region.bits = rnd_n(2) ? 0 : ((u64)rnd() << 32 | rnd());
		rt.m_TEX0.PSM = s_psms[rnd_n(HWU_NPSM)];
		tmm.coverage.x = (int)rnd_n(1100) - 32;
		tmm.coverage.y = (int)rnd_n(1100) - 32;
		tmm.coverage.z = tmm.coverage.x + (int)rnd_n(1100);
		tmm.coverage.w = tmm.coverage.y + (int)rnd_n(1100);
		tmm.uses_boundary = (u8)rnd_n(16);
		/* (on the clamp's edges now and then) */
		if (rnd_n(2))
		{
			tmm.coverage.x = (int)cc.CLAMP.MINU - (int)rnd_n(2);
			tmm.coverage.z = (int)cc.CLAMP.MAXU + 1 + (int)rnd_n(2);
		}
		if (rnd_n(2))
		{
			tmm.coverage.y = (int)cc.CLAMP.MINV - (int)rnd_n(2);
			tmm.coverage.w = (int)cc.CLAMP.MAXV + 1 + (int)rnd_n(2);
		}
		if (rnd_n(4) == 0)
			tmm.coverage.z = (int)(1u << rnd_n(11)) + 1;
		shuffle_type = rnd_n(4) ? 0 : 1 + (int)rnd_n(3);
		channel_shuffle = rnd_n(6) == 0;
		overlap = (int)rnd_n(3);
		packed_uv = rnd_n(4) == 0;
		process_texture = rnd_n(4) != 0;

		/* a configuration already part made */
		memset(&conf0, 0, sizeof(conf0));
		for (i = 0; i < sizeof(conf0); i += 4)
			((u8*)&conf0)[i] = (u8)rnd();
		conf0.rt = conf0.ds = conf0.tex = conf0.pal = NULL;
		conf0.verts = NULL;
		conf0.indices = NULL;
		conf0.drawlist = NULL;

		for (k = 0; k < 2; k++)
		{
			hwu_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			s->prim = prim;
			r->gs.m_vt = vt;
			memcpy(s->v, v, sizeof(v));
			memcpy(s->index, index, sizeof(index));
			r->gs.m_vertex.next = nv;
			r->gs.m_index.tail = itail;
			*s->ctx = ctx;
			*s->moved = mctx;
			r->gs.m_mem.lm.m_vm_bytes = vm;
			r->gs.m_isPackedUV_HackFlag = packed_uv;
			r->gs.m_process_texture = process_texture;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_prim_overlap = overlap;
			r->hw.m_cached_ctx = cc;
			r->hw.m_texture_shuffle_info.type = shuffle_type;
			r->hw.m_scissor_moved = moved ? s->moved : NULL;
			memcpy(&r->hw.m_conf, &conf0, sizeof(conf0));
			*s->src = src;
			*s->rt = rt;

			s_cur = k;
			s_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			switch (op)
			{
				case 0:
					out[k].b = k == 0 ? gs_hw_verify_indices(r) : ref_verify_indices(r);
					break;
				case 1:
				case 2:
					if (k == 0)
						gs_hw_setup_ia(r, target_scale, sx, sy);
					else
						ref_setup_ia(r, target_scale, sx, sy);
					break;
				case 3:
					out[k].b = k == 0 ? gs_hw_can_use_tex_is_fb(r, s->rt, s->src, &tmm) : ref_can_use_tex_is_fb(r, s->rt, s->src, &tmm);
					break;
				case 4:
					if (k == 0)
						gs_hw_cleanup_draw(r, invalidate);
					else
						ref_cleanup_draw(r, invalidate);
					break;
				case 5:
					if (k == 0)
						gs_hw_reset_states(r);
					else
						ref_reset_states(r);
					break;
				default:
					if (k == 0)
						gs_hw_offset_draw(r, fbp_off, zbp_off, xo, yo);
					else
						ref_offset_draw(r, fbp_off, zbp_off, xo, yo);
					break;
			}
			hwu_out_of(s, &out[k]);
			out[k].calls = s_calls;
		}
		calls++;
		verified += op == 0 && out[0].b;
		expanded += (op == 1 || op == 2) && out[0].conf.indices_per_prim == 6;
		divided  += (op == 1 || op == 2) && vt.m_primclass == GS_TRIANGLE_CLASS && memcmp(out[0].v, v, sizeof(v)) != 0;
		texfb    += op == 3 && out[0].b;
		offsets  += op == 4 && memcmp(&out[0].ctx.offset, &ctx.offset, sizeof(ctx.offset)) != 0;
		if ((out[0].b != out[1].b || memcmp(&out[0].conf, &out[1].conf, sizeof(out[0].conf)) != 0
				|| memcmp(out[0].v, out[1].v, sizeof(out[0].v)) != 0 || memcmp(&out[0].ctx, &out[1].ctx, sizeof(out[0].ctx)) != 0
				|| memcmp(&out[0].moved, &out[1].moved, sizeof(out[0].moved)) != 0 || out[0].moved_left != out[1].moved_left
				|| out[0].frame.U64 != out[1].frame.U64 || out[0].zbuf.U64 != out[1].zbuf.U64 || out[0].calls != out[1].calls)
			&& fails++ < 12)
			printf("FAIL seed %u op %u class %d\n", seed, op, (int)vt.m_primclass);
	}
	side_free(&s_side[0]);
	side_free(&s_side[1]);
	memalign_free(dev);
	printf("%s: gshwsetup, %u calls (%u index sets passed, %u expanded to six, %u triangles divided by Q, %u tex-is-fb, "
		   "%u offsets made again), %u differ\n",
		fails ? "FAIL" : "PASS", calls, verified, expanded, divided, texfb, offsets, fails);
	return fails != 0;
}
