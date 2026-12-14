/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWClear.c and gs_hw_replace_vertices_with_sprite against the
 * C++ they replace (reference.cpp): random draws, each run through one
 * function on the C and on the reference from the same state; what each
 * leaves (the vertices, the trace, the draw's rect, list and overlap, the
 * cached FRAME/ZBUF/TEST, the context with its scissor and offsets) and
 * what it answers must match byte for byte. The draws are steered onto
 * the paths that rewrite: frame and Z at one page, constant strips, page
 * aligned rects. The texture cache is a stand-in that answers both the
 * same: no target, or one with or without valid RGB. */
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"

/* (reference.cpp's, as C sees them; C++ references are pointers) */
void ref_replace_vertices_with_sprite_uv(gs_renderer_hw* r, const gs_recti* rect, const gs_recti* uv_rect,
	const gs_point* size, const gs_recti* scissor);
void ref_replace_vertices_with_sprite(gs_renderer_hw* r, const gs_recti* rect, const gs_point* size);
void ref_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm);
void ref_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm);
bool ref_detect_striped_double_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds);
bool ref_detect_redundant_buffer_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds, u32 fm_mask);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hwc_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwc_log;
/* (GSDrawQuery.c's textured alpha range, which nothing here reaches) */
void gs_clut_alpha_minmax(gs_clut* c, int* amin, int* amax)
{
	(void)c;
	*amin = 0;
	*amax = 255;
}

/* The texture cache's lookup: the case's answer, asked for by either */
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static gs_tc_target s_target;
static int s_target_kind; /* 0 none, 1 valid RGB, 2 not */
static u32 s_lookups;
gs_tc_target* gs_tc_target_with_shared_bits(gs_fast_list* const lists[2], u32 BP, u32 PSM)
{
	(void)lists;
	s_lookups += 1u + (BP & 0x3fffu) * 7u + PSM * 131u;
	if (s_target_kind == 0)
		return NULL;
	s_target.m_valid_rgb = s_target_kind == 1;
	return &s_target;
}

#define VCAP 64

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }
static u64 rnd64(void) { return ((u64)rnd() << 32) | rnd(); }

typedef struct side
{
	gs_renderer_hw* r;
	union gs_vertex* vtx;
	u16* idx;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
} side;

static void side_init(side* s)
{
	s->r    = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	s->vtx  = (union gs_vertex*)memalign_alloc(64, sizeof(union gs_vertex) * VCAP);
	s->idx  = (u16*)memalign_alloc(64, sizeof(u16) * VCAP * 3);
	s->ctx  = (gs_drawing_context*)memalign_alloc(64, sizeof(gs_drawing_context));
	s->prim = (GIFRegPRIM*)memalign_alloc(64, sizeof(GIFRegPRIM));
}

static void side_free(side* s)
{
	memalign_free(s->prim);
	memalign_free(s->ctx);
	memalign_free(s->idx);
	memalign_free(s->vtx);
	memalign_free(s->r);
}

static void side_point(side* s)
{
	s->r->gs.m_vertex.buff = s->vtx;
	s->r->gs.m_index.buff  = s->idx;
	s->r->gs.m_context     = s->ctx;
	s->r->gs.PRIM          = s->prim;
}

static void side_copy(side* b, const side* a)
{
	memcpy((void*)b->r, (const void*)a->r, sizeof(gs_renderer_hw));
	memcpy((void*)b->vtx, (const void*)a->vtx, sizeof(union gs_vertex) * VCAP);
	memcpy(b->idx, a->idx, sizeof(u16) * VCAP * 3);
	memcpy((void*)b->ctx, (const void*)a->ctx, sizeof(gs_drawing_context));
	memcpy(b->prim, a->prim, sizeof(GIFRegPRIM));
	side_point(b);
}

static void rnd_bytes(void* p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		((u8*)p)[i] = (u8)rnd();
}

static const u32 s_fpsm[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S };
static const u32 s_zpsm[] = { PSMZ32, PSMZ24, PSMZ16, PSMZ16S };

