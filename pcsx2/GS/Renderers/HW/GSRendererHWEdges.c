/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The antialiased edges (PRIM.AA1) of a hardware renderer's draw.
 *
 * With AA1 the GS draws, past each edge of a triangle, the pixels up to one
 * away from it, straight across (in x for a steep edge, in y for a flat
 * one): the colour, texture coordinates and Z of the edge there, blended by
 * how much of the pixel is covered, and no Z written. A line is two such
 * fringes, one on either side.
 *
 * Here a fringe is a strip of two triangles from the edge to a pixel past
 * it, its vertices the edge's, with an alpha of 128 on the edge and 0 past
 * it. That alpha is the coverage, so the strips are a draw like any other,
 * blended by its source alpha: every device draws them, with the shaders
 * and the states it has.
 *
 * They are drawn after the triangles, with Z not written. A draw without a
 * depth test, whose triangles hide each other by their order, is drawn with
 * its strips among them instead. An edge two triangles of a strip or a fan
 * have on either side is left out: they cover its fringe themselves. */

#include "common/Pcsx2Defs.h"
#include <stdlib.h>
#include <string.h>
#include <memalign.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "GSTCSurface.h"
#include "../../GSDrawQuery.h"
#include "../../GSPsm.h"

#define HWE_MAX_VERTICES 65536u
/* (six indices for each four vertices of a strip, three for a triangle's
 * three) */
#define HWE_MAX_INDICES (HWE_MAX_VERTICES / 4u * 6u)

/* What is changed for the strips, to be put back */
typedef struct hwe_saved
{
	union gs_vertex* vertex;
	u16* index;
	u32 head, tail, next, index_tail;
	GIFRegPRIM prim;
	GIFRegTEX0 tex0;
	GIFRegZBUF zbuf;
} hwe_saved;

typedef struct hwe_out
{
	gs_renderer_hw* r;
	union gs_vertex* vertex;
	u16* index;
	u32 vertices, indices;
	bool drawn;
} hwe_out;

bool gs_hw_edges_create(gs_renderer_hw* r)
{
	r->hw.m_edge_vertices = (union gs_vertex*)memalign_alloc(32, sizeof(union gs_vertex) * HWE_MAX_VERTICES);
	r->hw.m_edge_indices  = (u16*)malloc(sizeof(u16) * HWE_MAX_INDICES);
	if (r->hw.m_edge_vertices && r->hw.m_edge_indices)
		return true;
	gs_hw_edges_destroy(r);
	return false;
}

void gs_hw_edges_destroy(gs_renderer_hw* r)
{
	if (r->hw.m_edge_vertices)
		memalign_free(r->hw.m_edge_vertices);
	free(r->hw.m_edge_indices);
	r->hw.m_edge_vertices = NULL;
	r->hw.m_edge_indices  = NULL;
}

/* What has been put together, drawn */
static void hwe_flush(hwe_out* o)
{
	struct gs_state* const gs = &o->r->gs;
	if (!o->indices)
		return;
	gs->m_vertex.head = 0;
	gs->m_vertex.tail = o->vertices;
	gs->m_vertex.next = o->vertices;
	gs->m_index.tail  = o->indices;
	/* (a draw of its own: what it finds drawn before it, it blends with) */
	gs_state_n++;
	gs_state_vt_update(gs, o->vertex, o->index, (int)o->vertices, (int)o->indices, GS_TRIANGLE_CLASS);
	gs_hw_draw_one(o->r, NULL);
	o->vertices = 0;
	o->indices  = 0;
	o->drawn    = true;
}

static void hwe_room(hwe_out* o, u32 vertices)
{
	if (o->vertices + vertices > HWE_MAX_VERTICES)
		hwe_flush(o);
}

