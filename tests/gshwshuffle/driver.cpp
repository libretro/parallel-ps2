/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSHWShuffle.c against the C++ it replaces (reference.cpp): random
 * draws laid out as texture shuffles (sprite strips 8 or 16 pixels wide,
 * X and U offset or reversed, swizzles, region repeats, the two pixel
 * one) and as plain draws, with the next draw's registers in or out of
 * line, each test run on both from the same state and everything
 * compared: what it returns, and the renderer and target as left. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <initializer_list>
#include <vector>

#include <memalign.h>
#include <libretro.h>

#include "reference.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSHWEmulate.h"

EmuGSOptions GSConfig;
int gs_state_n;
GSLocalMemoryPsm gs_lm_psm_table[64];
static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" {
retro_log_printf_t log_cb = log_any;
/* (what the tests never reach: the alpha range is given, local memory
 * not read) */
void gs_clut_alpha_minmax(gs_clut*, int* amin, int* amax) { *amin = 0; *amax = 255; }
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory*, const gs_offset*, const int*, u8*, int, const GIFRegTEXA*) {}
}

static u64 s_rng = 0x2545f4914f6cdd1dull;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rn(u32 n) { return n ? rnd() % n : 0; }
#define PICK(a) (a)[rn(sizeof(a) / sizeof((a)[0]))]
template <typename T>
static T pickl(std::initializer_list<T> l) { return l.begin()[rn((u32)l.size())]; }

static int s_fails;
static unsigned long s_case;
#define CHECK(c, what)                                                                  \
	do                                                                                  \
	{                                                                                   \
		if (!(c) && s_fails++ < 25)                                                     \
			printf("  FAIL: %s (case %lu)\n", (what), s_case);                          \
	} while (0)

#define NV 128
static gs_renderer_hw* s_r;
static gs_renderer_hw* s_rs; /* the state each run starts from */
alignas(32) static GSVertex s_vtx[NV];
static u16 s_idx[NV];
alignas(32) static GSVertex s_vtxs[NV];
static u16 s_idxs[NV];
static gs_tc_target s_rt, s_rts, s_ft;
static gs_tc_source* s_tex;
static gs_device s_dev;
static gs_texture s_rt_tex;
extern "C" {
gs_device* g_gs_device_c = &s_dev;
}

/* The state each run starts from, its pointers into itself */
static void restore(void)
{
	const ptrdiff_t ctx = s_rs->gs.m_context - s_rs->gs.m_env.CTXT;
	memcpy(static_cast<void*>(s_r), s_rs, sizeof(*s_r));
	memcpy(static_cast<void*>(&s_rt), &s_rts, sizeof(s_rt));
	memcpy(static_cast<void*>(s_vtx), s_vtxs, sizeof(s_vtx));
	memcpy(s_idx, s_idxs, sizeof(s_idx));
	s_r->gs.m_context = &s_r->gs.m_env.CTXT[ctx];
	s_r->gs.PRIM = &s_r->gs.m_env.PRIM;
	s_r->gs.m_draw_env = &s_r->gs.m_env;
}

static void rand_rect(GSVector4i& r, int lo, int hi)
{
	const int span = hi - lo;
	r.x = lo + (int)rn(span);
	r.y = lo + (int)rn(span);
	r.z = rn(6) ? r.x + (int)rn(span) : lo + (int)rn(span);
	r.w = rn(6) ? r.y + (int)rn(span) : lo + (int)rn(span);
}

static void rand_ctx(GSDrawingContext& c)
{
	static const u32 fpsm[] = {PSMCT16, PSMCT16S, PSMCT16, PSMCT32, PSMCT24, PSMCT16S};
	static const u32 tpsm[] = {PSMCT16, PSMCT16S, PSMCT32, PSMT8, PSMCT16};
	static const u32 fbmsk[] = {0, 0xFFFF, 0x3FFF, 0xFF000000u, 0x00FFFFFFu, 0xFFFF0000u, 0x7, 0xFFFFFFFFu, 0x00FF00FFu,
		0x0000FF00u, 0x0F000000u, 0x80000000u, 0x00F00000u, 0xFEFFFFFFu, 0xF0FFFFFFu, 0x80FFFFFFu, 0x00FF0000u,
		0xFCFFFFFFu, 0xF8FFFFFFu, 0xE0FFFFFFu, 0xC0FFFFFFu};
	static const u32 minu[] = {0, 7, 8, 0xF, 0x17, 0x3F7, 0x3FF, 1, 3};
	static const u32 maxu[] = {0, 8, 16, 0x10, 0x20, 0, 7};
	memset(&c, 0, offsetof(GSDrawingContext, scissor));
	c.FRAME.FBP = rn(8);
	c.FRAME.FBW = rn(5) ? 1 + rn(10) : rn(2);
	c.FRAME.PSM = PICK(fpsm);
	c.FRAME.FBMSK = rn(4) ? PICK(fbmsk) : rnd();
	c.TEX0.U64 = ((u64)rnd() << 32) | rnd();
	c.TEX0.TBP0 = rn(3) ? c.FRAME.FBP << 5 : rn(12) << 5;
	c.TEX0.TBW = c.FRAME.FBW * (rn(3) ? 1 : 2);
	c.TEX0.PSM = PICK(tpsm);
	c.TEX0.TW = 6 + rn(5);
	c.TEX0.TH = 6 + rn(5);
	c.TEX1.U64 = rn(3) ? 0 : ((u64)rnd() << 32) | rnd();
	c.CLAMP.WMS = rn(2) ? CLAMP_REGION_REPEAT : rn(4);
	c.CLAMP.WMT = rn(2) ? CLAMP_REGION_REPEAT : rn(4);
	c.CLAMP.MINU = rn(4) ? PICK(minu) : rn(1024);
	c.CLAMP.MAXU = rn(4) ? PICK(maxu) : rn(1024);
	c.CLAMP.MINV = rn(1024);
	c.CLAMP.MAXV = rn(1024);
	c.TEST.U64 = rn(2) ? 0 : rnd();
	c.ZBUF.U64 = ((u64)rnd() << 32) | rnd();
	c.ALPHA.U64 = ((u64)rnd() << 32) | rnd();
	c.XYOFFSET.OFX = rn(3) ? 0 : rn(64) << 4;
	c.XYOFFSET.OFY = rn(3) ? 0 : rn(64) << 4;
	c.scissor.in = rn(3) ? GSVector4i(0, 0, 640, 512) : GSVector4i(rn(64), rn(64), rn(700), rn(600));
}

/* A copy of c with what the next draw of a split shuffle moves, and now
 * and then something it should not */
static void next_of(GSDrawingContext& n, const GSDrawingContext& c)
{
	n = c;
	switch (rn(6))
	{
		case 0: n.TEX0.TBP0 += 0x20; n.FRAME.FBP += 1; break;
		case 1: n.TEX0.TBP0 += 0x20 * (1 + rn(16)); n.FRAME.FBP += rn(16); break;
		case 2: n.TEX0.TBP0 += 0x20 * rn(4); break;
		case 3: break;
		default: rand_ctx(n); break;
	}
	switch (rn(14))
	{
		case 0: n.TEX1.U64 ^= 1; break;
		case 1: n.CLAMP.MINU ^= 1; break;
		case 2: n.TEST.U64 ^= 2; break;
		case 3: n.ZBUF.ZMSK ^= 1; break;
		case 4: n.FRAME.PSM ^= 2; break;
		case 5: n.TEX0.TW ^= 1; break;
		case 6: n.ZBUF.ZBP ^= 3; break;
		default: break;
	}
}

