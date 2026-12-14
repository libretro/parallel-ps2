/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWQuery.c against the C++ it replaces (reference.cpp): random
 * draws, each asked every question on the C and on the reference from the
 * same state, in the same order; the answers, and the alpha range the
 * first question to need it leaves in the trace, must match. Registers are
 * random bits, the vertices a few, their indices in range. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/Renderers/HW/GSRendererHWState.h"

/* (reference.cpp's, as C sees them) */
bool ref_is_rt_written(gs_renderer_hw* r);
bool ref_is_depth_always_passing(gs_renderer_hw* r);
bool ref_is_using_cs_in_blend(gs_renderer_hw* r);
bool ref_is_using_as_in_blend(gs_renderer_hw* r);
bool ref_channels_shared_tex0_frame(gs_renderer_hw* r);
bool ref_is_tbp_frame_or_z(gs_renderer_hw* r, u32 tbp, bool frame_only);
bool ref_are_any_pixels_discarded(gs_renderer_hw* r);
bool ref_is_discarding_dst_color(gs_renderer_hw* r);
bool ref_is_discarding_dst_rgb(gs_renderer_hw* r);
bool ref_is_discarding_dst_alpha(gs_renderer_hw* r);
int ref_constant_direct_write_mem_clear(gs_renderer_hw* r);
u32 ref_constant_clear_color(gs_renderer_hw* r);
u32 ref_constant_clear_depth(gs_renderer_hw* r);
bool ref_is_really_dithered(gs_renderer_hw* r);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
/* (reached only by a textured draw's alpha range, which no draw here
 * works out; and the log) */
void gs_clut_alpha_minmax(gs_clut* c, int* amin, int* amax)
{
	(void)c;
	*amin = 0;
	*amax = 255;
}
static void RETRO_CALLCONV hwq_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwq_log;

#define VCAP 64
#define QUESTIONS 16

static u64 s_rng = 0x9e3779b97f4a7c15ull;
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
	GSDrawingEnvironment* env;
	GIFRegPRIM* prim;
} side;

static void side_init(side* s)
{
	s->r    = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	s->vtx  = (union gs_vertex*)memalign_alloc(64, sizeof(union gs_vertex) * VCAP);
	s->idx  = (u16*)memalign_alloc(64, sizeof(u16) * VCAP * 3);
	s->ctx  = (gs_drawing_context*)memalign_alloc(64, sizeof(gs_drawing_context));
	s->env  = (GSDrawingEnvironment*)memalign_alloc(64, sizeof(GSDrawingEnvironment));
	s->prim = (GIFRegPRIM*)memalign_alloc(64, sizeof(GIFRegPRIM));
}

static void side_free(side* s)
{
	memalign_free(s->prim);
	memalign_free(s->env);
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
	s->r->gs.m_draw_env    = s->env;
	s->r->gs.PRIM          = s->prim;
}

static void side_copy(side* b, const side* a)
{
	memcpy((void*)b->r, (const void*)a->r, sizeof(gs_renderer_hw));
	memcpy((void*)b->vtx, (const void*)a->vtx, sizeof(union gs_vertex) * VCAP);
	memcpy(b->idx, a->idx, sizeof(u16) * VCAP * 3);
	memcpy((void*)b->ctx, (const void*)a->ctx, sizeof(gs_drawing_context));
	memcpy((void*)b->env, (const void*)a->env, sizeof(GSDrawingEnvironment));
	memcpy(b->prim, a->prim, sizeof(GIFRegPRIM));
	side_point(b);
}

