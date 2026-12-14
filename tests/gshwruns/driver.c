/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWRuns.c against the C++ it replaces (reference.cpp): random
 * auto-flushed batches drawn as runs by the C and by the reference from
 * the same state. Every draw handed the device is compared, its config
 * byte for byte with its pointers made positions (which vertices, which
 * indices and what they say, which draw list and what it says, which
 * texture); so is every copy refresh and render target made and recycled,
 * in order, and what the draw is left with: its config, the saved one,
 * the copy, the run groups and the rebased indices. The device scribbles
 * over each config it is handed, as a backend may. CanDrawRuns is held to
 * the C++ on random contexts too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/Common/GSDeviceBase.h"

bool ref_can_draw_runs(gs_renderer_hw* r);
void ref_render_runs(gs_renderer_hw* r);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hwr_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwr_log;
/* (GSDrawQuery.c's textured alpha range, linked with it, not reached) */
void gs_clut_alpha_minmax(gs_clut* c, int* amin, int* amax)
{
	(void)c;
	*amin = 0;
	*amax = 255;
}

#define VCAP 256
#define ICAP 768
#define GCAP 256
#define TEX_BYTES 512

static u32 s_calls;
static void hwr_hash(u32 v)
{
	s_calls = (s_calls ^ v) * 16777619u;
}
static u32 hwr_fbits(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	return u;
}

typedef struct side
{
	gs_renderer_hw* r;
	union gs_vertex* vtx;
	u16* idx;
	u16* runs_index;
	u32* groups;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	gs_texture* tex[4]; /* the target, the copy's source and destination, a new copy */
} side;
static side s_side[2];
static int s_cur;
static u32 s_left_out, s_ref_copies, s_narrowed; /* copies the C leaves out, of the reference's */

/* A pointer of either side as a position: which buffer, at what */
static u32 hwr_where(const void* p)
{
	int k, i;
	if (!p)
		return 0;
	for (k = 0; k < 2; k++)
	{
		const side* s = &s_side[k];
		const char* c = (const char*)p;
		if (c >= (const char*)s->vtx && c < (const char*)(s->vtx + VCAP))
			return 0x10000u + (u32)(c - (const char*)s->vtx);
		if (c >= (const char*)s->idx && c < (const char*)(s->idx + ICAP))
			return 0x20000u + (u32)(c - (const char*)s->idx);
		if (c >= (const char*)s->runs_index && c < (const char*)(s->runs_index + ICAP))
			return 0x30000u + (u32)(c - (const char*)s->runs_index);
		if (c >= (const char*)s->groups && c < (const char*)(s->groups + GCAP))
			return 0x40000u + (u32)(c - (const char*)s->groups);
		for (i = 0; i < 4; i++)
			if (p == (const void*)s->tex[i])
				return 0x50000u + (u32)i;
	}
	return 0xffffffffu;
}

/* Side 0's pointer as side 1's: the same position in side 1's buffer */
static void* hwr_other(const void* p)
{
	const u32 w = hwr_where(p);
	const side* t = &s_side[1];
	if (!p)
		return NULL;
	switch (w >> 16)
	{
		case 1: return (char*)t->vtx + (w & 0xffffu);
		case 2: return (char*)t->idx + (w & 0xffffu);
		case 3: return (char*)t->runs_index + (w & 0xffffu);
		case 4: return (char*)t->groups + (w & 0xffffu);
		case 5: return t->tex[w & 0xffffu];
	}
	return (void*)p;
}

/* A config with its pointers as positions: what of it two sides compare */
static void hwr_normalise(gs_hw_draw_config* out, const gs_hw_draw_config* c)
{
	memcpy(out, c, sizeof(*out));
	out->rt       = (gs_texture*)(size_t)hwr_where(c->rt);
	out->ds       = (gs_texture*)(size_t)hwr_where(c->ds);
	out->tex      = (gs_texture*)(size_t)hwr_where(c->tex);
	out->pal      = (gs_texture*)(size_t)hwr_where(c->pal);
	out->verts    = (const union gs_vertex*)(size_t)hwr_where(c->verts);
	out->indices  = (const u16*)(size_t)hwr_where(c->indices);
	out->drawlist = (const u32*)(size_t)hwr_where(c->drawlist);
}

static void hwr_hash_bytes(const void* p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		hwr_hash(((const u8*)p)[i]);
}