static void put_vertex(GSVertex& v, const GSDrawingContext& c, int x, int y, int u, int vv, bool fst, u32 tw, u32 th)
{
	memset(&v, 0, sizeof(v));
	v.XYZ.X = (u16)(c.XYOFFSET.OFX + x * 16 + (rn(10) ? 0 : (int)rn(16)));
	v.XYZ.Y = (u16)(c.XYOFFSET.OFY + y * 16 + (rn(10) ? 0 : (int)rn(16)));
	v.XYZ.Z = rnd();
	if (fst)
	{
		v.U = (u16)(u * 16 + (rn(12) ? 0 : (int)rn(16)));
		v.V = (u16)(vv * 16 + (rn(12) ? 0 : (int)rn(16)));
	}
	v.ST.S = (float)u / (float)(1 << tw);
	v.ST.T = (float)vv / (float)(1 << th);
	v.RGBAQ.Q = rn(8) ? 1.0f : 0.5f;
	v.RGBAQ.A = (u8)rnd();
}

/* The draw: quads in one of the shapes a shuffle takes, or none */
static void make_draw(gs_renderer_hw* r, bool fst)
{
	GSDrawingContext& c = *static_cast<GSDrawingContext*>(r->gs.m_context);
	const u32 tw = c.TEX0.TW, th = c.TEX0.TH;
	const int shape = (int)rn(8);
	const bool swz = shape == 4 || shape == 5;
	const bool vflip = swz && !rn(4); /* (swizzles with V running up) */
	/* (shape 7: one quad 16 wide, region repeat picking a channel by bit 4) */
	const int nq = shape == 7 ? 1 : 1 + (int)rn(6);
	const int qw = swz ? 8 : (shape == 7 || (shape == 1 && rn(2))) ? 16 : pickl<int>({8, 16, 8, 32, 2, 64});
	const int qh = swz ? 8 : pickl<int>({8, 2, 16, 32, 64});
	const int uoff = (shape == 1 && rn(2)) ? 0 : pickl<int>({0, 8, -8, 0, 16, 3});
	const bool tri = r->gs.m_vt.m_primclass == GS_TRIANGLE_CLASS;
	int x = (int)rn(4) * 8 + (rn(6) ? 0 : (int)rn(8)), y = (int)rn(4) * 8;
	if (shape == 7 && rn(4))
	{
		x = (int)rn(4) * 16;
		c.CLAMP.WMS = CLAMP_REGION_REPEAT;
		c.CLAMP.MINU = 0xF;
		c.CLAMP.MAXU = rn(4) ? x : x + 16;
	}
	int u = x + uoff, v = y;
	u32 nv = 0, ni = 0;
	float pmin[2] = {1e9f, 1e9f}, pmax[2] = {-1e9f, -1e9f}, tmin[2] = {1e9f, 1e9f}, tmax[2] = {-1e9f, -1e9f};

	if (u < 0)
		u += 16;
	for (int q = 0; q < nq && nv + 4 <= NV && ni + 6 <= NV; q++)
	{
		int x0 = x, y0 = y, x1 = x + qw, y1 = y + qh, u0 = u, v0 = v, u1 = u + qw, v1 = v + qh;
		if (shape == 1)
		{
			/* reversed: U runs back across X */
			u0 = u + qw;
			u1 = u;
		}
		else if (shape == 2)
		{
			/* the two pixel shuffle */
			x1 = x0 + 2;
			y1 = y0 + 2;
			u1 = u0 + (rn(3) ? 1 : 0);
			v1 = v0 + 1;
			if (!rn(3))
			{
				/* (V running up) */
				v1 = v0;
				v0 = v0 + 1;
			}
		}
		else if (shape == 6)
		{
			/* corners swapped, and now and then V running up */
			int t = x0; x0 = x1; x1 = t;
			t = u0; u0 = u1; u1 = t;
			if (rn(2))
			{
				t = v0; v0 = v1; v1 = t;
			}
		}
		if (shape == 3 && q == 0)
		{
			/* a first quad reversing one column */
			x1 = x0 + 8;
			u0 = x1;
			u1 = x0;
		}
		if (vflip)
		{
			const int t = v0;
			v0 = v1;
			v1 = t;
		}
		put_vertex(s_vtx[nv], c, x0, y0, u0, v0, fst, tw, th);
		put_vertex(s_vtx[nv + 1], c, x1, y1, u1, v1, fst, tw, th);
		if (tri)
		{
			put_vertex(s_vtx[nv + 2], c, x1, y0, u1, v0, fst, tw, th);
			put_vertex(s_vtx[nv + 3], c, x0, y1, u0, v1, fst, tw, th);
			const u16 ix[6] = {(u16)nv, (u16)(nv + 2), (u16)(nv + 3), (u16)(nv + 2), (u16)(nv + 3), (u16)(nv + 1)};
			memcpy(&s_idx[ni], ix, sizeof(ix));
			ni += 6;
			nv += 4;
		}
		else
		{
			s_idx[ni++] = (u16)nv;
			s_idx[ni++] = (u16)(nv + 1);
			nv += 2;
		}
		pmin[0] = std::min(pmin[0], (float)std::min(x0, x1));
		pmin[1] = std::min(pmin[1], (float)std::min(y0, y1));
		pmax[0] = std::max(pmax[0], (float)std::max(x0, x1));
		pmax[1] = std::max(pmax[1], (float)std::max(y0, y1));
		tmin[0] = std::min(tmin[0], (float)std::min(u0, u1));
		tmin[1] = std::min(tmin[1], (float)std::min(v0, v1));
		tmax[0] = std::max(tmax[0], (float)std::max(u0, u1));
		tmax[1] = std::max(tmax[1], (float)std::max(v0, v1));
		/* the next quad: along, or (swizzle) the other axis for both */
		switch (shape)
		{
			/* swizzles: X steps one way, V the other; with a gap of 16
			 * rows below the second quad */
			case 4: x += 8; v += 8; break;
			case 5: x += 8; v += 8; y += (q == 1 ? 24 : 0); break;
			default: x += qw + (rn(4) ? 0 : 8); u += qw; break;
		}
	}
	if (rn(12) == 0)
		ni -= tri ? 3 : 1; /* (not a whole number of quads) */
	r->gs.m_vertex.next = r->gs.m_vertex.tail = nv;
	r->gs.m_index.tail = ni;
	r->gs.m_vt.m_min.p = GSVector4(pmin[0], pmin[1], 0.0f, 0.0f);
	r->gs.m_vt.m_max.p = GSVector4(pmax[0], pmax[1], 1.0f, 0.0f);
	r->gs.m_vt.m_min.t = GSVector4(tmin[0], tmin[1], 0.0f, 0.0f);
	r->gs.m_vt.m_max.t = GSVector4(tmax[0], tmax[1], 0.0f, 0.0f);
	if (!rn(4))
	{
		/* (bounds between pixels: a half on rounds up) */
		static const float fr[] = {0.5f, 0.25f, 0.75f, 0.0f};
		r->gs.m_vt.m_min.p += GSVector4(PICK(fr), PICK(fr), 0.0f, 0.0f);
		r->gs.m_vt.m_max.p += GSVector4(PICK(fr), PICK(fr), 0.0f, 0.0f);
	}
	if (!rn(5))
	{
		r->gs.m_vt.m_min.p += GSVector4((float)rn(9) - 4.0f, (float)rn(3), 0.0f, 0.0f);
		r->gs.m_vt.m_max.p += GSVector4((float)rn(70), (float)rn(70), 0.0f, 0.0f);
		r->gs.m_vt.m_max.t -= GSVector4((float)rn(9), 0.0f, 0.0f, 0.0f);
	}
}