static void make_draw(side* s)
{
	struct gs_state* g = &s->r->gs;
	gs_hw_cached_ctx* c = &s->r->hw.m_cached_ctx;
	gs_recti* rr = (gs_recti*)&g->m_r;
	u32 i, n, z, vm;

	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	rnd_bytes((void*)s->ctx, sizeof(gs_drawing_context));
	s->ctx->offset.fzb4 = NULL;
	side_point(s);
	vm = (rnd_n(4) == 0) ? 8u << 20 : 4u << 20;
	GS_STATE_LM(g)->m_vm_bytes = vm;

	c->TEST.U64  = rnd64();
	c->FRAME.U64 = rnd64();
	c->ZBUF.U64  = rnd64();
	c->TEX0.U64  = rnd64();
	s->prim->U64 = rnd64();
	if (rnd() & 3)
	{
		/* the formats a clear draws, the frame and Z at one page or one
		 * apart, nothing masked */
		c->FRAME.PSM = s_fpsm[rnd_n(4)];
		c->ZBUF.PSM  = (rnd() & 1) ? (c->FRAME.PSM | 0x30) : s_zpsm[rnd_n(4)];
		c->ZBUF.ZBP  = rnd_n(vm == (8u << 20) ? 1024 : 512);
		c->FRAME.FBP = c->ZBUF.ZBP + (u32)(rnd_n(3) ? 0 : (rnd() & 1) ? 1 : -1);
		c->FRAME.FBW = 1 + rnd_n(16);
		c->ZBUF.ZMSK = rnd_n(5) == 0;
		c->FRAME.FBMSK = (rnd() & 1) ? 0 : (rnd() & 1) ? 0xFF000000u : rnd();
	}

	g->m_vt.m_primclass = (GS_PRIM_CLASS)rnd_n(4);
	g->m_vt.m_eq.value  = (rnd() & 3) ? 0xffffffffu : rnd();
	rnd_bytes(&g->m_vt.m_min, sizeof(g->m_vt.m_min));
	rnd_bytes(&g->m_vt.m_max, sizeof(g->m_vt.m_max));

	/* the draw's rect, often page aligned */
	rr->x = (int)rnd_n(1024) - 64;
	rr->y = (int)rnd_n(512);
	rr->z = rr->x + 1 + (int)rnd_n(1024);
	rr->w = rr->y + 1 + (int)rnd_n(512);
	if (rnd() & 1)
	{
		rr->x &= ~63;
		rr->z = (rr->z + 63) & ~63;
	}
	g->m_drawlist.count = 1 + rnd_n(5);
	g->m_prim_overlap   = (int)rnd_n(3);

	n = 2 + rnd_n(VCAP - 2);
	g->m_vertex.head = rnd_n(n);
	g->m_vertex.tail = n;
	g->m_vertex.next = n;
	g->m_index.tail  = n;
	for (i = 0; i < VCAP; i++)
		rnd_bytes(&s->vtx[i], sizeof(s->vtx[i]));
	for (i = 0; i < VCAP * 3; i++)
		s->idx[i] = (u16)rnd_n(n);
	/* one colour and depth, the same value; vertices in strips the
	 * width of a page, or half */
	if (rnd() & 1)
	{
		const u32 pgx = (u32)gs_lm_psm_table[c->FRAME.PSM].attr.pgs.x;
		const u32 step = ((rnd() & 1) ? pgx : pgx / 2) + (rnd_n(4) == 0 ? 1 : 0);
		u32 x = rnd() & 0x3ff;
		z = rnd();
		for (i = 0; i < n; i++)
		{
			s->vtx[i].f.XYZ.X = (u16)(x << 4);
			x += (rnd_n(6) == 0) ? 0 : step;
		}
		s->vtx[1].f.XYZ.Z = z;
		s->vtx[1].w[2]    = (rnd() & 3) ? z : rnd();
	}
}

/* The contexts the same, but for the padding after each offset's last
 * field, which a C++ GSOffset copy zeroes and a C gs_offset copy leaves */
static int ctx_same(const gs_drawing_context* a, const gs_drawing_context* b)
{
	static gs_drawing_context x, y;
	const size_t used = offsetof(gs_offset, psm) + sizeof(int);
	memcpy((void*)&x, (const void*)a, sizeof(x));
	memcpy((void*)&y, (const void*)b, sizeof(y));
	memset((char*)&x.offset.fb + used, 0, sizeof(gs_offset) - used);
	memset((char*)&y.offset.fb + used, 0, sizeof(gs_offset) - used);
	memset((char*)&x.offset.zb + used, 0, sizeof(gs_offset) - used);
	memset((char*)&y.offset.zb + used, 0, sizeof(gs_offset) - used);
	return memcmp((const void*)&x, (const void*)&y, sizeof(x)) == 0;
}

/* What a function leaves, apart from where the buffers are */
static void compare(const side* a, const side* b, u32 seed, const char* what, long* fails)
{
	const struct gs_state* ga = &a->r->gs;
	const struct gs_state* gb = &b->r->gs;
	int bad = 0;
	bad |= memcmp((const void*)a->vtx, (const void*)b->vtx, sizeof(union gs_vertex) * VCAP) != 0;
	bad |= (memcmp(&ga->m_vt.m_min, &gb->m_vt.m_min, sizeof(ga->m_vt.m_min)) != 0) << 1;
	bad |= (memcmp(&ga->m_vt.m_max, &gb->m_vt.m_max, sizeof(ga->m_vt.m_max)) != 0) << 2;
	bad |= (ga->m_vt.m_eq.value != gb->m_vt.m_eq.value || ga->m_vt.m_primclass != gb->m_vt.m_primclass) << 3;
	bad |= (memcmp(&ga->m_r, &gb->m_r, sizeof(ga->m_r)) != 0) << 4;
	bad |= (ga->m_vertex.head != gb->m_vertex.head || ga->m_vertex.tail != gb->m_vertex.tail
		|| ga->m_vertex.next != gb->m_vertex.next || ga->m_index.tail != gb->m_index.tail) << 5;
	bad |= (ga->m_drawlist.count != gb->m_drawlist.count || ga->m_prim_overlap != gb->m_prim_overlap) << 6;
	bad |= (memcmp(&a->r->hw.m_cached_ctx, &b->r->hw.m_cached_ctx, sizeof(a->r->hw.m_cached_ctx)) != 0) << 7;
	bad |= (!ctx_same(a->ctx, b->ctx)) << 8;
	if (bad && (*fails)++ < 12)
		printf("FAIL seed %u %s: differs in %03x\n", seed, what, (unsigned)bad);
}