/* What each side asked of the device, in order: draws, copies and the
 * rest, each with a hash of its arguments; a copy's texels, and a draw's
 * pixels (the vertices its indices use, a pixel out) */
#define EVCAP 1024
typedef struct hwr_event
{
	u32 kind; /* 0 draw, 1 copy, 2 other */
	u32 hash;
	gs_recti rect;
	gs_recti read; /* a draw's texels read from the whole copy (whole: all) */
	u32 reads_copy, first_copy; /* a draw reading it; the copy made it */
} hwr_event;
static hwr_event s_ev[2][EVCAP];
static u32 s_nev[2];
static int s_made[2]; /* the whole copy made, this batch */
static void hwr_event_add(u32 kind, u32 hash, const gs_recti* rc)
{
	hwr_event* e;
	if (s_nev[s_cur] >= EVCAP)
		return;
	e = &s_ev[s_cur][s_nev[s_cur]++];
	memset(e, 0, sizeof(*e));
	e->kind = kind;
	e->hash = hash;
	if (rc)
		e->rect = *rc;
	else
		memset(&e->rect, 0, sizeof(e->rect));
}

/* The device */
static u64 s_dev_rng;
static int s_rt_fail;
static gs_device s_dev;
static struct gs_device_ops s_ops;
gs_device* g_gs_device_c = &s_dev;

