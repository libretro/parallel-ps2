/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWSplitClear.c against the C++ it replaces (reference.cpp):
 * random draws and split clear states, steered onto the cases the code
 * tells apart (the next draw's FRAME, ZBUF or texture at the start, a
 * target there, the display's height; a tall one page wide clear whose
 * next draw starts where it ends, with Z or without; sprites of a page
 * quadrant each, by U/V or by S/T/Q). Both sides answer the same
 * question from the same draw; their answers, the FRAME they leave, the
 * split clear state and every call made into the texture cache, the
 * display, the clear queries and the vertex rewriting must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSPCRTC.h"
#include "GS/GSDepthAddress.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"

bool ref_try_resolve(gs_renderer_hw* r, GIFRegFRAME* FRAME, bool only_next_draw);
bool ref_is_split_clear_active(gs_renderer_hw* r);
bool ref_is_starting_split_clear(gs_renderer_hw* r);
bool ref_continue_split_clear(gs_renderer_hw* r);
bool ref_check_next_draw(gs_renderer_hw* r, const int rc[4], u32* pages);
void ref_finish_split_clear(gs_renderer_hw* r);
void ref_handle_manual_deswizzle(gs_renderer_hw* r);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hws_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hws_log;

#define HWS_NV 16

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }

typedef struct hws_side
{
	gs_renderer_hw* r;
	union gs_vertex* v;
	u16* index;
	gs_drawing_context* ctx;
	GIFRegPRIM prim;
	gs_tc_target* tgt[2];
} hws_side;
static hws_side s_side[2];
static int s_cur;

static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static const int s_drop_env_tag = 1;

/* The case's answers, the same for both sides */
static int s_pick[2]; /* the target with shared bits, by call: -1 none */
static int s_pick_calls;
static gs_point s_fb_size;
static int s_bit_depth;
static bool s_discarding;
static int s_mem_clear;
static u32 s_clear_color;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hh_rect(const gs_recti* r)
{
	hh((u32)r->x);
	hh((u32)r->y);
	hh((u32)r->z);
	hh((u32)r->w);
}

gs_tc_target* gs_tc_target_with_shared_bits(gs_fast_list* const lists[2], u32 BP, u32 PSM)
{
	const int k = s_pick_calls < 2 ? s_pick[s_pick_calls] : -1;
	s_pick_calls++;
	hh(1u);
	hh(lists == s_tc.lists);
	hh(BP);
	hh(PSM);
	return k < 0 ? NULL : s_side[s_cur].tgt[k];
}
const gs_tc_drop_env* gs_tc_drop_env_of(gs_tc* tc)
{
	hh(tc == &s_tc ? 2u : 3u);
	return (const gs_tc_drop_env*)(const void*)&s_drop_env_tag;
}
void gs_tc_invalidate_type(const gs_tc_drop_env* e, int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only,
	const gs_tc_target* keep)
{
	hh(4u);
	hh((const void*)e == (const void*)&s_drop_env_tag);
	hh((u32)type);
	hh(bp);
	hh(write_psm);
	hh(write_fbmsk);
	hh(dirty_only);
	hh(keep ? 5u : 0u);
}
gs_point gs_pcrtc_framebuffer_size(const gs_pcrtc* p, int display)
{
	hh(6u);
	hh(p == &s_side[s_cur].r->gs.PCRTCDisplays);
	hh((u32)display);
	return s_fb_size;
}
int gs_pcrtc_framebuffer_bit_depth(const gs_pcrtc* p)
{
	hh(7u);
	hh(p == &s_side[s_cur].r->gs.PCRTCDisplays);
	return s_bit_depth;
}
bool gs_hw_is_discarding_dst_color(gs_renderer_hw* r)
{
	hh(8u);
	hh(r == s_side[s_cur].r);
	return s_discarding;
}
int gs_hw_constant_direct_write_mem_clear(gs_renderer_hw* r)
{
	hh(9u);
	hh(r == s_side[s_cur].r);
	return s_mem_clear;
}
u32 gs_hw_constant_clear_color(const gs_renderer_hw* r)
{
	hh(10u);
	hh(r == s_side[s_cur].r);
	return s_clear_color;
}
void gs_hw_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm)
{
	hh(11u);
	hh(r == s_side[s_cur].r);
	hh(bp);
	hh(bw);
	hh(psm);
}
void gs_hw_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm)
{
	hh(12u);
	hh(r == s_side[s_cur].r);
	hh(bp);
	hh(psm);
}
void gs_hw_draw_rect_for_pages(u32 bw, u32 psm, u32 num_pages, int out[4])
{
	hh(13u);
	hh(bw);
	hh(psm);
	hh(num_pages);
	out[0] = (int)bw;
	out[1] = (int)psm;
	out[2] = (int)(bw * 64u);
	out[3] = (int)(num_pages * 32u);
}
void gs_hw_replace_vertices_with_sprite(gs_renderer_hw* r, const gs_recti* rect, const gs_point* size)
{
	hh(14u);
	hh(r == s_side[s_cur].r);
	hh_rect(rect);
	hh((u32)size->x);
	hh((u32)size->y);
}
void gs_hw_replace_vertices_with_sprite_uv(gs_renderer_hw* r, const gs_recti* rect, const gs_recti* uv_rect,
	const gs_point* size, const gs_recti* scissor)
{
	hh(15u);
	hh(r == s_side[s_cur].r);
	hh_rect(rect);
	hh_rect(uv_rect);
	hh((u32)size->x);
	hh((u32)size->y);
	hh_rect(scissor);
}