/* A channel shuffle: 8x2 sprites, each reading the texels of a PSMT8 view
 * of a PSMCT32 page that alias the pixels it draws (or, now and then,
 * others) */
static void channel_shuffle_draw(gs_renderer_hw* r)
{
	const GSDrawingContext& c = *static_cast<const GSDrawingContext*>(r->gs.m_context);
	/* (now and then 32 sprites, the most Blood Will Tell's test allows,
	 * or one more) */
	const int nq = rn(4) ? 1 + (int)rn(4) : 32 + (int)rn(2);
	float pmin[2] = {1e9f, 1e9f}, pmax[2] = {-1e9f, -1e9f};
	r->hw.m_cached_ctx.TEX0.PSM = PSMT8;
	r->gs.m_vt.m_primclass = GS_SPRITE_CLASS;
	if (!rn(3))
	{
		/* Terminator 3's: red or green by V, blue's low bits masked */
		r->hw.m_cached_ctx.CLAMP.WMS = 3;
		r->hw.m_cached_ctx.CLAMP.MINU &= ~8u;
		r->hw.m_cached_ctx.FRAME.FBMSK = (pickl<u32>({0xFE, 0xFC, 0xF8, 0xF0, 0xE0, 0xC0, 0x80, 0xFF, 0x7F}) << 24) | 0xFFFFFF;
	}
	for (int q = 0; q < nq; q++)
	{
		int u = (int)rn(32) * 8, v = (int)rn(64) * 2;
		if (r->hw.m_cached_ctx.CLAMP.WMS == CLAMP_REGION_REPEAT)
			u = (u & (int)r->hw.m_cached_ctx.CLAMP.MINU) | (int)r->hw.m_cached_ctx.CLAMP.MAXU;
		if (r->hw.m_cached_ctx.CLAMP.WMT == CLAMP_REGION_REPEAT)
			v = (v & (int)r->hw.m_cached_ctx.CLAMP.MINV) | (int)r->hw.m_cached_ctx.CLAMP.MAXV;
		const int flip = (((v >> 1) ^ (v >> 2)) & 1) << 2;
		int x = ((u & 7) ^ flip) | ((u >> 4) << 3);
		int y = ((v >> 2) << 1) | (v & 1);
		if (!rn(6))
			x += 8 * (int)rn(3);
		const int w = rn(8) ? 8 : 16, h = rn(8) ? 2 : 4;
		put_vertex(s_vtx[2 * q], c, x, y, u & ~7, v & ~1, true, 8, 8);
		put_vertex(s_vtx[2 * q + 1], c, x + w, y + h, (u & ~7) + w, (v & ~1) + h, true, 8, 8);
		s_idx[2 * q] = (u16)(2 * q);
		s_idx[2 * q + 1] = (u16)(2 * q + 1);
		pmin[0] = std::min(pmin[0], (float)x);
		pmin[1] = std::min(pmin[1], (float)y);
		pmax[0] = std::max(pmax[0], (float)(x + w));
		pmax[1] = std::max(pmax[1], (float)(y + h));
	}
	r->gs.m_vertex.next = r->gs.m_vertex.tail = 2 * nq;
	r->gs.m_index.tail = 2 * nq;
	r->gs.m_vt.m_min.p = GSVector4(pmin[0], pmin[1], 0.0f, 0.0f);
	r->gs.m_vt.m_max.p = GSVector4(pmax[0], pmax[1], 1.0f, 0.0f);
}

/* WRC 4's channel shuffles: vertical strips a page wide and aligned,
 * from a texture twice the frame's width */
static void strip_draw(gs_renderer_hw* r)
{
	const GSDrawingContext& c = *static_cast<const GSDrawingContext*>(r->gs.m_context);
	const int x = (int)rn(4) * 64, y = (int)rn(3) * 32, h = 32 * (3 + (int)rn(6));
	const int w = rn(4) ? 8 : 64;
	r->hw.m_cached_ctx.TEX0.PSM = rn(5) ? PSMT8 : PSMCT32;
	r->hw.m_cached_ctx.TEX0.TBW = rn(4) ? r->hw.m_cached_ctx.FRAME.FBW * 2 : r->hw.m_cached_ctx.FRAME.FBW;
	r->gs.m_vt.m_primclass = GS_SPRITE_CLASS;
	put_vertex(s_vtx[0], c, x, y, 0, 0, true, 8, 8);
	put_vertex(s_vtx[1], c, x + w, y + (rn(3) ? 2 : h), w, 2, true, 8, 8);
	s_idx[0] = 0;
	s_idx[1] = 1;
	r->gs.m_vertex.next = r->gs.m_vertex.tail = 2;
	r->gs.m_index.tail = 2;
	r->gs.m_vt.m_min.p = GSVector4((float)x, (float)y, 0.0f, 0.0f);
	r->gs.m_vt.m_max.p = GSVector4((float)(x + 64), (float)(y + h) + (rn(4) ? 0.0f : 0.5f), 1.0f, 0.0f);
}

/* A split texture shuffle: a page aligned shuffle of whole page rows, the
 * next draw's registers lined up the ways the games do (or not quite) */
