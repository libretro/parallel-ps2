/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWClut.c against the C++ it replaces (reference.cpp): draws
 * built as CLUT draws (flat, a palette's size and format, in the page,
 * Z masked, the next CLUT near), each with one or more of their
 * conditions broken at random, with or without a texture, the EE's
 * writes since the last draw, a target over the texture clean or dirty,
 * and the settings that choose the test and the CPU path. Both sides
 * answer the same draw; the answers and every call made into the texture
 * cache, the draw query and the transfers must match. */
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
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/Common/GSDirtyRect.h"

bool ref_has_ee_upload(gs_renderer_hw* r, const int rc[4]);
int ref_possible_clut_draw(gs_renderer_hw* r);
int ref_possible_clut_draw_aggressive(gs_renderer_hw* r);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
int gs_state_n;
static void RETRO_CALLCONV hwc_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwc_log;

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

typedef struct hwc_side
{
	gs_renderer_hw* r;
	gs_drawing_context* ctx;
	GSPrivRegSet* regs;
	GIFRegPRIM prim;
	gs_tc_target* tgt;
	u16* clut;
} hwc_side;
static hwc_side s_side[2];
static int s_cur;

static gs_tc s_tc;
gs_tc* g_tc = &s_tc;

/* The case's answers, the same for both sides */
static int s_cov[4];
static int s_b2a[4];
static bool s_has_target;
static int s_dirty_shift;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hh_rect(const int r[4])
{
	hh((u32)r[0]);
	hh((u32)r[1]);
	hh((u32)r[2]);
	hh((u32)r[3]);
}