/* The strip past the edge from a to b, @step to where its coverage ends */
static void hwe_strip(hwe_out* o, const union gs_vertex* a, const union gs_vertex* b, int step_x, int step_y)
{
	const int ax = a->f.XYZ.X + step_x, ay = a->f.XYZ.Y + step_y;
	const int bx = b->f.XYZ.X + step_x, by = b->f.XYZ.Y + step_y;
	union gs_vertex* v;
	u16* i;
	u32 n;
	/* (off the end of the GS's coordinates: nothing is drawn there) */
	if ((ax | ay | bx | by) & ~0xffff)
		return;
	hwe_room(o, 4);
	n = o->vertices;
	v = o->vertex + n;
	i = o->index + o->indices;
	v[0] = *a;
	v[1] = *b;
	v[2] = *a;
	v[3] = *b;
	v[0].f.RGBAQ.A = v[1].f.RGBAQ.A = 128;
	v[2].f.RGBAQ.A = v[3].f.RGBAQ.A = 0;
	v[2].f.XYZ.X = (u16)ax;
	v[2].f.XYZ.Y = (u16)ay;
	v[3].f.XYZ.X = (u16)bx;
	v[3].f.XYZ.Y = (u16)by;
	i[0] = (u16)n;
	i[1] = (u16)(n + 1);
	i[2] = (u16)(n + 2);
	i[3] = (u16)(n + 1);
	i[4] = (u16)(n + 3);
	i[5] = (u16)(n + 2);
	o->vertices += 4;
	o->indices  += 6;
}

static int hwe_abs(int v) { return v < 0 ? -v : v; }

static bool hwe_same_place(const union gs_vertex* a, const union gs_vertex* b)
{
	return a->f.XYZ.X == b->f.XYZ.X && a->f.XYZ.Y == b->f.XYZ.Y && a->f.XYZ.Z == b->f.XYZ.Z;
}

/* Which side of the edge from a to b p is on: its sign */
static s64 hwe_side(const union gs_vertex* a, const union gs_vertex* b, const union gs_vertex* p)
{
	const s64 dx = (s64)b->f.XYZ.X - a->f.XYZ.X, dy = (s64)b->f.XYZ.Y - a->f.XYZ.Y;
	return dx * ((s64)p->f.XYZ.Y - a->f.XYZ.Y) - dy * ((s64)p->f.XYZ.X - a->f.XYZ.X);
}

/* Whether the triangle t has the edge from a to b too, and is on the other
 * side of it */
static bool hwe_covered(const union gs_vertex* vertex, const u16* t, const union gs_vertex* a, const union gs_vertex* b,
	s64 side)
{
	const union gs_vertex* p = NULL;
	unsigned found = 0, k;
	for (k = 0; k < 3; k++)
	{
		const union gs_vertex* const v = vertex + t[k];
		if (v == a || hwe_same_place(v, a))
			found |= 1;
		else if (v == b || hwe_same_place(v, b))
			found |= 2;
		else
			p = v;
	}
	if (found != 3 || !p)
		return false;
	return side > 0 ? hwe_side(a, b, p) < 0 : hwe_side(a, b, p) > 0;
}

/* The state the strips are drawn with. False: not a draw they can be of. */
static bool hwe_state(gs_renderer_hw* r, bool* white)
{
	struct gs_state* const gs     = &r->gs;
	gs_drawing_context* const ctx = gs->m_context;
	const bool textured           = gs->PRIM->TME != 0;
	*white = false;
	if (!gs->PRIM->ABE)
	{
		/* The alpha is the coverage whatever the texture has: the
		 * vertices'. (A highlight would add it to the colour.) */
		if (textured && ctx->TEX0.TFX != TFX_MODULATE && ctx->TEX0.TFX != TFX_DECAL)
			return false;
		ctx->TEX0.TCC = 0;
	}
	else
	{
		/* The coverage stands in for an alpha of 128 alone. With a
		 * texture's alpha it multiplies it, which is that at 128 */
		const struct gs_vt_alpha* const alpha = gs_hw_alpha_min_max(r);
		if (alpha->max < 128 || alpha->min > 128)
			return false;
		if (textured && ctx->TEX0.TFX == TFX_DECAL)
		{
			/* (the texture as it is: modulated by one) */
			if (ctx->TEX0.TCC)
				ctx->TEX0.TFX = TFX_MODULATE;
			*white = ctx->TEX0.TCC != 0;
		}
		else if (textured && ctx->TEX0.TFX != TFX_MODULATE)
			return false;
	}
	return true;
}

/* (its owner's, in an environment that is not const) */
static GIFRegPRIM* hwe_prim(gs_renderer_hw* r) { return (GIFRegPRIM*)(void*)r->gs.PRIM; }