static void split_draw(gs_renderer_hw* r)
{
	gs_state& s = r->gs;
	gs_hw_state& h = r->hw;
	GSDrawingContext& c = *static_cast<GSDrawingContext*>(s.m_context);
	const int pgy = gs_psm[h.m_cached_ctx.FRAME.PSM].pgs.y;
	const int x = rn(3) ? 0 : (rn(2) ? 8 : (int)rn(8)), u = rn(4) ? x + (rn(2) ? 8 : 0) : 8;
	const int w = 8 * (1 + (int)rn(16)), rows = 1 + (int)rn(4);
	const int ht = rows * pgy + (rn(6) ? 0 : 1);
	const int nb = s.m_backed_up_ctx;
	u32 pages;

	s.m_dirty_gs_regs |= 1;
	if (rn(4))
		s.m_state_flush_reason = GS_FLUSH_UNKNOWN;
	c.scissor.in = GSVector4i(0, 0, 2048, 2048);
	put_vertex(s_vtx[0], c, x, 0, u, 0, true, 10, 10);
	put_vertex(s_vtx[1], c, x + w, ht, u + w, ht, true, 10, 10);
	s_idx[0] = 0;
	s_idx[1] = 1;
	s.m_vertex.next = s.m_vertex.tail = 2;
	s.m_index.tail = 2;
	s.m_vt.m_primclass = GS_SPRITE_CLASS;
	s.m_vt.m_min.p = GSVector4((float)x, 0.0f, 0.0f, 0.0f);
	s.m_vt.m_max.p = GSVector4((float)(x + w) - 0.5f, (float)ht - (rn(3) ? 0.5f : 0.0f), 1.0f, 0.0f);
	s.m_vt.m_min.t = GSVector4((float)u, 0.0f, 0.0f, 0.0f);
	s.m_vt.m_max.t = GSVector4((float)(u + w), (float)ht, 0.0f, 0.0f);
	s.m_v = s_vtx[0];

	/* the next draw: this one's registers, moved on */
	if (nb != (s.m_context == &s.m_env.CTXT[0] ? 0 : 1))
		s.m_env.CTXT[nb] = c;
	pages = (u32)c.FRAME.FBW * (u32)rows;
	switch (rn(5))
	{
		case 0:
			s.m_env.CTXT[nb].TEX0.TBP0 = h.m_cached_ctx.TEX0.TBP0 + (h.m_split_texture_shuffle_pages + pages) * 32;
			s.m_env.CTXT[nb].FRAME.FBP = h.m_cached_ctx.FRAME.FBP + h.m_split_texture_shuffle_pages + pages;
			break;
		case 1:
			s.m_env.CTXT[nb].TEX0.TBP0 = h.m_cached_ctx.TEX0.TBP0 + (h.m_split_texture_shuffle_pages + pages) * 32;
			s.m_env.CTXT[nb].FRAME.FBP = h.m_cached_ctx.FRAME.FBP;
			break;
		case 2:
			s.m_env.CTXT[nb].TEX0.TBP0 = h.m_cached_ctx.TEX0.TBP0 + 32 * ((c.TEX0.TBW * 64) / (u32)w);
			s.m_env.CTXT[nb].FRAME.FBP = h.m_cached_ctx.FRAME.FBP + ((c.FRAME.FBW * 64) / (u32)w);
			break;
		case 3:
		{
			const u32 half = (((u32)s_rts.m_valid.w / 32 / 2) * s_rts.m_TEX0.TBW) + (s_rts.m_TEX0.TBP0 >> 5);
			s.m_env.CTXT[nb].TEX0.TBP0 = half << 5;
			s.m_env.CTXT[nb].FRAME.FBP = half;
			break;
		}
		default:
			s.m_env.CTXT[nb].TEX0.TBP0 += 32 * rn(8);
			break;
	}
}

static bool s_crafted;

/* A shuffle as the draw converts it, onto another texture: widths lined
 * up the ways that pick which way it halves - the next draw's texture
 * just the frame's width, and Call of Duty's doubled twice */
static void convert_case(gs_renderer_hw* r)
{
	gs_state& s = r->gs;
	gs_hw_state& h = r->hw;
	GSDrawingContext& c = *static_cast<GSDrawingContext*>(s.m_context);
	const u32 k = 1 + rn(4);
	const int w = (int)k * 64 * (rn(2) ? 1 : 2), ht = 32 * (1 + (int)rn(8));
	static const GSHWTextureShuffleType ty[] = {GSHWTextureShuffleType::Copy, GSHWTextureShuffleType::Offset,
		GSHWTextureShuffleType::RegionRepeat8, GSHWTextureShuffleType::Reverse};

	s_crafted = true;
	h.m_texture_shuffle_info.type = PICK(ty);
	h.m_texture_shuffle_info.channels = static_cast<GSHWTextureShuffleChannels>(rn(0x200));
	h.m_split_texture_shuffle_pages = 0;
	h.m_cached_ctx.FRAME.FBW = k;
	h.m_cached_ctx.TEX0.TBW = rn(4) ? k : 2 * k;
	h.m_cached_ctx.TEX0.TW = 10;
	h.m_cached_ctx.TEX0.TBP0 = (h.m_cached_ctx.FRAME.FBP << 5) + 32 * (1 + rn(8));
	s_rts.m_TEX0.TBW = rn(2) ? k : 2 * k + 1;
	s_rts.m_valid = GSVector4i(0, 0, (int)k * 64 * (1 + (int)rn(2)), 32 * (1 + (int)rn(16)));
	s_ft.m_TEX0.TBW = rn(4) ? 2 * k : k;
	s_ft.m_valid = GSVector4i(0, 0, 64 * (int)k, rn(2) ? 16 : 32 * (1 + (int)rn(16)));
	s_tex->m_from_target = ref_tgt(&s_ft);
	s_tex->m_target = rn(2);
	s_tex->m_from_target_TEX0.TBW = rn(2) ? k : 2 * k;
	c.CLAMP.WMS = rn(2) ? CLAMP_REGION_CLAMP : rn(2);
	c.CLAMP.MAXU = rn(2) ? 1023 : (u32)w;
	c.scissor.in = GSVector4i(16 * (int)rn(4), 0, 2048, 2048);
	/* the next draw's texture: this frame, as wide or wider */
	s.m_env.PRIM.TME = rn(4) != 0;
	s.m_env.CTXT[s.m_env.PRIM.CTXT].TEX0.TBP0 = rn(4) ? h.m_cached_ctx.FRAME.FBP << 5 : 0;
	s.m_env.CTXT[s.m_env.PRIM.CTXT].TEX0.PSM = rn(4) ? PSMCT32 : PSMCT16;
	s.m_env.CTXT[s.m_env.PRIM.CTXT].TEX0.TBW = ((k + 1) >> 1) + rn(2);
	s.m_vt.m_primclass = GS_SPRITE_CLASS;
	s.m_vt.m_min.p = GSVector4(16.0f * (float)rn(4), 0.0f, 0.0f, 0.0f);
	s.m_vt.m_max.p = GSVector4((float)w, (float)ht, 1.0f, 0.0f);
	s.m_vt.m_min.t = GSVector4(16.0f * (float)rn(4), 0.0f, 0.0f, 0.0f);
	s.m_vt.m_max.t = GSVector4((float)w, (float)ht, 0.0f, 0.0f);
}

/* A channel shuffle picked by its lowest UV: no other test's clamps, the
 * draw on page boundaries, UV at a channel's corner or off it */
static void channel_case(gs_renderer_hw* r)
{
	gs_state& s = r->gs;
	gs_hw_state& h = r->hw;
	static const int uvs[][2] = {{0, 0}, {0, 2}, {8, 0}, {8, 2}, {1, 0}, {0, 1}, {16, 0}, {0, 16}, {8, 3}, {24, 2}};
	const int k = (int)rn(sizeof(uvs) / sizeof(uvs[0]));
	const int px = 64 * (int)rn(4) + (rn(5) ? 0 : 8 * (int)rn(8)), py = 32 * (int)rn(4) + (rn(5) ? 0 : 4 * (int)rn(8));

	s_crafted = true;
	s.m_env.PRIM.FST = 0; /* (an identity, without the sprites to check) */
	h.m_cached_ctx.CLAMP.WMS = rn(3);
	h.m_cached_ctx.CLAMP.WMT = rn(4) ? rn(3) : 3;
	h.m_cached_ctx.TEX0.PSM = rn(4) ? PSMT8 : PSMCT32;
	h.m_cached_ctx.FRAME.PSM = PSMCT32;
	s_rts.m_TEX0.PSM = PSMCT32;
	s.m_r = GSVector4i(px, py, px + 64 * (1 + (int)rn(3)), py + 32 * (1 + (int)rn(3)) + (rn(6) ? 0 : 1));
	s.m_vt.m_min.t = GSVector4((float)uvs[k][0] + (rn(6) ? 0.0f : 0.5f), (float)uvs[k][1], 0.0f, 0.0f);
	s.m_index.tail = rn(2) ? 66 : 2;
}

