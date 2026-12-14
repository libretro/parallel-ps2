/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWVertex.c against the C++ it replaces (reference.cpp): random
 * draws through each pass, run on the C and on the reference from the same
 * state and compared after - the vertex and index buffers bit for bit,
 * their counts, and for SnapSpriteEdges the draw's extent (m_r, the trace's
 * min and max) and the snapped flag. Vertices are random bits half the
 * time (NaN, infinities, denormals and all), and sprites a GS draws the
 * rest: edges near the offset, texture coordinates inside a texture, Q
 * mostly equal across a sprite. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include "common/Pcsx2Defs.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
/* (reference.cpp's, as C sees them) */
void ref_lines_to_sprites(gs_renderer_hw* r);
void ref_expand_line_indices(gs_renderer_hw* r);
void ref_round_sprite_offset_linear(gs_renderer_hw* r);
void ref_round_sprite_offset_nearest(gs_renderer_hw* r);
void ref_snap_sprite_edges(gs_renderer_hw* r, bool centre_linear);

#define VCAP 1024  /* vertices */
#define ICAP 8192  /* indices */

static u64 s_rng = 0x9e3779b97f4a7c15ull;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }
static float rnd_f(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xffffff) / 16777216.0f; }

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
	s->r    = (gs_renderer_hw*)(memalign_alloc(64, sizeof(gs_renderer_hw)));
	s->vtx  = (union gs_vertex*)(memalign_alloc(64, sizeof(union gs_vertex) * VCAP));
	s->idx  = (u16*)(memalign_alloc(64, sizeof(u16) * ICAP));
	s->ctx  = (gs_drawing_context*)(memalign_alloc(64, sizeof(gs_drawing_context)));
	s->prim = (GIFRegPRIM*)(memalign_alloc(64, sizeof(GIFRegPRIM)));
}

static void side_free(side* s)
{
	memalign_free(s->prim);
	memalign_free(s->ctx);
	memalign_free(s->idx);
	memalign_free(s->vtx);
	memalign_free(s->r);
}

/* b made the same as a, its pointers its own */
static void side_copy(side* b, const side* a)
{
	memcpy((void*)b->r, (const void*)a->r, sizeof(gs_renderer_hw));
	memcpy((void*)b->vtx, (const void*)a->vtx, sizeof(union gs_vertex) * VCAP);
	memcpy(b->idx, a->idx, sizeof(u16) * ICAP);
	memcpy((void*)b->ctx, (const void*)a->ctx, sizeof(gs_drawing_context));
	memcpy(b->prim, a->prim, sizeof(GIFRegPRIM));
	b->r->gs.m_vertex.buff = b->vtx;
	b->r->gs.m_index.buff  = b->idx;
	b->r->gs.m_context     = b->ctx;
	b->r->gs.PRIM          = b->prim;
}

static long s_checks, s_fails;
static void check(const char* what, const char* field, u32 seed, const void* a, const void* b, size_t n)
{
	s_checks++;
	if (memcmp(a, b, n))
	{
		if (s_fails++ < 12)
			printf("FAIL %s seed %u: %s differs\n", what, seed, field);
	}
}

static void compare(const char* what, u32 seed, const side* c, const side* ref)
{
	const struct gs_state* a = &c->r->gs;
	const struct gs_state* b = &ref->r->gs;
	check(what, "vertices", seed, c->vtx, ref->vtx, sizeof(union gs_vertex) * VCAP);
	check(what, "indices", seed, c->idx, ref->idx, sizeof(u16) * ICAP);
	check(what, "vertex counts", seed, &a->m_vertex.head, &b->m_vertex.head, sizeof(u32));
	check(what, "vertex tail", seed, &a->m_vertex.tail, &b->m_vertex.tail, sizeof(u32));
	check(what, "vertex next", seed, &a->m_vertex.next, &b->m_vertex.next, sizeof(u32));
	check(what, "index tail", seed, &a->m_index.tail, &b->m_index.tail, sizeof(u32));
	check(what, "m_r", seed, &a->m_r, &b->m_r, 16);
	check(what, "trace min", seed, &a->m_vt.m_min, &b->m_vt.m_min, sizeof(a->m_vt.m_min));
	check(what, "trace max", seed, &a->m_vt.m_max, &b->m_vt.m_max, sizeof(a->m_vt.m_max));
	check(what, "snapped", seed, &c->r->hw.m_sprite_edges_snapped, &ref->r->hw.m_sprite_edges_snapped, sizeof(bool));
}