static void hwe_save(gs_renderer_hw* r, hwe_saved* s)
{
	struct gs_state* const gs = &r->gs;
	s->vertex     = gs->m_vertex.buff;
	s->index      = gs->m_index.buff;
	s->head       = gs->m_vertex.head;
	s->tail       = gs->m_vertex.tail;
	s->next       = gs->m_vertex.next;
	s->index_tail = gs->m_index.tail;
	s->prim       = *gs->PRIM;
	s->tex0       = gs->m_context->TEX0;
	s->zbuf       = gs->m_context->ZBUF;
}

static void hwe_restore(gs_renderer_hw* r, const hwe_saved* s)
{
	struct gs_state* const gs = &r->gs;
	gs->m_vertex.buff   = s->vertex;
	gs->m_index.buff    = s->index;
	gs->m_vertex.head   = s->head;
	gs->m_vertex.tail   = s->tail;
	gs->m_vertex.next   = s->next;
	gs->m_index.tail    = s->index_tail;
	*hwe_prim(r)        = s->prim;
	gs->m_context->TEX0 = s->tex0;
	gs->m_context->ZBUF = s->zbuf;
}

/* The draw's own colour for a vertex: a flat triangle's is its last one's */
static void hwe_colour(union gs_vertex* v, const union gs_vertex* last, bool flat, bool white)
{
	if (white)
	{
		v->f.RGBAQ.R = v->f.RGBAQ.G = v->f.RGBAQ.B = 128;
		return;
	}
	if (!flat)
		return;
	v->f.RGBAQ.R = last->f.RGBAQ.R;
	v->f.RGBAQ.G = last->f.RGBAQ.G;
	v->f.RGBAQ.B = last->f.RGBAQ.B;
	v->f.RGBAQ.A = last->f.RGBAQ.A;
}

/* @width: a pixel of the target, in sixteenths of the GS's. @among: the
 * triangles too, each with its strips. */
static bool hwe_draw(gs_renderer_hw* r, int width, bool among)
{
	struct gs_state* const gs = &r->gs;
	const int ofx             = (int)gs->m_context->XYOFFSET.OFX, ofy = (int)gs->m_context->XYOFFSET.OFY;
	const bool line           = gs->m_vt.m_primclass == GS_LINE_CLASS;
	const u32 per             = line ? 2 : 3;
	const bool abe            = gs->PRIM->ABE != 0;
	const bool flat           = !gs->PRIM->IIP;
	hwe_saved s;
	hwe_out o;
	bool white;
	u32 t, k;

	hwe_save(r, &s);
	if (!hwe_state(r, &white))
	{
		hwe_restore(r, &s);
		return false;
	}
	hwe_prim(r)->PRIM           = GS_TRIANGLELIST;
	hwe_prim(r)->IIP            = 1;
	hwe_prim(r)->ABE            = 1;
	hwe_prim(r)->AA1            = 0;
	gs->m_context->ZBUF.ZMSK = 1;
	gs->m_vertex.buff        = r->hw.m_edge_vertices;
	gs->m_index.buff         = r->hw.m_edge_indices;
	o.r        = r;
	o.vertex   = r->hw.m_edge_vertices;
	o.index    = r->hw.m_edge_indices;
	o.vertices = o.indices = 0;
	o.drawn    = false;

	for (t = 0; t + per <= s.index_tail; t += per)
	{
		const u16* const i = s.index + t;
		union gs_vertex v[3];
		s64 area = 0;
		for (k = 0; k < per; k++)
		{
			v[k] = s.vertex[i[k]];
			hwe_colour(&v[k], &s.vertex[i[per - 1]], flat, white);
		}
		if (line)
		{
			const int dx = v[1].f.XYZ.X - v[0].f.XYZ.X, dy = v[1].f.XYZ.Y - v[0].f.XYZ.Y;
			const bool steep = hwe_abs(dx) < hwe_abs(dy);
			if (abe && (v[0].f.RGBAQ.A != 128 || v[1].f.RGBAQ.A != 128))
				continue;
			hwe_strip(&o, &v[0], &v[1], steep ? -width : 0, steep ? 0 : -width);
			hwe_strip(&o, &v[0], &v[1], steep ? width : 0, steep ? 0 : width);
			continue;
		}
		area = hwe_side(&v[0], &v[1], &v[2]);
		if (!area)
			continue;
		if (among)
		{
			hwe_room(&o, 15);
			for (k = 0; k < 3; k++)
			{
				union gs_vertex* const to = o.vertex + o.vertices;
				*to = v[k];
				if (!abe)
					to->f.RGBAQ.A = 128;
				o.index[o.indices++] = (u16)o.vertices++;
			}
		}
		for (k = 0; k < 3; k++)
		{
			const union gs_vertex* const a = &v[k];
			const union gs_vertex* const b = &v[k == 2 ? 0 : k + 1];
			const int dx = b->f.XYZ.X - a->f.XYZ.X, dy = b->f.XYZ.Y - a->f.XYZ.Y;
			const bool steep = hwe_abs(dx) < hwe_abs(dy);
			/* (which way is away from the triangle, x for a steep edge) */
			const int out = steep ? (((area > 0) == (dy > 0)) ? width : -width) : (((area > 0) == (dx > 0)) ? -width : width);
			if (abe && (a->f.RGBAQ.A != 128 || b->f.RGBAQ.A != 128))
				continue;
			/* A top or left edge right along a row or a column of pixels:
			 * the triangle has those, and the next are all the way past
			 * it. (Those along a bottom or right one are its fringe's.) */
			if (out < 0 && ((!dy && !((a->f.XYZ.Y - ofy) % width)) || (!dx && !((a->f.XYZ.X - ofx) % width))))
				continue;
			if ((t && hwe_covered(s.vertex, i - 3, a, b, area)) ||
				(t + 6 <= s.index_tail && hwe_covered(s.vertex, i + 3, a, b, area)))
				continue;
			hwe_strip(&o, a, b, steep ? out : 0, steep ? 0 : out);
		}
	}
	hwe_flush(&o);
	hwe_restore(r, &s);
	return o.drawn;
}