static void make_state(void)
{
	gs_renderer_hw* r = s_rs;
	gs_state& s = r->gs;
	gs_hw_state& h = r->hw;
	static const GS_PRIM_CLASS pc[] = {GS_SPRITE_CLASS, GS_SPRITE_CLASS, GS_SPRITE_CLASS, GS_TRIANGLE_CLASS, GS_POINT_CLASS, GS_LINE_CLASS};
	static const u32 fr[] = {GS_FLUSH_CONTEXTCHANGE, GS_FLUSH_CONTEXTCHANGE, GS_FLUSH_UNKNOWN, GS_FLUSH_GSTRANSFER};
	const int ctx = (int)rn(2);
	bool fst;

	memset(static_cast<void*>(r), 0, sizeof(*r));
	s_crafted = false;
	s.m_vertex.buff = s_vtx;
	s.m_index.buff = s_idx;
	s.m_draw_env = &s.m_env;
	rand_ctx(s.m_env.CTXT[ctx]);
	next_of(s.m_env.CTXT[ctx ^ 1], s.m_env.CTXT[ctx]);
	s.m_context = &s.m_env.CTXT[ctx];
	s.m_env.PRIM.U64 = rnd();
	s.m_env.PRIM.CTXT = rn(4) ? (ctx ^ 1) : ctx;
	s.m_env.PRIM.TME = rn(10) != 0;
	s.m_env.PRIM.FST = fst = rn(5) != 0;
	s.m_env.PRIM.ABE = rn(2);
	s.m_env.PRIM.AA1 = rn(8) == 0;
	s.m_env.COLCLAMP.CLAMP = rn(2);
	s.PRIM = &s.m_env.PRIM;
	s.m_state_flush_reason = (int)PICK(fr);
	s.m_backed_up_ctx = rn(4) ? (ctx ^ 1) : ctx;
	s.m_dirty_gs_regs = rn(4) ? 1u << rn(20) : 0;
	s.m_vt.m_primclass = PICK(pc);
	s.m_vt.m_filter.value = rnd();
	s.m_vt.m_alpha.valid = true;
	s.m_vt.m_alpha.min = (int)rn(256);
	s.m_vt.m_alpha.max = s.m_vt.m_alpha.min + (int)rn(256 - s.m_vt.m_alpha.min);
	rand_rect(s.m_r, 0, 700); /* (a draw rect is in the scissor: never negative) */
	if (rn(2))
		s.m_r = GSVector4i(rn(4) * 32, rn(4) * 32, rn(4) * 32 + 64 * (1 + rn(2)), rn(4) * 32 + 32 * (1 + rn(2)));

	/* the context as the renderer copied it, now and then not quite */
	h.m_cached_ctx.TEX0 = s.m_context->TEX0;
	h.m_cached_ctx.CLAMP = s.m_context->CLAMP;
	h.m_cached_ctx.TEST = s.m_context->TEST;
	h.m_cached_ctx.FRAME = s.m_context->FRAME;
	h.m_cached_ctx.ZBUF = s.m_context->ZBUF;
	if (!rn(6))
		h.m_cached_ctx.FRAME.FBP += rn(3);
	if (!rn(6))
		h.m_cached_ctx.FRAME.FBW = rn(3);
	if (!rn(6))
		h.m_cached_ctx.TEX0.PSM = PSMT8;
	if (!rn(6))
		h.m_cached_ctx.FRAME.FBMSK = rnd();

	memset(static_cast<void*>(&s_rts), 0, sizeof(s_rts));
	s_rts.m_TEX0.TBP0 = rn(3) ? s.m_context->FRAME.FBP << 5 : rn(8) << 5;
	s_rts.m_base_block = s_rts.m_TEX0.TBP0;
	s_rts.m_block_shift = 14;
	s_rts.m_TEX0.TBW = rn(6) ? 1 + rn(10) : 0;
	s_rts.m_TEX0.PSM = rn(2) ? PSMCT32 : PSMCT16;
	s_rts.m_valid = GSVector4i(0, 0, 64 * (1 + rn(10)), rn(2) ? 448 : 32 * rn(20));
	s_rts.m_32_bits_fmt = rn(2);
	s_tex->m_32_bits_fmt = rn(2);
	make_draw(r, fst);
	switch (rn(8))
	{
		case 0: channel_shuffle_draw(r); break;
		case 1: strip_draw(r); break;
		default: break;
	}
	s.m_v = s_vtx[s_idx[0]];
	if (!rn(6))
		split_draw(r);
	if (!rn(3))
	{
		/* what the shuffle has drawn: this draw's rect, give or take one */
		const GSVector4i d = GSVector4i(s.m_vt.m_min.p.upld(s.m_vt.m_max.p) + GSVector4::cxpr(0.5f));
		h.m_channel_shuffle_written = d + GSVector4i((int)rn(3) - 1, (int)rn(3) - 1, (int)rn(3) - 1, (int)rn(3) - 1);
		h.m_last_channel_shuffle_fbp = s.m_context->FRAME.FBP << 5;
	}
	if (!rn(4))
	{
		/* (bounds between pixels, and now and then none across) */
		static const float fr[] = {0.5f, 0.25f, 0.75f, 0.0f};
		s.m_vt.m_min.p += GSVector4(PICK(fr), PICK(fr), 0.0f, 0.0f);
		if (!rn(4))
			s.m_vt.m_max.p = GSVector4(s.m_vt.m_min.p.x, s.m_vt.m_max.p.y, 1.0f, 0.0f);
		else if (!rn(4))
			s.m_vt.m_max.p = GSVector4(s.m_vt.m_max.p.x, s.m_vt.m_min.p.y, 1.0f, 0.0f);
	}
	if (!rn(5))
		s.m_v.U ^= 16;

	h.m_split_texture_shuffle_pages = rn(3) ? 0 : rn(12);
	h.m_split_texture_shuffle_pages_high = rn(8);
	h.m_split_texture_shuffle_start_FBP = rn(3) ? s.m_context->FRAME.FBP : rn(16);
	h.m_split_texture_shuffle_start_TBP = rnd() & 0x3FFF;
	/* (a split in progress has its width: it is set, never 0, when one starts) */
	h.m_split_texture_shuffle_fbw = (rn(4) || h.m_split_texture_shuffle_pages) ? 1 + rn(10) : rn(2);
	h.m_texture_shuffle_info.type = static_cast<GSHWTextureShuffleType>(rn(11));
	h.m_texture_shuffle_info.channels = static_cast<GSHWTextureShuffleChannels>(rn(0x200));
	h.m_texture_shuffle_info.real_16_bit_source = rn(2);
	h.m_last_channel_shuffle_fbp = (s.m_context->FRAME.FBP << 5) - (rn(4) << 5);
	h.m_last_channel_shuffle_tbw = rn(4);
	h.m_last_channel_shuffle_pgs = GSVector2i(64, 32);
	rand_rect(h.m_channel_shuffle_written, -4, 400);
	if (rn(2))
		h.m_channel_shuffle_written = GSVector4i(0, 0, 64 * (1 + rn(4)), 32 * (1 + rn(4)));


	/* the draw config as an earlier draw left it, and the device */
	for (size_t k = 0; k < sizeof(h.m_conf); k++)
		reinterpret_cast<u8*>(&h.m_conf)[k] = (u8)rnd();
	s_dev.m_features.texture_barrier = rn(2);
	s_dev.m_features.clip_control = rn(2);
	s_rt_tex.m_type = static_cast<GSTextureType>(rn(3) ? GS_TEXTYPE_RENDER_TARGET : GS_TEXTYPE_DEPTH_STENCIL);
	s_rts.m_texture = reinterpret_cast<GSTexture*>(&s_rt_tex);
	s_rts.m_scale = (float)(1 + rn(4));
	s.m_channel_shuffle = rn(4) == 0;
	h.m_channel_shuffle_written = GSVector4i(0, 0, 0, 0) + h.m_channel_shuffle_written;
	if (rn(3))
	{
		/* (depth past what the Z format holds) */
		static const float zs[] = {16777215.0f, 16777216.0f, 65535.0f, 65536.0f, 4294967040.0f, 3e9f, 0.0f};
		s.m_vt.m_max.p = GSVector4(s.m_vt.m_max.p.x, s.m_vt.m_max.p.y, PICK(zs), s.m_vt.m_max.p.w);
	}
	h.m_cached_ctx.TEST.U64 = ((u64)rnd() << 32) | rnd();
	h.m_cached_ctx.ZBUF.PSM = rn(2) ? PSMZ32 : pickl<u32>({PSMZ24, PSMZ16, PSMZ16S, PSMCT32});
	GSConfig.AccurateBlendingUnit = rn(3) ? GS_BLEND_BASIC : GS_BLEND_MINIMUM;
	s.m_primitive_covers_without_gaps = (int)rn(4);

	/* the source and the target it came from, the target's sizes */
	s_rts.m_unscaled_size = GSVector2i(64 * (1 + (int)rn(10)), 32 * (1 + (int)rn(16)));
	s_rts.m_valid_alpha_low = rn(2);
	s_rts.m_valid_alpha_high = rn(2);
	memset(static_cast<void*>(&s_ft), 0, sizeof(s_ft));
	s_ft.m_TEX0.TBW = rn(6) ? 1 + rn(16) : 0;
	s_ft.m_valid = GSVector4i(0, 0, 64 * (1 + (int)rn(12)), 32 * (1 + (int)rn(20)));
	s_tex->m_target = rn(2);
	s_tex->m_from_target = rn(3) ? ref_tgt(&s_ft) : nullptr;
	s_tex->m_from_target_TEX0.U64 = ((u64)rnd() << 32) | rnd();
	s_tex->m_from_target_TEX0.TBW = rn(6) ? 1 + rn(16) : 0;
	s_tex->m_TEX0.TBW = 1 + rn(16);
	s_tex->m_unscaled_size = GSVector2i(64 * (1 + (int)rn(10)), 32 * (1 + (int)rn(16)));
	if (!s_tex->m_from_target)
		s_tex->m_target = false;
	if (!rn(4))
		convert_case(r);
	else if (!rn(4))
		channel_case(r);
	memcpy(static_cast<void*>(s_vtxs), s_vtx, sizeof(s_vtx));
	memcpy(s_idxs, s_idx, sizeof(s_idx));
	if (!s_crafted && rn(3))
	{
		/* (a shuffle detected, as the draw goes on to draw it) */
		restore();
		gs_hw_detect_texture_shuffle(s_r);
		gs_hw_detect_texture_shuffle_second_pass(s_r, &s_rt, s_tex);
		h.m_texture_shuffle_info = s_r->hw.m_texture_shuffle_info;
	}
}