static void hwr_render_hw(gs_device* dev, struct GSHWDrawConfig* config)
{
	gs_hw_draw_config* c = (gs_hw_draw_config*)config;
	gs_hw_draw_config n;
	gs_recti wr;
	u32 i, saved = s_calls;
	(void)dev;
	/* the pixels it can write: its vertices as its indices use them */
	{
		const gs_drawing_context* ctx = s_side[s_cur].ctx;
		const float ofx = (float)ctx->XYOFFSET.OFX, ofy = (float)ctx->XYOFFSET.OFY;
		const bool expand = c->vs.expand != GS_HW_VS_EXPAND_NONE;
		const u32 nv = expand ? c->nverts : c->nindices;
		float xmin = 1e30f, ymin = 1e30f, xmax = -1e30f, ymax = -1e30f;
		for (i = 0; i < nv; i++)
		{
			const union gs_vertex* v = &c->verts[expand ? i : c->indices[i]];
			const float x = ((float)v->f.XYZ.X - ofx) / 16.0f, y = ((float)v->f.XYZ.Y - ofy) / 16.0f;
			if (x < xmin) xmin = x;
			if (x > xmax) xmax = x;
			if (y < ymin) ymin = y;
			if (y > ymax) ymax = y;
		}
		wr.x = (int)floor(xmin) - 1;
		wr.y = (int)floor(ymin) - 1;
		wr.z = (int)ceil(xmax) + 1;
		wr.w = (int)ceil(ymax) + 1;
	}
	s_calls = 0;
	hwr_hash(101u);
	hwr_normalise(&n, c);
	hwr_hash_bytes(&n, sizeof(n));
	/* what the pointers lead to: the indices, the vertices, the list */
	if (c->indices)
		for (i = 0; i < c->nindices; i++)
			hwr_hash(c->indices[i]);
	if (c->verts)
		for (i = 0; i < c->nverts && i < 4; i++)
			hwr_hash_bytes(&c->verts[i], sizeof(c->verts[i]));
	if (c->drawlist)
		for (i = 0; i < c->drawlist_count; i++)
			hwr_hash(c->drawlist[i]);
	/* a backend's writes: some bytes of the shader key */
	for (i = 0; i < 3; i++)
	{
		u32 off;
		s_dev_rng ^= s_dev_rng << 13;
		s_dev_rng ^= s_dev_rng >> 7;
		s_dev_rng ^= s_dev_rng << 17;
		off = (u32)(s_dev_rng >> 24) % (u32)sizeof(c->ps);
		((u8*)&c->ps)[off] ^= (u8)(s_dev_rng >> 8);
	}
	hwr_event_add(0, s_calls, &wr);
	/* what it reads of a whole copy: its texels as its indices use them,
	 * a texel out, in the target; all of it if any is outside the texture */
	if (c->tex == s_side[s_cur].tex[3])
	{
		hwr_event* e = &s_ev[s_cur][s_nev[s_cur] - 1];
		const gs_hw_cached_ctx* cc = &s_side[s_cur].r->hw.m_cached_ctx;
		const float tw = (float)(1 << cc->TEX0.TW), th = (float)(1 << cc->TEX0.TH);
		const bool expand = c->vs.expand != GS_HW_VS_EXPAND_NONE;
		const u32 nv = expand ? c->nverts : c->nindices;
		float umin = 1e30f, vmin = 1e30f, umax = -1e30f, vmax = -1e30f;
		bool all = false;
		for (i = 0; i < nv && !all; i++)
		{
			const union gs_vertex* v = &c->verts[expand ? i : c->indices[i]];
			float u, t;
			if (s_side[s_cur].prim->FST)
			{
				u = (float)v->f.U / 16.0f;
				t = (float)v->f.V / 16.0f;
			}
			else if (v->f.RGBAQ.Q == 0.0f)
			{
				all = true;
				break;
			}
			else
			{
				u = v->f.ST.S / v->f.RGBAQ.Q * tw;
				t = v->f.ST.T / v->f.RGBAQ.Q * th;
			}
			if (!(u >= 0.0f && t >= 0.0f && u <= tw && t <= th))
				all = true;
			if (u < umin) umin = u;
			if (u > umax) umax = u;
			if (t < vmin) vmin = t;
			if (t > vmax) vmax = t;
		}
		e->reads_copy = nv != 0; /* (no vertices: nothing read) */
		if (nv == 0)
			memset(&e->read, 0, sizeof(e->read));
		else if (all)
		{
			e->read.x = e->read.y = -0x40000000;
			e->read.z = e->read.w = 0x40000000;
		}
		else
		{
			e->read.x = (int)floor(umin) - 1;
			e->read.y = (int)floor(vmin) - 1;
			e->read.z = (int)ceil(umax) + 1;
			e->read.w = (int)ceil(vmax) + 1;
		}
	}
	s_calls = saved;
}
static void hwr_stretch_rect(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex, const gs_rectf* dRect,
	int shader, bool linear)
{
	u32 saved = s_calls;
	gs_recti rd;
	(void)dev;
	/* the texels it copies, back from the rect's fractions of the source */
	{
		/* (a whole copy's source is the target, of the target's size) */
		const gs_point sz = (dTex == s_side[s_cur].tex[3]) ? s_side[s_cur].r->hw.m_runs_rt_size
			: s_side[s_cur].r->hw.m_runs_copy.src_size;
		rd.x = (int)floor(sRect->x * (float)sz.x + 0.5f);
		rd.y = (int)floor(sRect->y * (float)sz.y + 0.5f);
		rd.z = (int)floor(sRect->z * (float)sz.x + 0.5f);
		rd.w = (int)floor(sRect->w * (float)sz.y + 0.5f);
	}
	(void)sTex;
	s_calls = 0;
	hwr_hash(103u);
	hwr_hash(hwr_where(sTex));
	hwr_hash(hwr_fbits(sRect->x));
	hwr_hash(hwr_fbits(sRect->y));
	hwr_hash(hwr_fbits(sRect->z));
	hwr_hash(hwr_fbits(sRect->w));
	hwr_hash(hwr_where(dTex));
	hwr_hash(hwr_fbits(dRect->x));
	hwr_hash(hwr_fbits(dRect->y));
	hwr_hash(hwr_fbits(dRect->z));
	hwr_hash(hwr_fbits(dRect->w));
	hwr_hash((u32)shader);
	hwr_hash(linear ? 107u : 109u);
	hwr_event_add(1, s_calls, &rd);
	/* (the copy made, not the refreshes into it after) */
	s_ev[s_cur][s_nev[s_cur] - 1].first_copy = dTex == s_side[s_cur].tex[3] && !s_made[s_cur];
	if (dTex == s_side[s_cur].tex[3])
		s_made[s_cur] = 1;
	s_calls = saved;
}
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	(void)dev;
	hwr_hash(113u);
	hwr_hash((u32)w);
	hwr_hash((u32)h);
	hwr_hash(format);
	hwr_hash(clear ? 127u : 131u);
	if (s_rt_fail)
		return NULL;
	return s_side[s_cur].tex[3];
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	(void)dev;
	hwr_hash(137u);
	hwr_hash(hwr_where(t));
}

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
static void rnd_bytes(void* p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		((u8*)p)[i] = (u8)rnd();
}