/* Whether the draw has edges to antialias. Nothing on the draws that are
 * not what they look like: shuffles, and those read a run at a time. */
static bool hwe_wanted(gs_renderer_hw* r)
{
	struct gs_state* const gs           = &r->gs;
	const gs_drawing_context* const ctx = gs->m_context;
	const u32 fmsk                      = gs_psm[ctx->FRAME.PSM].fmsk & 0x00ffffffu;
	return gs->PRIM->AA1 && r->hw.m_edge_vertices &&
	       (gs->m_vt.m_primclass == GS_TRIANGLE_CLASS || gs->m_vt.m_primclass == GS_LINE_CLASS) &&
	       !gs->m_af_seg_count && (ctx->FRAME.FBMSK & fmsk) != fmsk;
}

/* A pixel of a target of @scale, in sixteenths of the GS's */
static int hwe_width(float scale)
{
	const int width = (int)(16.0f / scale + 0.5f);
	return width > 0 ? width : 1;
}

static bool hwe_depth_tested(const gs_drawing_context* ctx)
{
	return ctx->TEST.ZTE && ctx->TEST.ZTST != ZTST_ALWAYS;
}

bool gs_hw_draw_with_edges(gs_renderer_hw* r)
{
	struct gs_state* const gs     = &r->gs;
	gs_drawing_context* const ctx = gs->m_context;
	gs_hw_edges_found found;
	bool tested;

	if (!hwe_wanted(r))
		return false;
	tested = hwe_depth_tested(ctx);

	/* A line is its two fringes. Upscaled, the device draws it as wide as a
	 * pixel of the GS already */
	if (gs->m_vt.m_primclass == GS_LINE_CLASS)
		return GSConfig.UpscaleMultiplier == 1.0f && hwe_draw(r, 16, false);

	/* Nothing sorts these but their order */
	if (!tested && gs->m_index.tail > 3)
	{
		if (!ctx->ZBUF.ZMSK && ctx->TEST.ZTE)
			return false;
		return hwe_draw(r, hwe_width(GSConfig.UpscaleMultiplier), true);
	}

	memset(&found, 0, sizeof(found));
	gs_hw_draw_one(r, &found);
	if (found.edges_drawable && !gs->m_channel_shuffle && r->hw.m_texture_shuffle_info.type == GS_HW_TS_NONE)
		hwe_draw(r, hwe_width(found.edges_scale), false);
	return true;
}