gs_tex_minmax gs_draw_texture_min_max(const gs_draw_query* q, GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, bool clamp_to_tsize)
{
	gs_tex_minmax m;
	hh(1u);
	hh(q->prim == &s_side[s_cur].prim);
	hh((u32)TEX0.U64);
	hh((u32)(TEX0.U64 >> 32));
	hh((u32)CLAMP.U64);
	hh((u32)(CLAMP.U64 >> 32));
	hh(linear);
	hh(clamp_to_tsize);
	memset(&m, 0, sizeof(m));
	memcpy(&m.coverage, s_cov, sizeof(s_cov));
	return m;
}
gs_tc_surface_offset gs_tc_surface_offset_find(gs_flat_map_t* cache, const gs_tc_area* a, const gs_tc_area* b)
{
	gs_tc_surface_offset so;
	hh(2u);
	hh(cache == &s_tc.offsets);
	hh(a->psm);
	hh(a->bp);
	hh(a->bw);
	hh_rect(a->rect);
	hh(b->psm);
	hh(b->bp);
	hh(b->bw);
	hh_rect(b->rect);
	so.is_valid = true;
	memcpy(so.b2a, s_b2a, sizeof(s_b2a));
	return so;
}
gs_tc_target* gs_tc_find_overlapping_range(gs_fast_list* const lists[2], u32 BP, u32 end_bp)
{
	hh(3u);
	hh(lists == s_tc.lists);
	hh(BP);
	hh(end_bp);
	return s_has_target ? s_side[s_cur].tgt : NULL;
}
void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale)
{
	hh(4u);
	hh(t == s_side[s_cur].tgt);
	hh(scale);
}
gs_vec4i gs_dirty_rect_get(const gs_dirty_rect* d, u32 tex_psm, int align)
{
	gs_vec4i v;
	int r[4];
	hh(5u);
	hh(tex_psm);
	hh((u32)align);
	memcpy(r, &d->r, sizeof(r));
	r[0] += s_dirty_shift;
	r[2] += s_dirty_shift;
	memcpy(&v, r, sizeof(r));
	return v;
}
void gs_hw_invalidate_local_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* BITBLTBUF, const int rc[4], bool clut)
{
	hh(6u);
	hh(r == s_side[s_cur].r);
	hh((u32)BITBLTBUF->U64);
	hh((u32)(BITBLTBUF->U64 >> 32));
	hh_rect(rc);
	hh(clut);
}

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMZ32, PSMZ16, PSMT8H, PSMT4HL, PSMT4HH};
#define HWC_NPSM (sizeof(s_psms) / sizeof(s_psms[0]))

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 200000;
	u32 seed, i, fails = 0, calls = 0, cpu = 0, gpu = 0, uploads = 0, aggressive = 0, invalidated = 0;
	int k;

	gs_psm_init();
	gs_util_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];
	for (k = 0; k < 2; k++)
	{
		hwc_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
		memset((void*)s->r, 0, sizeof(gs_renderer_hw));
		s->ctx = (gs_drawing_context*)memalign_alloc(32, sizeof(gs_drawing_context));
		s->regs = (GSPrivRegSet*)memalign_alloc(64, sizeof(GSPrivRegSet));
		s->tgt = (gs_tc_target*)memalign_alloc(64, sizeof(gs_tc_target));
		memset(s->tgt, 0, sizeof(gs_tc_target));
		/* (the list as gs_dirty_rect_list_init makes it) */
		s->tgt->m_dirty.items = s->tgt->m_dirty.inl;
		s->tgt->m_dirty.count = 0;
		s->tgt->m_dirty.capacity = GS_DIRTY_MAX;
		s->r->gs.m_context = s->ctx;
		s->r->gs.m_regs = s->regs;
		s->r->gs.PRIM = &s->prim;
		s->r->gs.m_draw_env = &s->r->gs.m_env;
		gs_array_init(&s->r->gs.m_draw_transfers, sizeof(gs_upload_queue));
		gs_array_reserve(&s->r->gs.m_draw_transfers, 16);
	}

	for (seed = 1; seed <= n; seed++)
	{
		const u32 op = rnd_n(4);
		const u32 breaks = rnd_n(3) ? 0 : 1 + rnd_n(2);
		gs_hw_cached_ctx cc;
		gs_drawing_context ctx;
		GIFRegPRIM prim;
		struct gs_vertex_trace vt;
		GSRegDISPFB disp[2];
		GIFRegTEX0 clut_tex0;
		u8 clut_dirty;
		gs_upload_queue q[6];
		gs_dirty_rect dr[4];
		u32 nq, ndr, b;
		int rc[4], shuffle_type;
		bool channel_shuffle, process_texture;
		gs_rectf* pn;
		gs_rectf* px;
		struct
		{
			int v;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* a CLUT draw ... */
		memset(&cc, 0, sizeof(cc));
		cc.FRAME.FBP = rnd_n(0x200);
		cc.FRAME.FBW = 1;
		cc.FRAME.PSM = rnd_n(2) ? PSMCT32 : PSMCT16;
		cc.ZBUF.ZMSK = 1;
		cc.TEX0.TBP0 = rnd_n(0x4000);
		cc.TEX0.TBW = rnd_n(4);
		cc.TEX0.PSM = rnd_n(2) ? PSMCT32 : (rnd_n(2) ? PSMCT16 : PSMCT24);
		cc.TEX0.TW = rnd_n(11);
		cc.TEX0.TH = rnd_n(11);
		memset(&ctx, 0, sizeof(ctx));
		memset(&prim, 0, sizeof(prim));
		prim.TME = rnd_n(2);
		memset(&vt, 0, sizeof(vt));
		vt.m_primclass = (GS_PRIM_CLASS)(rnd_n(4) ? GS_SPRITE_CLASS : rnd_n(2) ? GS_POINT_CLASS : GS_LINE_CLASS);
		vt.m_eq.value = (1u << 18) | (rnd() & ~(1u << 18));
		vt.m_filter.value = rnd_n(16);
		pn = (gs_rectf*)(void*)&vt.m_min.p;
		px = (gs_rectf*)(void*)&vt.m_max.p;
		pn->x = rnd_n(4) ? 0.0f : rnd_f(-2.0f, 80.0f);
		pn->y = rnd_n(4) ? (float)rnd_n(16) : rnd_f(-2.0f, 80.0f);
		{
			static const float widths[4] = {8.0f, 16.0f, 32.0f, 64.0f};
			const float w = widths[rnd_n(4)];
			px->x = vt.m_primclass == GS_POINT_CLASS ? w - 1.0f + (float)rnd_n(2) * 0.5f : w;
			if (rnd_n(4) == 0)
				px->x = rnd_f(0.0f, 80.0f);
		}
		px->y = pn->y + (rnd_n(2) ? 1.0f : rnd_n(2) ? (float)gs_psm[cc.FRAME.PSM].pgs.y : rnd_f(0.0f, 40.0f));
		memset(disp, 0, sizeof(disp));
		disp[0].FBP = rnd_n(0x200);
		disp[1].FBP = rnd_n(0x200);
		memset(&clut_tex0, 0, sizeof(clut_tex0));
		clut_tex0.CPSM = cc.FRAME.PSM == PSMCT32 ? PSMCT32 : PSMCT16;
		clut_tex0.CBP = (cc.FRAME.FBP << 5) + (rnd_n(2) ? 0 : 32 * rnd_n(3));
		clut_dirty = (u8)rnd_n(4);
		shuffle_type = 0;
		channel_shuffle = false;
		process_texture = rnd_n(2) != 0;

		/* ... with something of it broken now and then */
		for (b = 0; b < breaks; b++)
		{
			switch (rnd_n(16))
			{
				case 0: shuffle_type = 1 + (int)rnd_n(3); break;
				case 1: channel_shuffle = true; break;
				case 2: cc.ZBUF.ZMSK = 0; break;
				case 3: vt.m_eq.value &= ~(1u << 18); break;
				case 4: ctx.TEX1.MXL = 1 + rnd_n(6); break;
				case 5: disp[rnd_n(2)].FBP = cc.FRAME.FBP; break;
				case 6: disp[rnd_n(2)].FBP = cc.TEX0.TBP0 >> 5; cc.TEX0.TBP0 &= ~31u; break;
				case 7: cc.FRAME.FBW = rnd_n(4); cc.TEX0.TBW = cc.FRAME.FBW; break;
				case 8: cc.TEX0.PSM = rnd_n(2) ? PSMT8 : PSMT4; break;
				case 9: clut_tex0.CPSM = s_psms[rnd_n(HWC_NPSM)]; break;
				case 10: cc.FRAME.PSM = s_psms[rnd_n(HWC_NPSM)]; break;
				case 11:
					cc.TEST.ATE = 1;
					cc.TEST.ATST = rnd_n(2) ? ATST_NEVER : rnd_n(8);
					cc.TEST.AFAIL = rnd_n(4);
					if (rnd_n(2))
						cc.ZBUF.ZMSK = 0;
					break;
				case 12: prim.ABE = 1; break;
				case 13: pn->x = -rnd_f(0.1f, 4.0f); break;
				case 14: px->y = pn->y + rnd_f(30.0f, 128.0f); break;
				default: clut_tex0.CBP = rnd_n(0x4000); break;
			}
		}

		/* the texture's reads, the EE's writes, a target over it */
		rc[0] = (int)rnd_n(64);
		rc[1] = (int)rnd_n(64);
		rc[2] = rc[0] + 1 + (int)rnd_n(64);
		rc[3] = rc[1] + 1 + (int)rnd_n(64);
		memcpy(s_cov, rc, sizeof(rc));
		for (i = 0; i < 4; i++)
			s_b2a[i] = rc[i] + (rnd_n(2) ? 0 : (int)rnd_n(5) - 2);
		gs_state_n = 100;
		nq = rnd_n(6);
		memset(q, 0, sizeof(q));
		for (i = 0; i < nq; i++)
		{
			gs_recti* const qr = (gs_recti*)(void*)&q[i].rect;
			q[i].draw = rnd_n(3) ? gs_state_n - 1 : gs_state_n - (int)rnd_n(3);
			q[i].blit.DBP = rnd_n(3) ? cc.TEX0.TBP0 : rnd_n(0x4000);
			q[i].blit.DBW = rnd_n(4);
			q[i].blit.DPSM = rnd_n(2) ? cc.TEX0.PSM : s_psms[rnd_n(HWC_NPSM)];
			qr->x = (int)rnd_n(64);
			qr->y = (int)rnd_n(64);
			qr->z = qr->x + (int)rnd_n(64);
			qr->w = qr->y + (int)rnd_n(64);
		}
		s_has_target = rnd_n(2) != 0;
		s_dirty_shift = (int)rnd_n(3) * 64;
		ndr = rnd_n(4);
		memset(dr, 0, sizeof(dr));
		for (i = 0; i < ndr; i++)
		{
			int d[4];
			d[0] = (int)rnd_n(128) - 32;
			d[1] = (int)rnd_n(128) - 32;
			d[2] = d[0] + (int)rnd_n(64);
			d[3] = d[1] + (int)rnd_n(64);
			memcpy(&dr[i].r, d, sizeof(d));
			dr[i].psm = s_psms[rnd_n(HWC_NPSM)];
		}
		GSConfig.UserHacks_CPUCLUTRender = (int)rnd_n(3);

		for (k = 0; k < 2; k++)
		{
			hwc_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			*s->ctx = ctx;
			s->prim = prim;
			r->gs.m_vt = vt;
			r->hw.m_cached_ctx = cc;
			s->regs->DISP[0].DISPFB.U64 = disp[0].U64;
			s->regs->DISP[1].DISPFB.U64 = disp[1].U64;
			r->gs.m_mem.m_clut.m_c.write.TEX0 = clut_tex0;
			r->gs.m_mem.m_clut.m_c.write.dirty = clut_dirty;
			r->gs.m_mem.lm.m_vm_bytes = VM_SIZE;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_process_texture = process_texture;
			r->hw.m_texture_shuffle_info.type = shuffle_type;
			r->gs.m_draw_transfers.count = 0;
			for (i = 0; i < nq; i++)
				*(gs_upload_queue*)gs_array_push(&r->gs.m_draw_transfers) = q[i];
			s->tgt->m_dirty.count = ndr;
			memcpy(s->tgt->m_dirty.items, dr, sizeof(dr[0]) * ndr);

			s_cur = k;
			s_calls = 0;
			switch (op)
			{
				case 0:
					out[k].v = k == 0 ? gs_hw_has_ee_upload(r, rc) : ref_has_ee_upload(r, rc);
					break;
				case 1:
					out[k].v = k == 0 ? gs_hw_possible_clut_draw_aggressive(r) : ref_possible_clut_draw_aggressive(r);
					break;
				default:
					out[k].v = k == 0 ? gs_hw_possible_clut_draw(r) : ref_possible_clut_draw(r);
					break;
			}
			out[k].calls = s_calls;
		}
		calls++;
		uploads     += op == 0 && out[0].v;
		aggressive  += op == 1 && out[0].v;
		cpu         += op >= 2 && out[0].v == 1;
		gpu         += op >= 2 && out[0].v == 2;
		invalidated += op >= 2 && out[0].v == 1 && process_texture && GSConfig.UserHacks_CPUCLUTRender > 0;
		if ((out[0].v != out[1].v || out[0].calls != out[1].calls) && fails++ < 12)
			printf("FAIL seed %u op %u (%d against %d)\n", seed, op, out[0].v, out[1].v);
	}
	for (k = 0; k < 2; k++)
	{
		gs_array_free(&s_side[k].r->gs.m_draw_transfers);
		memalign_free(s_side[k].tgt);
		memalign_free(s_side[k].regs);
		memalign_free(s_side[k].ctx);
		memalign_free(s_side[k].r);
	}
	printf("%s: gshwclut, %u draws (%u covered by an EE write, %u aggressive CLUT draws, %u CLUT draws on the CPU, %u on the "
		   "GPU, %u after the target's data), %u differ\n",
		fails ? "FAIL" : "PASS", calls, uploads, aggressive, cpu, gpu, invalidated, fails);
	return fails != 0;
}
