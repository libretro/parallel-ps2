/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWGeometry.c against the C++ it replaces (reference.cpp):
 * random draws (primitives, vertices, the vertex trace's ranges and
 * bits, the frame, the texture and its source, the scissor, the next
 * context, the settings), steered onto the cases the code tells apart:
 * half-texel coordinates, paving sprites, per line clears, shuffles.
 * Both sides answer the same question from the same draw; their answers,
 * the vertices and counts left (MergeSprite rewrites them) and every call
 * made into the shuffle code, the draw query and the texture cache must
 * match. */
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
#include "GS/Renderers/HW/GSTCTargets.h"

bool ref_can_upscale(void);
float ref_texture_scale_factor(void);
bool ref_is_sample_map_draw(gs_renderer_hw* r, const gs_tc_source* tex);
void ref_realign(gs_renderer_hw* r, const gs_tc_source* tex, float o[4]);
void ref_bounding_box(gs_renderer_hw* r, const int rtsize[2], float rtscale, int box[4]);
void ref_merge_sprite(gs_renderer_hw* r, const gs_tc_source* tex);
void ref_valid_size(gs_renderer_hw* r, const gs_tc_source* tex, int size[2]);
void ref_target_size(gs_renderer_hw* r, const gs_tc_source* tex, bool can_expand, int size[2]);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hwg_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwg_log;

#define HWG_NV 16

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

/* Each side: the renderer, its vertices, context, PRIM, the source and
 * the target it is from */
typedef struct hwg_side
{
	gs_renderer_hw* r;
	union gs_vertex* v;
	u16* index;
	gs_drawing_context* ctx;
	GIFRegPRIM prim;
	gs_tc_source* src;
	gs_tc_target* from;
} hwg_side;
static hwg_side s_side[2];
static int s_cur;

static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static gs_local_memory* s_mem;

/* The case's answers, the same for both sides */
static bool s_next_matches, s_keeps_layout, s_opaque, s_has32;
static int s_tsize[2];

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }

bool gs_hw_next_draw_matches_shuffle(const gs_renderer_hw* r)
{
	hh(1u);
	hh(r == s_side[s_cur].r);
	return s_next_matches;
}
bool gs_hw_shuffle_keeps_layout(const gs_renderer_hw* r)
{
	hh(2u);
	hh(r == s_side[s_cur].r);
	return s_keeps_layout;
}
bool gs_draw_is_opaque(const gs_draw_query* q)
{
	hh(3u);
	hh(q->prim == &s_side[s_cur].prim);
	hh(q->vertex == s_side[s_cur].v);
	hh(q->vertex_count);
	return s_opaque;
}
bool gs_tc_has_32bit_target(gs_fast_list* const lists[2], u32 bp)
{
	hh(4u);
	hh(lists[0] == &s_tc.dst[0] && lists[1] == &s_tc.dst[1]);
	hh(bp);
	return s_has32;
}
static void hh_size(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2])
{
	hh(heights == &s_tc.heights);
	hh(bp);
	hh(fbw);
	hh(psm);
	hh((u32)min_w);
	hh((u32)min_h);
	hh(can_expand);
	out[0] = s_tsize[0] + min_w;
	out[1] = s_tsize[1] + min_h;
}
void gs_tc_target_size(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2])
{
	hh(5u);
	hh_size(heights, bp, fbw, psm, min_w, min_h, can_expand, out);
}
void gs_tc_target_size_at(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2])
{
	hh(6u);
	hh_size(heights, bp, fbw, psm, min_w, min_h, can_expand, out);
}

static void side_init(hwg_side* s)
{
	s->r = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	s->v = (union gs_vertex*)memalign_alloc(32, sizeof(union gs_vertex) * HWG_NV);
	s->index = (u16*)memalign_alloc(32, sizeof(u16) * HWG_NV * 3);
	s->ctx = (gs_drawing_context*)memalign_alloc(32, sizeof(gs_drawing_context));
	s->src = (gs_tc_source*)memalign_alloc(64, sizeof(gs_tc_source));
	s->from = (gs_tc_target*)memalign_alloc(64, sizeof(gs_tc_target));
	s->r->gs.m_vertex.buff = s->v;
	s->r->gs.m_index.buff = s->index;
	s->r->gs.m_context = s->ctx;
	s->r->gs.PRIM = &s->prim;
	s->r->gs.m_draw_env = &s->r->gs.m_env;
}
static void side_free(hwg_side* s)
{
	memalign_free(s->from);
	memalign_free(s->src);
	memalign_free(s->ctx);
	memalign_free(s->index);
	memalign_free(s->v);
	memalign_free(s->r);
}

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMZ32};
static const float s_scales[] = {1.0f, 2.0f, 3.0f, 1.5f, 4.0f};