static void side_init(side* s)
{
	int i;
	s->r          = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	s->vtx        = (union gs_vertex*)memalign_alloc(64, sizeof(union gs_vertex) * VCAP);
	s->idx        = (u16*)memalign_alloc(64, sizeof(u16) * ICAP);
	s->runs_index = (u16*)memalign_alloc(64, sizeof(u16) * ICAP);
	s->groups     = (u32*)memalign_alloc(64, sizeof(u32) * GCAP);
	s->ctx        = (gs_drawing_context*)memalign_alloc(64, sizeof(gs_drawing_context));
	s->prim       = (GIFRegPRIM*)memalign_alloc(64, sizeof(GIFRegPRIM));
	for (i = 0; i < 4; i++)
		s->tex[i] = (gs_texture*)memalign_alloc(64, TEX_BYTES);
}
static void side_free(side* s)
{
	int i;
	for (i = 0; i < 4; i++)
		memalign_free(s->tex[i]);
	memalign_free(s->prim);
	memalign_free(s->ctx);
	memalign_free(s->groups);
	memalign_free(s->runs_index);
	memalign_free(s->idx);
	memalign_free(s->vtx);
	memalign_free(s->r);
}

/* Side s's pointers into its own buffers, the state copied from side 0 */
static void side_point(int k)
{
	side* s = &s_side[k];
	gs_hw_state* h = &s->r->hw;
	s->r->gs.m_vertex.buff = s->vtx;
	s->r->gs.m_index.buff  = s->idx;
	s->r->gs.m_context     = s->ctx;
	s->r->gs.PRIM          = s->prim;
	h->m_runs_index        = s->runs_index;
	h->m_runs_groups       = s->groups;
	h->m_conf.verts        = s->vtx;
	h->m_conf.indices      = s->idx;
	h->m_conf.rt           = s->tex[0];
	h->m_runs_copy.src     = (GS_TC_TEX*)s->tex[1];
	h->m_runs_copy.dst     = (GS_TC_TEX*)s->tex[2];
}
static void copy_side(void)
{
	side* a = &s_side[0];
	side* b = &s_side[1];
	int i;
	memcpy((void*)b->r, (const void*)a->r, sizeof(gs_renderer_hw));
	memcpy((void*)b->vtx, (const void*)a->vtx, sizeof(union gs_vertex) * VCAP);
	memcpy(b->idx, a->idx, sizeof(u16) * ICAP);
	memcpy(b->runs_index, a->runs_index, sizeof(u16) * ICAP);
	memcpy(b->groups, a->groups, sizeof(u32) * GCAP);
	memcpy((void*)b->ctx, (const void*)a->ctx, sizeof(gs_drawing_context));
	memcpy(b->prim, a->prim, sizeof(GIFRegPRIM));
	for (i = 0; i < 4; i++)
		memcpy(b->tex[i], a->tex[i], TEX_BYTES);
	/* the state's own pointers to side 1's buffers; the config's and the
	 * copy's to side 1's equivalents of what side 0's point at */
	b->r->gs.m_vertex.buff = b->vtx;
	b->r->gs.m_index.buff  = b->idx;
	b->r->gs.m_context     = b->ctx;
	b->r->gs.PRIM          = b->prim;
	b->r->hw.m_runs_index  = b->runs_index;
	b->r->hw.m_runs_groups = b->groups;
	{
		gs_hw_draw_config* c = &b->r->hw.m_conf;
		gs_hw_runs_copy* cp  = &b->r->hw.m_runs_copy;
		c->rt       = (gs_texture*)hwr_other(c->rt);
		c->ds       = (gs_texture*)hwr_other(c->ds);
		c->tex      = (gs_texture*)hwr_other(c->tex);
		c->pal      = (gs_texture*)hwr_other(c->pal);
		c->verts    = (const union gs_vertex*)hwr_other(c->verts);
		c->indices  = (const u16*)hwr_other(c->indices);
		c->drawlist = (const u32*)hwr_other(c->drawlist);
		cp->src     = (GS_TC_TEX*)hwr_other(cp->src);
		cp->dst     = (GS_TC_TEX*)hwr_other(cp->dst);
	}
}

/* A batch: primitives of a fixed size (or shader-expanded), its segment
 * starts, vertices whose texels fall inside the texture or not */