/* --- the comparisons ----------------------------------------------------- */

/* The shuffle info's padding cleared: it is copied or not as the
 * compiler likes, and means nothing */
static void canon(gs_renderer_hw* r)
{
	unsigned char* p = reinterpret_cast<unsigned char*>(&r->hw.m_texture_shuffle_info);
	const size_t end = offsetof(GSHWTextureShuffleInfo, real_16_bit_source) + 1;
	memset(p + end, 0, sizeof(GSHWTextureShuffleInfo) - end);
}

/* Garbage where the C's locals will be, for a field left unset to show */
static void __attribute__((noinline)) scribble_stack(void)
{
	volatile unsigned char junk[4096];
	for (size_t i = 0; i < sizeof(junk); i++)
		junk[i] = 0xA5;
}

template <typename F, typename G>
static void both_bool(const char* what, F c, G ref)
{
	restore();
	scribble_stack();
	const bool a = c(s_r);
	canon(s_r);
	std::vector<unsigned char> ca(reinterpret_cast<unsigned char*>(s_r), reinterpret_cast<unsigned char*>(s_r) + sizeof(*s_r));
	static unsigned char rta[sizeof(gs_tc_target)], va[sizeof(s_vtx)];
	static u16 ia[NV];
	memcpy(rta, &s_rt, sizeof(s_rt));
	memcpy(va, s_vtx, sizeof(s_vtx));
	memcpy(ia, s_idx, sizeof(s_idx));
	restore();
	const bool b = ref(ref_of(s_r));
	canon(s_r);
	if ((memcmp(va, s_vtx, sizeof(s_vtx)) != 0 || memcmp(ia, s_idx, sizeof(s_idx)) != 0) && s_fails++ < 25)
		printf("  FAIL: %s leaves the vertices otherwise (case %lu)\n", what, s_case);
	if (a != b && s_fails++ < 25)
		printf("  FAIL: %s returns %d, the C++ %d (case %lu)\n", what, a, b, s_case);
	if (memcmp(ca.data(), s_r, sizeof(*s_r)) != 0 && s_fails++ < 25)
	{
		size_t i = 0;
		while (ca[i] == reinterpret_cast<unsigned char*>(s_r)[i])
			i++;
		printf("  FAIL: %s leaves the renderer otherwise, from byte %zu (case %lu)\n", what, i, s_case);
	}
	if (memcmp(rta, &s_rt, sizeof(s_rt)) != 0 && s_fails++ < 25)
		printf("  FAIL: %s leaves the target otherwise (case %lu)\n", what, s_case);
}

template <typename F, typename G>
static void both_rect(const char* what, F c, G ref)
{
	restore();
	GSVector4i a;
	c(s_r, a.v);
	restore();
	const GSVector4i b = ref(ref_of(s_r));
	CHECK(a.eq(b), what);
}