#define HWG_RECTW(v) ((gs_recti*)(void*)&(v))
#define HWG_V4FW(v) ((gs_rectf*)(void*)&(v))

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 200000;
	u32 seed, i, fails = 0, calls = 0, merged = 0, realigned = 0, mapped = 0, line_clears = 0, halved = 0;
	gs_drawing_context ctx;
	gs_drawing_context next_ctx[2];
	union gs_vertex v[HWG_NV];
	gs_tc_source src;
	gs_tc_target from;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_mem = (gs_local_memory*)memalign_alloc(64, sizeof(gs_local_memory));
	memset(s_mem, 0, sizeof(gs_local_memory));
	s_tc.host.mem = s_mem;
	side_init(&s_side[0]);
	side_init(&s_side[1]);

	for (seed = 1; seed <= n; seed++)
	{
		const u32 op = rnd_n(7);
		const u32 nv = 2 + 2 * rnd_n(HWG_NV / 2);
		const bool paving = rnd_n(2) != 0;
		const bool has_tex = rnd_n(8) != 0;
		const bool can_expand = rnd_n(2) != 0;
		const u32 state_vm = rnd_n(2) ? VM_SIZE : 2u * VM_SIZE;
		const int backed = (int)rnd_n(2);
		const bool use_from = rnd_n(2) != 0;
		int rts[2];
		float rtscale;
		GIFRegPRIM prim;
		struct gs_vertex_trace vt;
		gs_hw_cached_ctx cc;
		gs_recti mr;
		bool channel_shuffle, downscale;
		int shuffle_type, k;
		u32 eq, filter, dpx, dpu;
		struct
		{
			bool b;
			float f[4];
			int i[4];
			union gs_vertex v[HWG_NV];
			u32 head, tail, next, itail;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the settings */
		GSConfig.UpscaleMultiplier = s_scales[rnd_n(5)];
		GSConfig.UserHacks_HalfPixelOffset = (int)rnd_n(6);
		GSConfig.UserHacks_MergePPSprite = rnd_n(2) != 0;
		s_mem->m_vm_bytes = rnd_n(2) ? VM_SIZE : 2u * VM_SIZE;

		/* the primitive and the trace */
		memset(&prim, 0, sizeof(prim));
		prim.FST = rnd_n(2);
		memset(&vt, 0, sizeof(vt));
		vt.m_primclass = rnd_n(4) ? GS_SPRITE_CLASS : (GS_PRIM_CLASS)rnd_n(3);
		filter = rnd_n(16);
		vt.m_filter.value = filter;
		eq = rnd();
		if (rnd_n(2))
			eq |= 0xCFFFFu;
		vt.m_eq.value = eq & 0x7fffffu;
		HWG_V4FW(vt.m_min.p)->x = rnd_n(4) ? rnd_f(0.0f, 320.0f) : -0.5f;
		HWG_V4FW(vt.m_min.p)->y = rnd_n(8) ? rnd_f(0.0f, 240.0f) : rnd_f(-64.0f, -2.0f);
		HWG_V4FW(vt.m_max.p)->x = HWG_V4FW(vt.m_min.p)->x + rnd_f(0.0f, 320.0f);
		HWG_V4FW(vt.m_max.p)->y = HWG_V4FW(vt.m_min.p)->y + (HWG_V4FW(vt.m_min.p)->y < 0.0f ? 0.0f : rnd_f(0.0f, 240.0f));
		HWG_V4FW(vt.m_min.t)->x = rnd_f(0.0f, 256.0f);
		HWG_V4FW(vt.m_min.t)->y = rnd_f(0.0f, 256.0f);
		HWG_V4FW(vt.m_max.t)->x = HWG_V4FW(vt.m_min.t)->x + rnd_f(0.0f, 256.0f);
		HWG_V4FW(vt.m_max.t)->y = HWG_V4FW(vt.m_min.t)->y + rnd_f(0.0f, 256.0f);

		/* the vertices: pairs of one size where paving, the first at a
		 * half-texel U */
		memset(v, 0, sizeof(v));
		dpx = 16u * (1 + rnd_n(32));
		dpu = 16u * (1 + rnd_n(32));
		for (i = 0; i < HWG_NV; i += 2)
		{
			v[i].f.XYZ.X = (u16)(rnd_n(8192));
			v[i].f.XYZ.Y = (u16)(rnd_n(8192));
			v[i].f.U = (u16)rnd_n(4096);
			v[i].f.V = (u16)rnd_n(4096);
			v[i + 1].f.XYZ.X = (u16)(v[i].f.XYZ.X + (paving && i < nv ? dpx : rnd_n(512)));
			v[i + 1].f.XYZ.Y = (u16)(v[i].f.XYZ.Y + rnd_n(512));
			v[i + 1].f.U = (u16)(v[i].f.U + (paving && i < nv ? dpu : rnd_n(512)));
			v[i + 1].f.V = (u16)(v[i].f.V + rnd_n(512));
			v[i].f.RGBAQ.Q = rnd_f(0.0f, 4.0f);
		}
		if (rnd_n(2))
			v[0].f.U = (u16)(rnd_n(2) ? 8 : 16);

		/* the frame, the texture, the context, the scissor, the next one */
		memset(&cc, 0, sizeof(cc));
		cc.FRAME.FBP = rnd_n(0x200);
		cc.FRAME.FBW = rnd_n(8) ? rnd_n(11) : rnd_n(64);
		cc.FRAME.PSM = s_psms[rnd_n(4)];
		cc.FRAME.FBMSK = rnd_n(2) ? rnd() : 0;
		cc.TEX0.TW = rnd_n(11);
		cc.TEX0.TH = rnd_n(11);
		cc.TEX0.PSM = s_psms[rnd_n(5)];
		cc.TEX0.TBP0 = rnd_n(2) ? gs_frame_block_for_memory(&cc.FRAME, state_vm) : rnd_n(0x4000);
		memset(&ctx, 0, sizeof(ctx));
		ctx.TEX1.MMIN = rnd_n(6);
		ctx.XYOFFSET.OFX = 16u * rnd_n(4096);
		ctx.XYOFFSET.OFY = 16u * rnd_n(4096);
		HWG_RECTW(ctx.scissor.in)->x = 0;
		HWG_RECTW(ctx.scissor.in)->y = 0;
		HWG_RECTW(ctx.scissor.in)->z = 1 + (int)rnd_n(rnd_n(8) ? 1024 : 4096);
		HWG_RECTW(ctx.scissor.in)->w = 1 + (int)rnd_n(rnd_n(8) ? 1024 : 4096);
		mr.x = (int)rnd_n(64);
		mr.y = (int)rnd_n(64);
		mr.z = mr.x + 1 + (int)rnd_n(rnd_n(2) ? 64 : 640);
		mr.w = mr.y + 1 + (int)rnd_n(rnd_n(2) ? 64 : (rnd_n(8) ? 480 : 4096));
		memset(next_ctx, 0, sizeof(next_ctx));
		{
			/* the next draw on the next page row now and then: the per
			 * line clear */
			const u32 fb = gs_frame_block_for_memory(&cc.FRAME, state_vm);
			const int pages = (int)(((gs_psm_end_block_for_memory(fb, cc.FRAME.FBW, cc.FRAME.PSM, mr.z, mr.w, state_vm) + 1) - fb) >> 5);
			next_ctx[backed].FRAME.FBP = rnd_n(2) ? (u32)((int)cc.FRAME.FBP + pages) : rnd_n(0x200);
			next_ctx[1 - backed].FRAME.FBP = rnd_n(0x200);
		}
		channel_shuffle = rnd_n(4) == 0;
		downscale = rnd_n(4) == 0;
		shuffle_type = rnd_n(4) ? 0 : 1 + (int)rnd_n(3);
		s_next_matches = rnd_n(2) != 0;
		s_keeps_layout = rnd_n(2) != 0;
		s_opaque = rnd_n(2) != 0;
		s_has32 = rnd_n(2) != 0;
		s_tsize[0] = (int)rnd_n(64);
		s_tsize[1] = (int)rnd_n(64);
		rts[0] = (int)rnd_n(2048);
		rts[1] = (int)rnd_n(2048);
		rtscale = s_scales[rnd_n(5)];

		/* the source, and the target it is from */
		memset(&src, 0, sizeof(src));
		memset(&from, 0, sizeof(from));
		src.m_scale = s_scales[rnd_n(5)];
		src.m_region.bits = rnd_n(3) ? 0 : (u64)rnd() << (rnd_n(2) ? 32 : 0);
		src.m_target = rnd_n(2) != 0;
		src.m_unscaled_size.x = (int)rnd_n(rnd_n(8) ? 1024 : 4096);
		src.m_unscaled_size.y = (int)rnd_n(rnd_n(8) ? 1024 : 4096);
		src.m_TEX0.PSM = s_psms[rnd_n(6)];
		src.m_TEX0.TBW = rnd_n(11);
		src.m_32_bits_fmt = rnd_n(2) != 0;
		src.m_from_target_TEX0.TBW = rnd_n(11);
		from.m_unscaled_size.x = (int)rnd_n(1024);
		from.m_unscaled_size.y = (int)rnd_n(1024);

		/* the merge and the realignment asked for, three times in four */
		if ((op == 4 || op == 2 || op == 1) && rnd_n(4))
		{
			GSConfig.UserHacks_MergePPSprite = true;
			if (GSConfig.UpscaleMultiplier == 1.0f && rnd_n(4))
				GSConfig.UpscaleMultiplier = 2.0f;
			GSConfig.UserHacks_HalfPixelOffset = 2 + (int)rnd_n(2);
			src.m_target = op == 4;
			src.m_TEX0.PSM = rnd_n(2) ? PSMCT32 : PSMCT16;
			vt.m_primclass = GS_SPRITE_CLASS;
			vt.m_eq.value |= rnd_n(4) ? 0xCFFFFu : 0xFFFFu;
			prim.FST = rnd_n(4) != 0;
		}

		for (k = 0; k < 2; k++)
		{
			hwg_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			const gs_tc_source* tex;
			s->prim = prim;
			r->gs.m_vt = vt;
			memcpy(s->v, v, sizeof(v));
			r->gs.m_vertex.head = 0;
			r->gs.m_vertex.tail = nv;
			r->gs.m_vertex.next = nv;
			r->gs.m_index.tail = nv * 3;
			*s->ctx = ctx;
			r->gs.m_env.CTXT[0].FRAME = next_ctx[0].FRAME;
			r->gs.m_env.CTXT[1].FRAME = next_ctx[1].FRAME;
			r->gs.m_backed_up_ctx = backed;
			*HWG_RECTW(r->gs.m_r) = mr;
			r->gs.m_mem.lm.m_vm_bytes = state_vm;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_downscale_source = downscale;
			r->hw.m_cached_ctx = cc;
			r->hw.m_texture_shuffle_info.type = shuffle_type;
			*s->src = src;
			*s->from = from;
			s->src->m_from_target = use_from ? s->from : NULL;
			/* (a shuffle that sizes from its source has one) */
			tex = (has_tex || channel_shuffle) ? s->src : NULL;

			s_cur = k;
			s_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			switch (op)
			{
				case 0:
					out[k].b = k == 0 ? gs_hw_can_upscale() : ref_can_upscale();
					out[k].f[0] = k == 0 ? gs_renderer_hw_texture_scale_factor(r) : ref_texture_scale_factor();
					break;
				case 1:
					out[k].b = k == 0 ? gs_hw_is_sample_map_draw(r, tex) : ref_is_sample_map_draw(r, tex);
					break;
				case 2:
					if (tex)
					{
						if (k == 0)
							gs_hw_realign_target_texture_coordinate(r, tex, out[k].f);
						else
							ref_realign(r, tex, out[k].f);
					}
					break;
				case 3:
					if (k == 0)
						gs_hw_compute_bounding_box(r, rts, rtscale, out[k].i);
					else
						ref_bounding_box(r, rts, rtscale, out[k].i);
					break;
				case 4:
					if (k == 0)
						gs_hw_merge_sprite(r, tex);
					else
						ref_merge_sprite(r, tex);
					break;
				case 5:
					if (k == 0)
						gs_hw_get_valid_size(r, tex, out[k].i);
					else
						ref_valid_size(r, tex, out[k].i);
					break;
				default:
					if (k == 0)
						gs_hw_get_target_size(r, tex, can_expand, out[k].i);
					else
						ref_target_size(r, tex, can_expand, out[k].i);
					break;
			}
			memcpy(out[k].v, s->v, sizeof(out[k].v));
			out[k].head  = r->gs.m_vertex.head;
			out[k].tail  = r->gs.m_vertex.tail;
			out[k].next  = r->gs.m_vertex.next;
			out[k].itail = r->gs.m_index.tail;
			out[k].calls = s_calls;
		}
		calls++;
		merged     += op == 4 && out[0].next == 2 && nv > 2;
		realigned  += op == 2 && (out[0].f[0] != 0.0f || out[0].f[1] != 0.0f);
		mapped     += op == 1 && out[0].b;
		line_clears += op >= 5 && (out[0].calls != 0);
		halved     += op == 5 && channel_shuffle;
		if ((out[0].b != out[1].b || memcmp(out[0].f, out[1].f, sizeof(out[0].f)) != 0
				|| memcmp(out[0].i, out[1].i, sizeof(out[0].i)) != 0 || memcmp(out[0].v, out[1].v, sizeof(out[0].v)) != 0
				|| out[0].head != out[1].head || out[0].tail != out[1].tail || out[0].next != out[1].next
				|| out[0].itail != out[1].itail || out[0].calls != out[1].calls)
			&& fails++ < 12)
			printf("FAIL seed %u op %u\n", seed, op);
	}
	side_free(&s_side[0]);
	side_free(&s_side[1]);
	memalign_free(s_mem);
	printf("%s: gshwgeometry, %u draws (%u merged, %u realigned, %u sample-mapped, %u sizes asking the cache or the "
		   "next draw, %u shuffles sized), %u differ\n",
		fails ? "FAIL" : "PASS", calls, merged, realigned, mapped, line_clears, halved, fails);
	return fails != 0;
}