static void make_batch(void)
{
	side* s = &s_side[0];
	struct gs_state* g = &s->r->gs;
	gs_hw_state* h = &s->r->hw;
	gs_hw_draw_config* c = &h->m_conf;
	u32 i, ipp, prims, nv, expand;
	static const u32 ipps[] = { 1, 2, 3, 6 };

	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	rnd_bytes((void*)s->ctx, sizeof(gs_drawing_context));
	rnd_bytes(c, sizeof(*c));
	c->ds = c->pal = c->tex = NULL;
	c->drawlist = (rnd_n(4) == 0) ? (const u32*)s->groups : NULL;
	c->drawlist_count = rnd_n(8);
	s->prim->U64 = rnd64();
	h->m_cached_ctx.TEX0.U64 = rnd64();
	h->m_cached_ctx.TEX0.TW  = rnd_n(11);
	h->m_cached_ctx.TEX0.TH  = rnd_n(11);

	expand = rnd_n(4) == 0 ? (rnd() & 1 ? GS_HW_VS_EXPAND_POINT : GS_HW_VS_EXPAND_SPRITE) : GS_HW_VS_EXPAND_NONE;
	c->vs.expand = expand;
	ipp   = ipps[rnd_n(4)];
	prims = 1 + rnd_n(60);
	if (prims * ipp > ICAP)
		prims = ICAP / ipp;
	c->indices_per_prim = (rnd_n(16) == 0) ? 0 : ipp;
	c->nindices = prims * ipp - ((rnd_n(12) == 0) ? 1 : 0);
	nv = expand ? prims * ((expand == GS_HW_VS_EXPAND_POINT) ? 1u : 2u) : 2 + rnd_n(VCAP - 2);
	if (nv > VCAP)
		nv = VCAP;
	c->nverts = nv - ((expand && rnd_n(10) == 0) ? 1 : 0);
	for (i = 0; i < ICAP; i++)
		s->idx[i] = (u16)((rnd() & 1) ? (i / 2) % nv : rnd_n(nv));
	if (rnd() & 1)
	{
		/* indices from 0 for the first primitives, as often */
		for (i = 0; i < ipp; i++)
			s->idx[i] = (u16)i % nv;
	}
	for (i = 0; i < VCAP; i++)
	{
		union gs_vertex* v = &s->vtx[i];
		rnd_bytes(v, sizeof(*v));
		v->f.XYZ.X = (u16)rnd_n(1 << 14);
		v->f.XYZ.Y = (u16)rnd_n(1 << 14);
		v->f.U     = (u16)rnd_n(1 << 14);
		v->f.V     = (u16)rnd_n(1 << 14);
		v->f.ST.S  = (float)rnd_n(2000) / 1000.0f - 0.25f;
		v->f.ST.T  = (float)rnd_n(2000) / 1000.0f - 0.25f;
		v->f.RGBAQ.Q = (rnd_n(16) == 0) ? 0.0f : (float)(1 + rnd_n(4));
	}
	s->ctx->XYOFFSET.OFX = rnd_n(1 << 13);
	s->ctx->XYOFFSET.OFY = rnd_n(1 << 13);

	/* the runs' state */
	h->m_runs_direct     = (rnd() & 1) != 0;
	h->m_runs_prims      = (rnd() & 3) ? prims : prims + 1;
	h->m_runs_n_gs       = 2 + rnd_n(2);
	h->m_runs_index_cap  = (rnd() & 3) ? ICAP : rnd_n(ICAP);
	h->m_runs_groups_cap = (rnd() & 7) ? GCAP : rnd_n(prims + 1);
	h->m_runs_rt_size.x  = 64 * (1 + (int)rnd_n(10));
	h->m_runs_rt_size.y  = 32 * (1 + (int)rnd_n(16));
	h->m_runs_rt_scale   = (rnd() & 1) ? 1.0f : 2.0f;
	g->m_af_seg_count    = rnd_n(12);
	for (i = 0; i < g->m_af_seg_count; i++)
		g->m_af_seg_start[i] = (i ? g->m_af_seg_start[i - 1] : 0) + rnd_n(prims * h->m_runs_n_gs / 3 + 2);
	/* the draw read in place where it can be */
	c->colclip_mode = (rnd_n(6) == 0) ? GS_HW_COLCLIP_RESOLVE_ONLY : GS_HW_COLCLIP_NO_MODIFY;
	c->alpha_second_pass.enable = rnd_n(6) == 0;
	c->destination_alpha = (rnd_n(6) == 0) ? GS_HW_DATE_PRIMID : GS_HW_DATE_OFF;
	c->require_full_barrier = rnd_n(4) == 0;
	c->sampler.biln = rnd() & 1;
	if (rnd() & 1)
	{
		/* primitives far apart, so some group */
		for (i = 0; i < VCAP; i++)
		{
			s->vtx[i].f.XYZ.X = (u16)(s->ctx->XYOFFSET.OFX + 16 * (int)(64 * (i % 8)) + 16 * (int)rnd_n(8));
			s->vtx[i].f.XYZ.Y = (u16)(s->ctx->XYOFFSET.OFY + 16 * (int)(32 * (i / 8 % 8)));
			s->vtx[i].f.U     = (u16)(16 * (512 + 8 * (i % 8)));
			s->vtx[i].f.V     = (u16)(16 * (8 * (i / 8 % 4)));
		}
	}

	/* a draw reading a bounded part of its texture: texels inside it, a
	 * plain clamp or repeat mostly, Q mostly not 0 */
	if ((rnd() & 3) == 0)
	{
		const u32 tsz = 6 + rnd_n(3);
		h->m_cached_ctx.TEX0.TW = tsz;
		h->m_cached_ctx.TEX0.TH = tsz;
		h->m_cached_ctx.CLAMP.U64 = 0;
		h->m_cached_ctx.CLAMP.WMS = (rnd_n(8) == 0) ? 2 + rnd_n(2) : rnd_n(2);
		h->m_cached_ctx.CLAMP.WMT = (rnd_n(8) == 0) ? 2 + rnd_n(2) : rnd_n(2);
		c->ps.wms = (rnd_n(8) == 0) ? 2 + rnd_n(2) : rnd_n(2);
		c->ps.wmt = (rnd_n(8) == 0) ? 2 + rnd_n(2) : rnd_n(2);
		c->ps.region_rect = rnd_n(8) == 0;
		s->prim->FST = (rnd() & 3) != 0;
		for (i = 0; i < VCAP; i++)
		{
			union gs_vertex* v = &s->vtx[i];
			const u32 lim = (1u << tsz) - 2;
			/* within the texture a texel or more from its edges, or at them */
			v->f.U = (u16)(16 * (1 + rnd_n(lim)) + rnd_n(16));
			v->f.V = (u16)(16 * (1 + rnd_n(lim)) + rnd_n(16));
			if (rnd_n(16) == 0)
				v->f.U = (u16)(rnd_n(2) ? 0 : 16u << tsz);
			v->f.ST.S = (float)(1 + rnd_n(lim)) / (float)(1u << tsz);
			v->f.ST.T = (float)(1 + rnd_n(lim)) / (float)(1u << tsz);
			v->f.RGBAQ.Q = (rnd_n(32) == 0) ? 0.0f : 1.0f;
		}
		h->m_runs_rt_size.x = 64 * (2 + (int)rnd_n(8));
		h->m_runs_rt_size.y = 32 * (4 + (int)rnd_n(12));
		h->m_runs_direct    = (rnd() & 3) != 0;
	}

	/* the copy, as the draw's setup made it */
	{
		gs_recti* range  = (gs_recti*)&h->m_runs_copy.range;
		gs_recti* offset = (gs_recti*)&h->m_runs_copy.offset;
		range->x = (int)rnd_n(64);
		range->y = (int)rnd_n(64);
		range->z = range->x + (int)rnd_n(1024);
		range->w = range->y + (int)rnd_n(1024);
		offset->x = (int)rnd_n(64);
		offset->y = (int)rnd_n(64);
		offset->z = offset->w = 0;
		h->m_runs_copy.src_size.x = 1 + (int)rnd_n(1024);
		h->m_runs_copy.src_size.y = 1 + (int)rnd_n(1024);
		h->m_runs_copy.scale = (rnd() & 1) ? 1.0f : 3.0f;
	}
	for (i = 0; i < 4; i++)
	{
		memset(s_side[0].tex[i], 0, TEX_BYTES);
		s_side[0].tex[i]->m_size.x = 64 * (1 + (int)rnd_n(10));
		s_side[0].tex[i]->m_size.y = 32 * (1 + (int)rnd_n(16));
		s_side[0].tex[i]->m_format = (u8)(1 + rnd_n(3));
	}
	memset(s->runs_index, 0, sizeof(u16) * ICAP);
	memset(s->groups, 0, sizeof(u32) * GCAP);
	side_point(0);
	if (rnd_n(8) == 0)
		c->rt = NULL;
	s_rt_fail = rnd_n(8) == 0;
}