/* A random draw: the counts and registers, and vertices as random bits or
 * as a GS would send them */
static void make_draw(side* s, u32 max_vertices)
{
	struct gs_state* g = &s->r->gs;
	const int raw      = rnd_n(4) == 0;
	const int ox       = (int)rnd_n(4096) << 4;
	const int oy       = (int)rnd_n(4096) << 4;
	/* sometimes every sprite flat in x or in y, so the draw's extent is
	 * empty on that axis */
	const u32 flat     = rnd_n(8) == 0 ? 1 + rnd_n(2) : 0;
	u32 i, n;

	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	memset((void*)s->vtx, 0, sizeof(union gs_vertex) * VCAP);
	for (i = 0; i < ICAP; i++)
		s->idx[i] = (u16)rnd();
	memset((void*)s->ctx, 0, sizeof(gs_drawing_context));
	memset(s->prim, 0, sizeof(GIFRegPRIM));

	g->m_vertex.buff = s->vtx;
	g->m_index.buff  = s->idx;
	g->m_context     = s->ctx;
	g->PRIM          = s->prim;
	s->ctx->XYOFFSET.OFX = (u32)ox;
	s->ctx->XYOFFSET.OFY = (u32)oy;
	s->prim->TME = rnd() & 1;
	s->prim->FST = rnd() & 1;
	s->r->hw.m_cached_ctx.TEX0.TW = rnd_n(11);
	s->r->hw.m_cached_ctx.TEX0.TH = rnd_n(11);
	s->r->hw.m_field_rows         = (rnd() & 3) == 0;
	g->m_vt.m_accurate_stq        = rnd() & 1;
	g->m_vt.m_filter.value        = rnd() & 15;
	memset(&g->m_r, 0x5a, 16);

	n = (rnd_n(max_vertices / 2) + (rnd_n(8) == 0 ? 0 : 1)) * 2;
	if (rnd_n(16) == 0)
		n |= 1; /* an odd one out */
	if (n > max_vertices)
		n = max_vertices;
	g->m_vertex.head = 0;
	g->m_vertex.tail = n;
	g->m_vertex.next = n;
	g->m_index.tail  = n;

	for (i = 0; i < n; i++)
	{
		union gs_vertex* v = &s->vtx[i];
		if (raw)
		{
			u32 w[8];
			u32 k;
			for (k = 0; k < 8; k++)
				w[k] = rnd();
			memcpy((void*)v, w, sizeof(w));
		}
		else
		{
			const int corner = i & 1;
			const int base_x = ox + (int)rnd_n(640 << 4);
			const int base_y = oy + (int)rnd_n(448 << 4);
			v->f.XYZ.X = (u16)(corner && i ? (int)s->vtx[i - 1].f.XYZ.X + (int)rnd_n(256 << 4) - (rnd_n(8) == 0 ? (int)rnd_n(64 << 4) : 0) : base_x);
			v->f.XYZ.Y = (u16)(corner && i ? (int)s->vtx[i - 1].f.XYZ.Y + (int)rnd_n(256 << 4) - (rnd_n(8) == 0 ? (int)rnd_n(64 << 4) : 0) : base_y);
			if (rnd_n(16) == 0 && corner && i)
				v->f.XYZ.X = s->vtx[i - 1].f.XYZ.X; /* zero wide */
			if (flat == 1)
				v->f.XYZ.X = (u16)(ox + (16 << 4)); /* the whole draw one column */
			if (flat == 2)
				v->f.XYZ.Y = (u16)(oy + (16 << 4)); /* or one row */
			v->f.XYZ.Z = rnd();
			v->f.U = (u16)rnd_n(1024 << 4);
			v->f.V = (u16)rnd_n(1024 << 4);
			v->f.ST.S = rnd_f(-0.25f, 1.25f);
			v->f.ST.T = rnd_f(-0.25f, 1.25f);
			v->w[2] = rnd(); /* RGBA: m[0] is S, T, RGBA, Q */
			v->f.RGBAQ.Q = (corner && i && rnd_n(4)) ? s->vtx[i - 1].f.RGBAQ.Q : rnd_f(0.125f, 4.0f);
			v->f.FOG = rnd();
		}
	}
}