static void make_draw(side* s)
{
	struct gs_state* g = &s->r->gs;
	gs_hw_cached_ctx* c = &s->r->hw.m_cached_ctx;
	u32 i, n, k;

	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	memset((void*)s->ctx, 0, sizeof(gs_drawing_context));
	memset((void*)s->env, 0, sizeof(GSDrawingEnvironment));
	side_point(s);

	GS_STATE_LM(g)->m_vm_bytes = (rnd() & 1) ? 4u << 20 : 8u << 20;
	c->TEST.U64  = rnd64();
	c->FRAME.U64 = rnd64();
	c->ZBUF.U64  = rnd64();
	c->TEX0.U64  = rnd64();
	/* formats a game uses, often */
	if (rnd() & 1)
	{
		static const u32 fp[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S };
		static const u32 zp[] = { PSMZ32, PSMZ24, PSMZ16, PSMZ16S };
		static const u32 tp[] = { PSMCT32, PSMCT24, PSMCT16, PSMT8, PSMT4, PSMT8H, PSMZ32, PSMZ16 };
		c->FRAME.PSM = fp[rnd_n(4)];
		c->ZBUF.PSM  = zp[rnd_n(4)] & 0xf;
		c->TEX0.PSM  = tp[rnd_n(8)];
		if (rnd() & 1)
		{
			/* none, one bit, a channel, or the colour */
			static const u32 fm[] = { 0, 0, 1, 0x80000000u, 0xFF000000u, 0x00FFFFFFu, 0x00800000u };
			c->FRAME.FBMSK = fm[rnd_n(7)];
		}
		/* the frame on the depth buffer */
		if (rnd_n(4) == 0)
			c->FRAME.FBP = c->ZBUF.ZBP;
	}
	s->ctx->ALPHA.U64 = rnd64();
	if (rnd_n(4) == 0)
		s->ctx->ALPHA.FIX = (u8)((rnd() & 1) ? 0 : 0x80);
	s->ctx->FBA.U64      = rnd64();
	s->prim->U64         = rnd64();
	s->env->SCANMSK.U64  = rnd64();
	s->env->DTHE.U64     = rnd64();
	s->env->DIMX.U64     = (rnd() & 3) ? rnd64() : 0;
	GSConfig.Dithering   = rnd_n(3);

	g->m_vt.m_primclass   = (GS_PRIM_CLASS)rnd_n(4);
	g->m_vt.m_eq.value    = (rnd() & 1) ? 0xffffffffu : rnd();
	/* the alpha range, worked out or not yet: the C works it out from
	 * the vertices alone, so an untextured draw then */
	g->m_vt.m_alpha.valid = (rnd() & 3) != 0;
	g->m_vt.m_alpha.min   = (int)rnd_n(256);
	{
		static const int am[] = { 0, 1, 2, 127, 128, 255 };
		g->m_vt.m_alpha.max = (rnd() & 1) ? am[rnd_n(6)] : (int)rnd_n(256);
	}
	if (!g->m_vt.m_alpha.valid)
		s->prim->TME = 0;
	{
		float w = (rnd() & 1) ? 255.0f : (float)rnd_n(256);
		memcpy((char*)&g->m_vt.m_min.p + 12, &w, 4);
	}

	n = 2 + rnd_n(VCAP - 2);
	g->m_vertex.head = 0;
	g->m_vertex.tail = n;
	g->m_vertex.next = (rnd() & 3) ? n : 2;
	g->m_index.tail  = (rnd() & 1) ? (n / 6) * 6 : n;
	for (i = 0; i < VCAP; i++)
		for (k = 0; k < 8; k++)
			s->vtx[i].w[k] = rnd();
	for (i = 0; i < VCAP * 3; i++)
		s->idx[i] = (u16)rnd_n(n);
	if (rnd() & 1)
		s->vtx[1].f.XYZ.Z = 0xffffffffu; /* a depth at the format's max */
	/* a quad, from two triangles sharing an edge; three of its indices
	 * the draw's, or all six */
	if (g->m_vt.m_primclass == GS_TRIANGLE_CLASS && (rnd() & 1))
	{
		static const u16 qi[6] = { 0, 1, 2, 1, 2, 3 };
		const u16 x0 = (u16)rnd(), x1 = (u16)rnd(), y0 = (u16)rnd(), y1 = (u16)rnd();
		const u32 z = rnd();
		for (i = 0; i < 4; i++)
		{
			s->vtx[i].f.XYZ.X = (i & 1) ? x1 : x0;
			s->vtx[i].f.XYZ.Y = (i & 2) ? y1 : y0;
			s->vtx[i].f.XYZ.Z = z;
		}
		memcpy(s->idx, qi, sizeof(qi));
		g->m_index.tail = (rnd() & 1) ? 6 : 3;
	}
}