static long s_checks, s_fails;
static u32 s_rewrites;

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	side c, ref;
	u32 seed, i;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	side_init(&c);
	side_init(&ref);
	for (seed = 1; seed <= n; seed++)
	{
		const u32 which = seed % 6;
		u32 ra = 0, rb = 0, la, lb;
		bool art = false, ads = false, brt = false, bds = false;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		make_draw(&ref);
		side_copy(&c, &ref);
		s_target_kind = (int)rnd_n(3);
		s_lookups = 0;
		switch (which)
		{
			case 0:
			{
				gs_recti rect, uv, sc;
				gs_point size;
				rect.x = (int)rnd_n(4096) - 2048; rect.y = (int)rnd_n(4096) - 2048;
				rect.z = (int)rnd_n(4096) - 2048; rect.w = (int)rnd_n(4096) - 2048;
				uv.x = (int)rnd_n(2048); uv.y = (int)rnd_n(2048);
				uv.z = (int)rnd_n(2048); uv.w = (int)rnd_n(2048);
				sc.x = (int)rnd(); sc.y = (int)rnd(); sc.z = (int)rnd(); sc.w = (int)rnd();
				size.x = 1 + (int)rnd_n(1024);
				size.y = 1 + (int)rnd_n(1024);
				gs_hw_replace_vertices_with_sprite_uv(c.r, &rect, &uv, &size, &sc);
				ref_replace_vertices_with_sprite_uv(ref.r, &rect, &uv, &size, &sc);
				break;
			}
			case 1:
			{
				/* (the draw's own rect, as the detectors pass it) */
				gs_point size;
				size.x = 1 + (int)rnd_n(4);
				size.y = 1 + (int)rnd_n(4);
				gs_hw_replace_vertices_with_sprite(c.r, (const gs_recti*)&c.r->gs.m_r, &size);
				ref_replace_vertices_with_sprite(ref.r, (const gs_recti*)&ref.r->gs.m_r, &size);
				break;
			}
			case 2:
			{
				const u32 bp = rnd() & 0x3fff, bw = rnd_n(64), psm = s_fpsm[rnd_n(4)];
				gs_hw_set_new_frame(c.r, bp, bw, psm);
				ref_set_new_frame(ref.r, bp, bw, psm);
				break;
			}
			case 3:
			{
				const u32 bp = rnd() & 0x3fff, psm = s_zpsm[rnd_n(4)];
				gs_hw_set_new_zbuf(c.r, bp, psm);
				ref_set_new_zbuf(ref.r, bp, psm);
				break;
			}
			case 4:
				ra = gs_hw_detect_striped_double_clear(c.r, &art, &ads);
				la = s_lookups;
				s_lookups = 0;
				rb = ref_detect_striped_double_clear(ref.r, &brt, &bds);
				lb = s_lookups;
				break;
			default:
			{
				const u32 fm = (rnd() & 1) ? gs_lm_psm_table[c.r->hw.m_cached_ctx.FRAME.PSM].attr.fmsk : rnd();
				ra = gs_hw_detect_redundant_buffer_clear(c.r, &art, &ads, fm);
				la = s_lookups;
				s_lookups = 0;
				rb = ref_detect_redundant_buffer_clear(ref.r, &brt, &bds, fm);
				lb = s_lookups;
				break;
			}
		}
		if (which < 4)
			la = lb = 0;
		s_checks++;
		s_rewrites += ra;
		if ((ra != rb || art != brt || ads != bds || la != lb) && s_fails++ < 12)
			printf("FAIL seed %u case %u: C %u %d %d (%u), C++ %u %d %d (%u)\n", seed, which, ra, art, ads, la,
				rb, brt, bds, lb);
		compare(&c, &ref, seed, which == 4 ? "striped" : which == 5 ? "redundant" : "replace/set", &s_fails);
	}
	side_free(&c);
	side_free(&ref);
	printf("%s: gshwclear, %u draws, %u detected, %ld checks, %ld differ\n", s_fails ? "FAIL" : "PASS", n, s_rewrites,
		s_checks, s_fails);
	return s_fails != 0;
}