static void check_affine_grid(side* c, side* ref)
{
	u32 i, x, y, edge, width, offset, mode;
	for (width = 640; width <= 720; width += 80)
	for (offset = 0; offset <= 16; offset += 16)
	for (mode = 0; mode < 3; mode++)
	{
		make_draw(ref, VCAP);
		memset(ref->vtx, 0, sizeof(union gs_vertex) * VCAP);
		ref->ctx->XYOFFSET.OFX = ref->ctx->XYOFFSET.OFY = 30000;
		ref->prim->TME = ref->prim->FST = 1;
		ref->r->hw.m_field_rows = false;
		ref->r->gs.m_vertex.tail = ref->r->gs.m_vertex.next = 560;
		ref->r->gs.m_index.tail = 560;
		for (y = 0; y < 14; y++) for (x = 0; x < 20; x++)
		for (edge = 0; edge < 2; edge++)
		{
			struct gs_vertex_fields* p;
			i = (y * 20 + x) * 2 + edge;
			p = &ref->vtx[i].f;
			p->XYZ.X = (u16)(30000 + ((x + edge) * 32 * 16 * width + 320) / 640);
			p->XYZ.Y = (u16)(30000 + ((y + edge) * 16 * 16 * 480 + 112) / 224);
			p->U = (u16)((x + edge) * 32 * 16 + offset);
			p->V = (u16)((y + edge) * 16 * 16 + offset);
			p->RGBAQ.A = 64;
			p->RGBAQ.Q = 1.0f;
			ref->idx[i] = (u16)i;
		}
		side_copy(c, ref);
		if (mode == 0)
		{
			gs_hw_snap_sprite_edges(c->r, true, true);
			compare("AffineGridPreserved", width + offset, c, ref);
		}
		else
		{
			c->r->hw.m_field_rows = ref->r->hw.m_field_rows = mode == 2;
			gs_hw_snap_sprite_edges(c->r, true, mode == 2);
			ref_snap_sprite_edges(ref->r, true);
			compare(mode == 2 ? "FieldRowsGridFallback" : "NonTargetGridFallback", width + offset, c, ref);
		}
	}
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 20000;
	side c, ref;
	u32 seed;
	bool centre;

	side_init(&c);
	side_init(&ref);
	check_affine_grid(&c, &ref);
	for (seed = 1; seed <= n; seed++)
	{
		const u32 pass = seed % 5;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		switch (pass)
		{
			case 0: /* lines or sprites to quads: the buffer takes twice */
				make_draw(&ref, VCAP / 2);
				side_copy(&c, &ref);
				gs_hw_lines_to_sprites(c.r);
				ref_lines_to_sprites(ref.r);
				compare("Lines2Sprites", seed, &c, &ref);
				break;
			case 1: /* line indices to quads: the buffer takes three times */
				make_draw(&ref, VCAP / 2);
				ref.r->gs.m_index.tail = rnd_n(ICAP / 3 - 8);
				side_copy(&c, &ref);
				gs_hw_expand_line_indices(c.r);
				ref_expand_line_indices(ref.r);
				compare("ExpandLineIndices", seed, &c, &ref);
				break;
			case 2:
				make_draw(&ref, VCAP);
				side_copy(&c, &ref);
				gs_hw_round_sprite_offset_linear(c.r);
				ref_round_sprite_offset_linear(ref.r);
				compare("RoundSpriteOffset<linear>", seed, &c, &ref);
				break;
			case 3:
				make_draw(&ref, VCAP);
				side_copy(&c, &ref);
				gs_hw_round_sprite_offset_nearest(c.r);
				ref_round_sprite_offset_nearest(ref.r);
				compare("RoundSpriteOffset<nearest>", seed, &c, &ref);
				break;
			default:
				centre = (rnd() & 1) != 0;
				make_draw(&ref, VCAP);
				side_copy(&c, &ref);
				gs_hw_snap_sprite_edges(c.r, centre, false);
				ref_snap_sprite_edges(ref.r, centre);
				compare("SnapSpriteEdges", seed, &c, &ref);
				break;
		}
	}
	side_free(&c);
	side_free(&ref);
	printf("%s: gshwvertex, %u draws, %ld checks, %ld differ\n", s_fails ? "FAIL" : "PASS", n, s_checks, s_fails);
	return s_fails != 0;
}