static void run_case(void)
{
	both_bool("IsSinglePageDraw", [](gs_renderer_hw* r) { return gs_hw_is_single_page_draw(r); },
		[](GSRendererHW* r) { return r->IsSinglePageDraw(); });
	both_bool("NextDrawColClip", [](gs_renderer_hw* r) { return gs_hw_next_draw_col_clip(r); },
		[](GSRendererHW* r) { return r->NextDrawColClip(); });
	both_bool("IsPossibleChannelShuffle", [](gs_renderer_hw* r) { return gs_hw_is_possible_channel_shuffle(r); },
		[](GSRendererHW* r) { return r->IsPossibleChannelShuffle(); });
	both_bool("IsChannelShuffleIdentity", [](gs_renderer_hw* r) { return gs_hw_is_channel_shuffle_identity(r, false); },
		[](GSRendererHW* r) { return r->IsChannelShuffleIdentity(false); });
	both_bool("IsChannelShuffleIdentity(position)", [](gs_renderer_hw* r) { return gs_hw_is_channel_shuffle_identity(r, true); },
		[](GSRendererHW* r) { return r->IsChannelShuffleIdentity(true); });
	both_bool("IsPageCopy", [](gs_renderer_hw* r) { return gs_hw_is_page_copy(r); },
		[](GSRendererHW* r) { return r->IsPageCopy(); });
	both_bool("NextDrawMatchesShuffle", [](gs_renderer_hw* r) { return gs_hw_next_draw_matches_shuffle(r); },
		[](GSRendererHW* r) { return r->NextDrawMatchesShuffle(); });
	both_bool("IsSplitTextureShuffle", [](gs_renderer_hw* r) { return gs_hw_is_split_texture_shuffle(r, &s_rt); },
		[](GSRendererHW* r) { return r->IsSplitTextureShuffle(ref_tgt(&s_rt)); });
	both_rect("GetSplitTextureShuffleDrawRect", [](gs_renderer_hw* r, int* o) { gs_hw_split_texture_shuffle_draw_rect(r, o); },
		[](GSRendererHW* r) { return r->GetSplitTextureShuffleDrawRect(); });
	both_bool("GetEffectiveTextureShuffleFbmsk",
		[](gs_renderer_hw* r) { r->hw.m_split_texture_shuffle_pages = gs_hw_texture_shuffle_fbmsk(r); return true; },
		[](GSRendererHW* r) { r->m_split_texture_shuffle_pages = r->GetEffectiveTextureShuffleFbmsk(); return true; });
	both_bool("DetectTextureShuffle", [](gs_renderer_hw* r) { gs_hw_detect_texture_shuffle(r); return true; },
		[](GSRendererHW* r) { r->DetectTextureShuffle(); return true; });
	both_bool("DetectTextureShuffleSecondPass",
		[](gs_renderer_hw* r) { gs_hw_detect_texture_shuffle_second_pass(r, &s_rt, s_tex); return true; },
		[](GSRendererHW* r) { r->DetectTextureShuffleSecondPass(ref_tgt(&s_rt), ref_src(s_tex)); return true; });
	both_bool("detect then second pass",
		[](gs_renderer_hw* r) { gs_hw_detect_texture_shuffle(r); gs_hw_detect_texture_shuffle_second_pass(r, &s_rt, s_tex); return true; },
		[](GSRendererHW* r) { r->DetectTextureShuffle(); r->DetectTextureShuffleSecondPass(ref_tgt(&s_rt), ref_src(s_tex)); return true; });
	both_bool("ConvertSpriteTextureShuffle",
		[](gs_renderer_hw* r) { gs_hw_convert_sprite_texture_shuffle(r, &s_rt, s_tex); return true; },
		[](GSRendererHW* r) { r->ConvertSpriteTextureShuffle(ref_tgt(&s_rt), ref_src(s_tex)); return true; });
	both_bool("EmulateTextureShuffleAndFbmask",
		[](gs_renderer_hw* r) { gs_hw_emulate_texture_shuffle_and_fbmask(r, &s_rt, s_tex); return true; },
		[](GSRendererHW* r) { r->EmulateTextureShuffleAndFbmask(ref_tgt(&s_rt), ref_src(s_tex)); return true; });
	both_bool("TestChannelShuffle", [](gs_renderer_hw* r) { return gs_hw_test_channel_shuffle(r, &s_rt); },
		[](GSRendererHW* r) { return r->TestChannelShuffle(ref_tgt(&s_rt)); });
	both_bool("EmulateChannelShuffle(test)", [](gs_renderer_hw* r) { return gs_hw_emulate_channel_shuffle(r, &s_rt, true); },
		[](GSRendererHW* r) { return r->EmulateChannelShuffle(ref_tgt(&s_rt), true); });
	both_bool("EmulateChannelShuffle", [](gs_renderer_hw* r) { return gs_hw_emulate_channel_shuffle(r, &s_rt, false); },
		[](GSRendererHW* r) { return r->EmulateChannelShuffle(ref_tgt(&s_rt), false); });
	both_bool("EmulateZbuffer", [](gs_renderer_hw* r) { gs_hw_emulate_zbuffer(r, &s_rt); return true; },
		[](GSRendererHW* r) { r->EmulateZbuffer(ref_tgt(&s_rt)); return true; });
	both_bool("EmulateZbuffer(no ds)", [](gs_renderer_hw* r) { gs_hw_emulate_zbuffer(r, nullptr); return true; },
		[](GSRendererHW* r) { r->EmulateZbuffer(nullptr); return true; });
	for (int pass = 0; pass < 2; pass++)
	{
		restore();
		float aa = (float)rn(300), ab = aa;
		GSHWDrawConfig::PSSelector pa = static_cast<GSHWDrawConfig::PSSelector&>(s_r->hw.m_conf.ps), pb = pa;
		u32 ta = static_cast<u32>(pa.atst);
		gs_hw_emulate_atst(s_r, &aa, &ta, pass != 0);
		ref_of(s_r)->EmulateATST(ab, pb, pass != 0);
		CHECK(memcmp(&aa, &ab, sizeof(aa)) == 0 && ta == static_cast<u32>(pb.atst), pass ? "EmulateATST(pass 2)" : "EmulateATST");
	}
	both_bool("ChannelShuffleCovered", [](gs_renderer_hw* r) { return gs_hw_channel_shuffle_covered(r); },
		[](GSRendererHW* r) { return r->ChannelShuffleCovered(); });
	both_bool("MagnifiesTexture", [](gs_renderer_hw* r) { return gs_hw_magnifies_texture(r); },
		[](GSRendererHW* r) { return r->MagnifiesTexture(); });
	both_bool("ShuffleKeepsLayout", [](gs_renderer_hw* r) { return gs_hw_shuffle_keeps_layout(r); },
		[](GSRendererHW* r) { return r->ShuffleKeepsLayout(); });
	for (int k = 0; k < 4; k++)
	{
		/* (a rect on a page's edges) */
		const u32 psm = pickl<u32>({PSMCT32, PSMCT16, PSMT8});
		const GSVector2i pgs = gs_lm_psm_table[psm].pgs;
		const int px = (int)rn(4) * pgs.x, py = (int)rn(4) * pgs.y;
		restore();
		s_r->gs.m_r = GSVector4i(px + (int)rn(3) * 8, py + (int)rn(3) * 4, px + pgs.x - 1 + (int)rn(3), py + pgs.y - 1 + (int)rn(3));
		const bool a = gs_hw_draw_within_page(s_r, psm);
		CHECK(a == ref_of(s_r)->DrawWithinPage(psm), "DrawWithinPage (edges)");
	}
	{
		const u32 psm = pickl<u32>({PSMCT32, PSMCT16, PSMT8, PSMT4, PSMZ32});
		restore();
		const bool a = gs_hw_draw_within_page(s_r, psm);
		CHECK(a == ref_of(s_r)->DrawWithinPage(psm), "DrawWithinPage");
	}
}