/* A context for CanDrawRuns: the frame read as its texture, mostly */
static void make_can_draw(void)
{
	side* s = &s_side[0];
	struct gs_state* g = &s->r->gs;
	gs_drawing_context* ctx = s->ctx;
	const u32 vm = 4u << 20;
	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	rnd_bytes((void*)ctx, sizeof(*ctx));
	GS_STATE_LM(g)->m_vm_bytes = vm;
	s->prim->U64 = rnd64();
	s->prim->TME = (rnd() & 7) != 0;
	g->m_vt.m_primclass = (GS_PRIM_CLASS)rnd_n(4);
	if (rnd() & 1)
		g->m_vt.m_primclass = (rnd() & 1) ? GS_SPRITE_CLASS : GS_TRIANGLE_CLASS;
	ctx->FRAME.PSM = (rnd() & 3) ? ((rnd() & 1) ? PSMCT32 : PSMCT24) : rnd_n(64);
	ctx->FRAME.FBMSK = (rnd() & 3) ? 0 : rnd();
	if (rnd() & 3)
	{
		ctx->TEX0.TBP0 = gs_frame_block_for_memory(&ctx->FRAME, vm);
		ctx->TEX0.PSM  = ctx->FRAME.PSM;
		ctx->TEX0.TBW  = (rnd() & 3) ? ctx->FRAME.FBW : ctx->FRAME.FBW + 1; /* or a width of its own */
	}
	ctx->ZBUF.ZMSK = rnd() & 1;
	if (rnd() & 1)
		ctx->ZBUF.ZBP = ctx->TEX0.TBP0 >> 5;
	s->r->hw.m_oi  = (rnd_n(8) == 0) ? (gs_hw_before_draw_fn)(size_t)8 : NULL;
	s->r->hw.m_gsc = (rnd_n(8) == 0) ? (gs_hw_skip_fn)(size_t)8 : NULL;
	GSConfig.UserHacks_CPUSpriteRenderBW = (u8)((rnd_n(8) == 0) ? 1 : 0);
	g->m_index.tail = rnd_n(3000);
	side_point(0);
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	u32 seed, i, fails = 0, can = 0, draws = 0, inplace = 0, copies = 0;

	gs_psm_init();
	gs_util_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_dev.m_ops      = &s_ops;
	s_ops.render_hw  = hwr_render_hw;
	s_ops.stretch_rect = hwr_stretch_rect;
	side_init(&s_side[0]);
	side_init(&s_side[1]);

	for (seed = 1; seed <= n; seed++)
	{
		u32 ca, cb;
		int bad = 0;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		if (seed % 5 == 0)
		{
			bool a, b;
			make_can_draw();
			copy_side();
			s_cur = 0;
			a = gs_hw_can_draw_runs(s_side[0].r);
			s_cur = 1;
			b = ref_can_draw_runs(s_side[1].r);
			can += a;
			bad = a != b || s_side[0].r->hw.m_runs_n_gs != s_side[1].r->hw.m_runs_n_gs
				|| s_side[0].r->hw.m_runs_prims != s_side[1].r->hw.m_runs_prims;
		}
		else
		{
			gs_hw_draw_config na, nb;
			make_batch();
			copy_side();
			s_dev_rng = 0x5151ull ^ seed;
			s_cur     = 0;
			s_calls   = 0;
			s_nev[0]  = s_nev[1] = 0;
			s_made[0] = s_made[1] = 0;
			gs_hw_render_runs(s_side[0].r);
			ca = s_calls;
			s_dev_rng = 0x5151ull ^ seed;
			s_cur     = 1;
			s_calls   = 0;
			ref_render_runs(s_side[1].r);
			cb = s_calls;
			draws++;
			inplace += s_side[0].r->hw.m_conf.drawlist == (const u32*)s_side[0].groups;
			copies  += s_side[0].r->hw.m_conf.tex == s_side[0].tex[3];

			hwr_normalise(&na, &s_side[0].r->hw.m_conf);
			hwr_normalise(&nb, &s_side[1].r->hw.m_conf);
			bad |= memcmp(&na, &nb, sizeof(na)) != 0;
			hwr_normalise(&na, &s_side[0].r->hw.m_runs_conf);
			hwr_normalise(&nb, &s_side[1].r->hw.m_runs_conf);
			bad |= (memcmp(&na, &nb, sizeof(na)) != 0) << 1;
			bad |= (ca != cb) << 2;
			{
				/* The C's events: the reference's but for copies left out,
				 * each after a draw and of texels no draw before it wrote,
				 * and for the whole copy, which may be less than the
				 * reference's: inside it, and holding every texel a draw
				 * reads of it (where a draw reads past the texture, all) */
				u32 i = 0, j = 0, d;
				gs_recti wu, first;
				bool any = false, have_first = false;
				memset(&wu, 0, sizeof(wu));
				memset(&first, 0, sizeof(first));
				for (d = 0; d < s_nev[0]; d++)
					if (s_ev[0][d].kind == 1 && s_ev[0][d].first_copy)
					{
						first = s_ev[0][d].rect;
						have_first = true;
					}
				while (i < s_nev[1])
				{
					const hwr_event* e = &s_ev[1][i];
					if (e->kind == 1 && e->first_copy)
					{
						/* the C's whole copy, if it made one, of no more */
						if (j < s_nev[0] && s_ev[0][j].kind == 1 && s_ev[0][j].first_copy)
						{
							const gs_recti* c0 = &s_ev[0][j].rect;
							if (c0->x < e->rect.x || c0->y < e->rect.y || c0->z > e->rect.z || c0->w > e->rect.w)
								bad |= 1 << 7;
							j++;
							s_narrowed += memcmp(c0, &e->rect, sizeof(*c0)) != 0;
						}
						i++;
						continue;
					}
					if (j < s_nev[0] && s_ev[0][j].kind == e->kind && s_ev[0][j].hash == e->hash)
					{
						/* a draw reading the whole copy reads only what it has */
						if (e->kind == 0 && s_ev[0][j].reads_copy)
						{
							gs_recti rd = s_ev[0][j].read;
							const gs_point sz = s_side[0].r->hw.m_runs_rt_size;
							rd.x = rd.x < 0 ? 0 : rd.x;
							rd.y = rd.y < 0 ? 0 : rd.y;
							rd.z = rd.z > sz.x ? sz.x : rd.z;
							rd.w = rd.w > sz.y ? sz.y : rd.w;
							if (rd.x < rd.z && rd.y < rd.w
								&& (!have_first || rd.x < first.x || rd.y < first.y || rd.z > first.z || rd.w > first.w))
								bad |= 1 << 7;
						}
						j++;
					}
					else if (e->kind == 1 && any
						&& !(e->rect.x < wu.z && wu.x < e->rect.z && e->rect.y < wu.w && wu.y < e->rect.w))
						s_left_out++;
					else
					{
						bad |= 1 << 6;
						break;
					}
					if (e->kind == 0)
					{
						if (!any)
							wu = e->rect;
						else
						{
							if (e->rect.x < wu.x) wu.x = e->rect.x;
							if (e->rect.y < wu.y) wu.y = e->rect.y;
							if (e->rect.z > wu.z) wu.z = e->rect.z;
							if (e->rect.w > wu.w) wu.w = e->rect.w;
						}
						any = true;
					}
					i++;
				}
				bad |= (j != s_nev[0]) << 6;
				for (d = 0; d < s_nev[1]; d++)
					s_ref_copies += s_ev[1][d].kind == 1;
			}
			{
				const gs_hw_runs_copy* x = &s_side[0].r->hw.m_runs_copy;
				const gs_hw_runs_copy* y = &s_side[1].r->hw.m_runs_copy;
				bad |= (hwr_where(x->src) != hwr_where(y->src) || hwr_where(x->dst) != hwr_where(y->dst)
					|| memcmp(&x->range, &y->range, sizeof(x->range)) || memcmp(&x->offset, &y->offset, sizeof(x->offset))
					|| memcmp(&x->src_size, &y->src_size, sizeof(x->src_size)) || x->scale != y->scale) << 3;
			}
			bad |= (memcmp(s_side[0].groups, s_side[1].groups, sizeof(u32) * GCAP) != 0) << 4;
			bad |= (memcmp(s_side[0].runs_index, s_side[1].runs_index, sizeof(u16) * ICAP) != 0) << 5;
		}
		if (bad && fails++ < 12)
			printf("FAIL seed %u: differs in %02x\n", seed, (unsigned)bad);
	}
	side_free(&s_side[0]);
	side_free(&s_side[1]);
	printf("%s: gshwruns, %u batches (%u in place, %u from a whole copy, %u of it narrowed; %u of %u copies left out), "
		"%u contexts (%u drawable), %u differ\n",
		fails ? "FAIL" : "PASS", draws, inplace, copies, s_narrowed, s_left_out, s_ref_copies, n - draws, can, fails);
	return fails != 0;
}