static void side_init(hws_side* s)
{
	int i;
	s->r = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	s->v = (union gs_vertex*)memalign_alloc(32, sizeof(union gs_vertex) * HWS_NV);
	s->index = (u16*)memalign_alloc(32, sizeof(u16) * HWS_NV);
	s->ctx = (gs_drawing_context*)memalign_alloc(32, sizeof(gs_drawing_context));
	for (i = 0; i < 2; i++)
	{
		s->tgt[i] = (gs_tc_target*)memalign_alloc(64, sizeof(gs_tc_target));
		memset(s->tgt[i], 0, sizeof(gs_tc_target));
	}
	s->r->gs.m_vertex.buff = s->v;
	s->r->gs.m_index.buff = s->index;
	s->r->gs.m_context = s->ctx;
	s->r->gs.PRIM = &s->prim;
	s->r->gs.m_draw_env = &s->r->gs.m_env;
}
static void side_free(hws_side* s)
{
	memalign_free(s->tgt[0]);
	memalign_free(s->tgt[1]);
	memalign_free(s->ctx);
	memalign_free(s->index);
	memalign_free(s->v);
	memalign_free(s->r);
}

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16, PSMT8};

static GIFRegFRAME rnd_frame(void)
{
	GIFRegFRAME F;
	memset(&F, 0, sizeof(F));
	F.FBP = rnd_n(0x200);
	F.FBW = rnd_n(4) ? rnd_n(3) : rnd_n(64);
	F.PSM = s_psms[rnd_n(8)];
	F.FBMSK = rnd_n(2) ? rnd() : 0;
	return F;
}
static GIFRegZBUF rnd_zbuf(void)
{
	GIFRegZBUF Z;
	memset(&Z, 0, sizeof(Z));
	Z.ZBP = rnd_n(0x200);
	Z.PSM = s_psms[4 + rnd_n(3)] & 0xf;
	Z.ZMSK = rnd_n(2);
	return Z;
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 200000;
	u32 seed, i, fails = 0, calls = 0, resolved = 0, started = 0, continued = 0, deswizzled = 0, finished = 0;
	gs_drawing_context ctx, next_ctx;
	union gs_vertex v[HWS_NV];
	u16 index[HWS_NV];
	gs_tc_target tgt[2];

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	side_init(&s_side[0]);
	side_init(&s_side[1]);
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];

	for (seed = 1; seed <= n; seed++)
	{
		const u32 op = rnd_n(7);
		const u32 vm = rnd_n(4) ? VM_SIZE : 2u * VM_SIZE;
		const int backed = rnd_n(8) ? (int)rnd_n(2) : -1;
		const bool only_next = rnd_n(2) != 0;
		const u32 nv = 2 + 2 * rnd_n(HWS_NV / 2);
		const bool with_pages = rnd_n(4) != 0;
		GIFRegFRAME F, frame_arg;
		GIFRegZBUF Z;
		GIFRegPRIM prim;
		gs_recti mr, rc;
		u32 eq, dirty, start_bp, end_bp;
		int gaps, k;
		GIFRegFRAME split_start;
		GIFRegZBUF split_start_Z;
		u32 split_pages, split_color;
		gs_point quad;
		struct
		{
			bool b;
			u32 pages;
			GIFRegFRAME frame;
			u64 split_start, split_start_Z;
			u32 split_pages, split_color;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the draw's FRAME and ZBUF, the context, the rect */
		F = rnd_frame();
		Z = rnd_zbuf();
		memset(&ctx, 0, sizeof(ctx));
		ctx.FRAME = F;
		if (rnd_n(2))
			ctx.FRAME.FBW = rnd_n(2);
		ctx.ZBUF = Z;
		ctx.TEX0.U64 = (u64)rnd() << 32 | rnd();
		ctx.TEX0.TW = rnd_n(11);
		ctx.TEX0.TH = rnd_n(11);
		ctx.TEX1.U64 = rnd_n(2) ? 0 : rnd();
		ctx.CLAMP.U64 = rnd_n(2) ? 0 : rnd();
		ctx.TEST.U64 = rnd_n(2) ? 0 : rnd();
		memset(&rc, 0, sizeof(rc));
		rc.x = rnd_n(2) ? 0 : (int)rnd_n(64);
		rc.y = (int)rnd_n(64);
		rc.z = rnd_n(2) ? rc.x + (int)F.FBW * 64 : rc.x + 1 + (int)rnd_n(640);
		rc.w = rc.y + 1 + (int)(rnd_n(2) ? 1024 + rnd_n(2048) : rnd_n(512));
		mr = rc;
		((gs_recti*)(void*)&ctx.scissor.in)->x = 0;
		((gs_recti*)(void*)&ctx.scissor.in)->y = 0;
		((gs_recti*)(void*)&ctx.scissor.in)->z = 1 + (int)rnd_n(1024);
		((gs_recti*)(void*)&ctx.scissor.in)->w = 1 + (int)rnd_n(4096);

		/* the next context: going on from the end now and then */
		start_bp = gs_frame_block_for_memory(&F, vm);
		end_bp = gs_psm_end_block_for_memory(start_bp, F.FBW, F.PSM, rc.z, rc.w, vm);
		next_ctx = ctx;
		switch (rnd_n(6))
		{
			case 0: /* the clear goes on */
			{
				const u32 nb = (end_bp + 1) & gs_depth_block_mask(vm);
				next_ctx.FRAME.FBP = nb >> 5;
				if (!Z.ZMSK && rnd_n(2))
				{
					const u32 zs = gs_zbuf_block_for_memory(&Z, vm);
					const u32 ze = gs_psm_end_block_for_memory(zs, F.FBW, Z.PSM, rc.z, rc.w, vm);
					next_ctx.ZBUF.ZBP = ((ze + 1) & gs_depth_block_mask(vm)) >> 5;
				}
				if (rnd_n(4) == 0)
					next_ctx.TEX1.U64 ^= 1;
				break;
			}
			case 1: /* the same FRAME, another width */
				next_ctx.FRAME.FBW = rnd_n(11);
				next_ctx.FRAME.PSM = s_psms[rnd_n(8)];
				break;
			case 2: /* Z at the start */
				next_ctx.FRAME.FBW = rnd_n(11);
				next_ctx.FRAME.FBP = rnd_n(0x200);
				next_ctx.ZBUF.ZBP = F.FBP & 0x1ff;
				break;
			case 3: /* a texture at the start */
				next_ctx.FRAME = rnd_frame();
				next_ctx.TEX0.TBP0 = start_bp & 0x3fff;
				next_ctx.TEX0.TBW = rnd_n(11);
				next_ctx.TEX0.PSM = s_psms[rnd_n(8)];
				break;
			default:
				next_ctx.FRAME = rnd_frame();
				next_ctx.ZBUF = rnd_zbuf();
				break;
		}

		/* a split clear in earnest, half the time it is asked about: one
		 * page wide, whole pages tall, the next draw on the next page */
		if (op >= 1 && op <= 3 && rnd_n(2))
		{
			const int pgh = gs_psm[F.PSM].pgs.y;
			F.FBW = 1;
			ctx.FRAME = F;
			rc.x = 0;
			rc.y = 0;
			rc.z = 64;
			rc.w = pgh * (int)(rnd_n(2) ? 1024 / pgh + (rnd_n(2) ? 0 : rnd_n(32)) : 1 + rnd_n(32)) - (rnd_n(2) ? (int)rnd_n(8) : 0);
			/* (now and then at the end of memory, the next page the first) */
			if (rnd_n(8) == 0)
			{
				const u32 pages = (u32)((rc.w + pgh - 1) / pgh);
				F.FBP = ((vm >> 13) - pages) & 0x1ff;
				ctx.FRAME = F;
			}
			mr = rc;
			start_bp = gs_frame_block_for_memory(&F, vm);
			end_bp = gs_psm_end_block_for_memory(start_bp, F.FBW, F.PSM, rc.z, rc.w, vm);
			next_ctx = ctx;
			next_ctx.FRAME.FBP = ((end_bp + 1) & gs_depth_block_mask(vm)) >> 5;
			/* (now and then something else of the next draw's changed) */
			switch (rnd_n(12))
			{
				case 0: next_ctx.TEX0.U64 ^= 1u << rnd_n(32); break;
				case 1: next_ctx.TEX1.U64 ^= 1u << rnd_n(32); break;
				case 2: next_ctx.CLAMP.U64 ^= 1u << rnd_n(32); break;
				case 3: next_ctx.TEST.U64 ^= 1u << rnd_n(32); break;
				case 4: next_ctx.FRAME.U64 ^= (u64)1 << (16 + rnd_n(48)); break;
				case 5: next_ctx.ZBUF.U64 ^= (u64)1 << (24 + rnd_n(40)); break;
				default: break;
			}
			if (!Z.ZMSK && rnd_n(4))
			{
				const u32 zs = gs_zbuf_block_for_memory(&Z, vm);
				const u32 ze = gs_psm_end_block_for_memory(zs, F.FBW, Z.PSM, rc.z, rc.w, vm);
				next_ctx.ZBUF.ZBP = ((ze + 1) & gs_depth_block_mask(vm)) >> 5;
			}
		}

		/* the trace, the gaps, the dirty registers, the split clear */
		eq = rnd();
		if (rnd_n(2))
			eq |= (rnd_n(8) ? 0xFFFFu : 0xFFFu) | (rnd_n(2) ? (1u << 18) : 0);
		gaps = rnd_n(2) ? GS_GAPS_FULL_COVER : (int)rnd_n(4);
		dirty = rnd_n(4) ? (1u << GS_DIRTY_REG_FRAME) | rnd() : rnd() & ~(1u << GS_DIRTY_REG_FRAME);
		split_start = rnd_n(2) ? F : rnd_frame();
		if (rnd_n(2))
			split_start.FBW = rnd_n(2);
		split_start_Z = rnd_n(2) ? Z : rnd_zbuf();
		split_pages = rnd_n(3) ? rnd_n(64) : 0;
		split_color = rnd();
		frame_arg = rnd_n(2) ? F : rnd_frame();
		if (rnd_n(2))
			frame_arg.FBW = rnd_n(2);

		/* the answers */
		s_pick[0] = (int)rnd_n(3) - 1;
		s_pick[1] = (int)rnd_n(3) - 1;
		s_fb_size.x = (int)rnd_n(1024);
		s_fb_size.y = rnd_n(4) ? (int)rnd_n(1024) : 0;
		s_bit_depth = rnd_n(2) ? 16 : 32;
		s_discarding = rnd_n(2) != 0;
		s_mem_clear = (int)rnd_n(3);
		s_clear_color = rnd();
		for (k = 0; k < 2; k++)
		{
			memset(&tgt[k], 0, sizeof(tgt[k]));
			tgt[k].m_TEX0.TBW = rnd_n(11);
			tgt[k].m_TEX0.PSM = s_psms[rnd_n(8)];
			tgt[k].m_end_block = rnd_n(2) ? start_bp + split_pages * 32u + (rnd_n(2) ? rnd_n(3) : rnd_n(64)) - 1 : rnd_n(0x4000);
		}

		/* the sprites: page quadrants by U/V or by S/T over Q */
		memset(&prim, 0, sizeof(prim));
		prim.FST = rnd_n(2);
		quad.x = gs_psm[F.PSM].pgs.x / 2;
		quad.y = gs_psm[F.PSM].pgs.y / 2;
		memset(v, 0, sizeof(v));
		for (i = 0; i < HWS_NV; i += 2)
		{
			const bool fits = rnd_n(8) != 0;
			const float q = rnd_n(16) ? (float)(1 + rnd_n(4)) : (rnd_n(2) ? 0.0f : -0.0f);
			const float tw = (float)(1 << ctx.TEX0.TW), th = (float)(1 << ctx.TEX0.TH);
			v[i].f.U = (u16)(16 * rnd_n(256));
			v[i].f.V = (u16)(16 * rnd_n(256));
			v[i + 1].f.U = (u16)(v[i].f.U + 16 * (fits ? quad.x : (int)rnd_n(64)));
			v[i + 1].f.V = (u16)(v[i].f.V + 16 * (fits ? quad.y : (int)rnd_n(64)));
			v[i].f.RGBAQ.Q = q;
			v[i + 1].f.RGBAQ.Q = q;
			v[i].f.ST.S = (float)rnd_n(64) * q / tw;
			v[i].f.ST.T = (float)rnd_n(64) * q / th;
			v[i + 1].f.ST.S = v[i].f.ST.S + (float)(fits ? quad.x : (int)rnd_n(64)) * q / tw;
			v[i + 1].f.ST.T = v[i].f.ST.T + (float)(fits ? quad.y : (int)rnd_n(64)) * q / th;
			index[i] = (u16)i;
			index[i + 1] = (u16)(i + 1);
		}

		for (k = 0; k < 2; k++)
		{
			hws_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			GIFRegFRAME fa = frame_arg;
			s->prim = prim;
			memcpy(s->v, v, sizeof(v));
			memcpy(s->index, index, sizeof(index));
			r->gs.m_index.tail = nv;
			r->gs.m_vertex.next = nv;
			*s->ctx = ctx;
			r->gs.m_env.CTXT[0] = next_ctx;
			r->gs.m_env.CTXT[1] = next_ctx;
			r->gs.m_env.CTXT[1].FRAME.FBP ^= 1;
			r->gs.m_backed_up_ctx = backed;
			r->gs.m_dirty_gs_regs = dirty;
			r->gs.m_primitive_covers_without_gaps = gaps;
			r->gs.m_vt.m_eq.value = eq;
			{
				gs_rectf* mn = (gs_rectf*)(void*)&r->gs.m_vt.m_min.t;
				gs_rectf* mx = (gs_rectf*)(void*)&r->gs.m_vt.m_max.t;
				mn->x = (float)rnd_n(256) * 0.5f;
				mn->y = (float)rnd_n(256) * 0.5f;
				mx->x = mn->x + (float)rnd_n(256);
				mx->y = mn->y + (float)rnd_n(256);
				if (k == 1)
				{
					*mn = *(gs_rectf*)(void*)&s_side[0].r->gs.m_vt.m_min.t;
					*mx = *(gs_rectf*)(void*)&s_side[0].r->gs.m_vt.m_max.t;
				}
			}
			*(gs_recti*)(void*)&r->gs.m_r = mr;
			r->gs.m_mem.lm.m_vm_bytes = vm;
			r->hw.m_cached_ctx.FRAME = F;
			r->hw.m_cached_ctx.ZBUF = Z;
			r->hw.m_cached_ctx.TEX0 = ctx.TEX0;
			r->hw.m_split_clear_start = split_start;
			r->hw.m_split_clear_start_Z = split_start_Z;
			r->hw.m_split_clear_pages = split_pages;
			r->hw.m_split_clear_color = split_color;
			*s->tgt[0] = tgt[0];
			*s->tgt[1] = tgt[1];

			s_cur = k;
			s_calls = 0;
			s_pick_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			switch (op)
			{
				case 0:
					out[k].b = k == 0 ? gs_hw_try_to_resolve_single_page_framebuffer(r, &fa, only_next) : ref_try_resolve(r, &fa, only_next);
					break;
				case 1:
					out[k].b = k == 0 ? gs_hw_is_starting_split_clear(r) : ref_is_starting_split_clear(r);
					break;
				case 2:
					out[k].b = k == 0 ? gs_hw_continue_split_clear(r) : ref_continue_split_clear(r);
					break;
				case 3:
					out[k].b = k == 0 ? gs_hw_check_next_draw_for_split_clear(r, (const int*)(const void*)&rc, with_pages ? &out[k].pages : NULL)
						: ref_check_next_draw(r, (const int*)(const void*)&rc, with_pages ? &out[k].pages : NULL);
					break;
				case 4:
					if (k == 0)
						gs_hw_finish_split_clear(r);
					else
						ref_finish_split_clear(r);
					break;
				case 5:
					if (k == 0)
						gs_hw_handle_manual_deswizzle(r);
					else
						ref_handle_manual_deswizzle(r);
					break;
				default:
					out[k].b = k == 0 ? gs_hw_is_split_clear_active(r) : ref_is_split_clear_active(r);
					break;
			}
			out[k].frame = fa;
			out[k].split_start = r->hw.m_split_clear_start.U64;
			out[k].split_start_Z = r->hw.m_split_clear_start_Z.U64;
			out[k].split_pages = r->hw.m_split_clear_pages;
			out[k].split_color = r->hw.m_split_clear_color;
			out[k].calls = s_calls;
		}
		calls++;
		resolved   += op == 0 && out[0].b;
		started    += op == 1 && out[0].b;
		continued  += op == 2 && out[0].b;
		deswizzled += op == 5 && out[0].calls != 0;
		finished   += op == 4 && out[0].calls != 0;
		if ((out[0].b != out[1].b || out[0].pages != out[1].pages || out[0].frame.U64 != out[1].frame.U64
				|| out[0].split_start != out[1].split_start || out[0].split_start_Z != out[1].split_start_Z
				|| out[0].split_pages != out[1].split_pages || out[0].split_color != out[1].split_color
				|| out[0].calls != out[1].calls)
			&& fails++ < 12)
			printf("FAIL seed %u op %u\n", seed, op);
	}
	side_free(&s_side[0]);
	side_free(&s_side[1]);
	printf("%s: gshwsplitclear, %u draws (%u resolved, %u split clears begun, %u carried on, %u finished, %u deswizzled), %u differ\n",
		fails ? "FAIL" : "PASS", calls, resolved, started, continued, finished, deswizzled, fails);
	return fails != 0;
}