/* (the stand-alone ones) */
static void run_pure(void)
{
	const u32 m = rn(2) ? rnd() : pickl<u32>({0, 0xFFFF, 0xFF000000u, 0x80F8F8F8u});
	CHECK(gs_hw_mask_32_to_16(m) == GSRendererHW::Convert32BitTo16BitMask(m), "Convert32BitTo16BitMask");
	{
		const u32 bw = rn(4) ? rn(12) : rn(64), psm = pickl<u32>({PSMCT32, PSMCT16, PSMT8, PSMT4, PSMZ16S}), n = rnd() % 4096;
		GSVector4i a;
		gs_hw_draw_rect_for_pages(bw, psm, n, a.v);
		CHECK(a.eq(GSRendererHW::GetDrawRectForPages(bw, psm, n)), "GetDrawRectForPages");
	}
	{
		GSVector4i a, b, c;
		rand_rect(a, -10, 200);
		rand_rect(b, -10, 200);
		switch (rn(5))
		{
			case 0: b = a; break;
			case 1: b = GSVector4i(a.x, a.w, a.z, a.w + (int)rn(50)); break;
			case 2: b = GSVector4i(a.z, a.y, a.z + (int)rn(50), a.w); break;
			case 3: b = GSVector4i(a.x + 1, a.y + 1, a.z - 1, a.w - 1); break;
			default: break;
		}
		if (rn(2))
			std::swap(a, b);
		gs_hw_joined_rect(a.v, b.v, c.v);
		CHECK(c.eq(GSRendererHW::JoinedRect(a, b)), "JoinedRect");
	}
}

/* Every relocated full-height byte-view page must retain its position in
 * the colour target, in either bank and at native or upscaled resolution. */
static void rr5_physical_channel_offsets(void)
{
	unsigned width, bank, page, scale;
	for (width = 640; width <= 720; width += 80)
	{
		const unsigned pitch = width == 720 ? 12 : 10;
		GSConfig.RR5DisplayWidth = width;
		for (bank = 0; bank < 2; bank++)
			for (page = 0; page < pitch * 15; page++)
				for (scale = 1; scale <= 4; scale += 3)
				{
					const unsigned physical = (512 + bank * pitch * 15) * 32;
					const float* off;
					make_state();
					restore();
					s_r->gs.m_env.PRIM.FST = 0;
					s_r->gs.m_env.PRIM.TME = 0; /* no joining with a subsequent draw */
					s_r->gs.m_primitive_covers_without_gaps = GS_GAPS_FOUND;
					s_r->gs.m_index.tail = 2;
					s_r->hw.m_cached_ctx.TEX0.U64 = 0;
					s_r->hw.m_cached_ctx.TEX0.TBP0 = bank * 8960 + page * 32;
					s_r->hw.m_cached_ctx.TEX0.TBW = pitch * 2;
					s_r->hw.m_cached_ctx.TEX0.PSM = PSMT8;
					s_r->hw.m_cached_ctx.TEX0.TW = 8;
					s_r->hw.m_cached_ctx.TEX0.TH = 6;
					s_r->hw.m_cached_ctx.CLAMP.U64 = 0;
					s_r->hw.m_cached_ctx.CLAMP.WMS = CLAMP_REGION_REPEAT;
					s_r->hw.m_cached_ctx.FRAME.FBMSK = 0;
					s_rt_tex.m_type = static_cast<GSTextureType>(GS_TEXTYPE_RENDER_TARGET);
					s_rt.m_texture = reinterpret_cast<GSTexture*>(&s_rt_tex);
					s_rt.m_base_block = physical;
					s_rt.m_TEX0.TBP0 = physical & 0x3fff;
					s_rt.m_TEX0.TBW = pitch;
					s_rt.m_TEX0.PSM = PSMCT32;
					s_rt.m_scale = static_cast<float>(scale);
					CHECK(gs_hw_emulate_channel_shuffle(s_r, &s_rt, false), "RR5 physical shuffle accepted");
					off = reinterpret_cast<const float*>(&s_r->hw.m_conf.cb_ps.ChannelOffset);
					CHECK(off[0] == static_cast<float>((page % pitch) * 64 * scale), "RR5 physical channel page X");
					CHECK(off[1] == static_cast<float>((page / pitch) * 32 * scale), "RR5 physical channel page Y");
					GS_STATE_LM(&s_r->gs)->m_vm_bytes = 2 * VM_SIZE;
					s_r->gs.m_context->FRAME.U64 = 512 + bank * pitch * 15 + page;
					s_r->gs.m_context->scissor.in = GSVector4i(0, 0, 64, 32);
					s_r->gs.m_vt.m_min.p = GSVector4(0, 0, 0, 0);
					s_r->gs.m_vt.m_max.p = GSVector4(64, 32, 0, 0);
					s_r->hw.m_last_channel_shuffle_fbp = physical;
					s_r->hw.m_last_channel_shuffle_tbw = pitch;
					s_r->hw.m_last_channel_shuffle_pgs = GSVector2i(64, 32);
					s_r->hw.m_channel_shuffle_written = GSVector4i((page % pitch) * 64, (page / pitch) * 32,
						(page % pitch + 1) * 64, (page / pitch + 1) * 32);
					CHECK(gs_hw_channel_shuffle_covered(s_r), "RR5 physical FRAME page covered");
					s_r->hw.m_channel_shuffle_written = GSVector4i(0, 0, 0, 0);
					CHECK(!gs_hw_channel_shuffle_covered(s_r), "RR5 physical FRAME page not covered");
				}
	}
	GSConfig.RR5DisplayWidth = 0;
}

int main(int argc, char** argv)
{
	const unsigned long n = argc > 1 ? strtoul(argv[1], nullptr, 10) : 60000ul;
	unsigned long counts[11] = {0};

	gs_psm_init();
	for (int p = 0; p < 64; p++)
		static_cast<gs_psm_attr&>(gs_lm_psm_table[p]) = gs_psm[p];
	GSConfig.Renderer = GS_RENDERER_VK;
	s_r = static_cast<gs_renderer_hw*>(memalign_alloc(64, sizeof(gs_renderer_hw)));
	s_rs = static_cast<gs_renderer_hw*>(memalign_alloc(64, sizeof(gs_renderer_hw)));
	s_tex = static_cast<gs_tc_source*>(calloc(1, sizeof(gs_tc_source)));
	static_assert(sizeof(GSRendererHW) >= sizeof(gs_renderer_hw), "the stand-in holds the C renderer");
	{
		GSRendererHW* ref = ref_of(s_r);
		CHECK(static_cast<void*>(static_cast<gs_hw_state*>(ref)) == static_cast<void*>(&s_r->hw), "the stand-in's layout");
	}

	rr5_physical_channel_offsets();
	for (s_case = 0; s_case < n && s_fails < 25; s_case++)
	{
		make_state();
		run_case();
		run_pure();
		restore();
		gs_hw_detect_texture_shuffle(s_r);
		counts[static_cast<int>(s_r->hw.m_texture_shuffle_info.type) % 11]++;
	}
	printf("  shuffles found by type:");
	for (int i = 0; i < 11; i++)
		printf(" %lu", counts[i]);
	printf("\n");
	/* (each kind seen, or the draws made are no test of it) */
	for (int i = 1; i < 10; i++)
		if (n >= 20000)
			CHECK(counts[i] > 0, "a kind of shuffle never made");
	free(s_tex);
	memalign_free(s_r);
	memalign_free(s_rs);
	if (s_fails)
	{
		printf("gshwshuffle: %d failures\nFAIL\n", s_fails);
		return 1;
	}
	printf("gshwshuffle: %lu draws, as the C++ did\nPASS\n", n);
	return 0;
}