static long s_checks, s_fails;

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 50000;
	side c, ref;
	u32 seed, i;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i], &gs_psm[i], sizeof(gs_psm[i]));
	side_init(&c);
	side_init(&ref);
	for (seed = 1; seed <= n; seed++)
	{
		u32 a[QUESTIONS], b[QUESTIONS];
		u32 tbp;
		bool frame_only;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		make_draw(&ref);
		side_copy(&c, &ref);
		/* a texture at the frame, at the depth buffer, or elsewhere */
		tbp = rnd_n(3) == 0 ? gs_frame_block_for_memory(&ref.r->hw.m_cached_ctx.FRAME, GS_STATE_LM(&ref.r->gs)->m_vm_bytes)
		    : rnd_n(2) == 0 ? gs_zbuf_block_for_memory(&ref.r->hw.m_cached_ctx.ZBUF, GS_STATE_LM(&ref.r->gs)->m_vm_bytes)
		                    : rnd() & 0x3fff;
		frame_only = (rnd() & 1) != 0;

		a[0]  = gs_hw_is_rt_written(c.r);
		a[1]  = gs_hw_is_depth_always_passing(c.r);
		a[2]  = gs_hw_is_using_cs_in_blend(c.r);
		a[3]  = gs_hw_is_using_as_in_blend(c.r);
		a[4]  = gs_hw_channels_shared_tex0_frame(c.r);
		a[5]  = gs_hw_is_tbp_frame_or_z(c.r, tbp, frame_only);
		a[6]  = gs_hw_are_any_pixels_discarded(c.r);
		a[7]  = gs_hw_is_discarding_dst_color(c.r);
		a[8]  = gs_hw_is_discarding_dst_rgb(c.r);
		a[9]  = gs_hw_is_discarding_dst_alpha(c.r);
		a[10] = (u32)gs_hw_constant_direct_write_mem_clear(c.r);
		a[11] = gs_hw_constant_clear_color(c.r);
		a[12] = gs_hw_constant_clear_depth(c.r);
		a[13] = gs_hw_is_really_dithered(c.r);
		a[14] = (u32)c.r->gs.m_vt.m_alpha.valid | ((u32)c.r->gs.m_vt.m_alpha.min << 1);
		a[15] = (u32)c.r->gs.m_vt.m_alpha.max;

		b[0]  = ref_is_rt_written(ref.r);
		b[1]  = ref_is_depth_always_passing(ref.r);
		b[2]  = ref_is_using_cs_in_blend(ref.r);
		b[3]  = ref_is_using_as_in_blend(ref.r);
		b[4]  = ref_channels_shared_tex0_frame(ref.r);
		b[5]  = ref_is_tbp_frame_or_z(ref.r, tbp, frame_only);
		b[6]  = ref_are_any_pixels_discarded(ref.r);
		b[7]  = ref_is_discarding_dst_color(ref.r);
		b[8]  = ref_is_discarding_dst_rgb(ref.r);
		b[9]  = ref_is_discarding_dst_alpha(ref.r);
		b[10] = (u32)ref_constant_direct_write_mem_clear(ref.r);
		b[11] = ref_constant_clear_color(ref.r);
		b[12] = ref_constant_clear_depth(ref.r);
		b[13] = ref_is_really_dithered(ref.r);
		b[14] = (u32)ref.r->gs.m_vt.m_alpha.valid | ((u32)ref.r->gs.m_vt.m_alpha.min << 1);
		b[15] = (u32)ref.r->gs.m_vt.m_alpha.max;

		for (i = 0; i < QUESTIONS; i++)
		{
			s_checks++;
			if (a[i] != b[i] && s_fails++ < 12)
				printf("FAIL seed %u question %u: C %08x, C++ %08x\n", seed, i, a[i], b[i]);
		}
	}
	side_free(&c);
	side_free(&ref);
	printf("%s: gshwquery, %u draws, %ld checks, %ld differ\n", s_fails ? "FAIL" : "PASS", n, s_checks, s_fails);
	return s_fails != 0;
}
