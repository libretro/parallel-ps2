/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWCPU.c and GSRendererHWMultiISA.c against the C++ they
 * replace (reference.cpp): random draws through SwPrimRender, the sprite
 * test and SwSpriteRender, each run on the C and on the reference from
 * the same state, and compared after - what each returns, the renderer,
 * the textures, the software vertices, the draw handed to the rasterizer
 * (its scanline selector and every constant), local memory, and every call
 * made, in order, with its arguments, which the stand-ins below record and
 * answer the same for both. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>

#include <memalign.h>

#include "reference.h"
#include "GS/GSUtil.h"
#include "GS/GSWrappedMemory.h"
#include <libretro.h>

int gs_state_n;
EmuGSOptions GSConfig;

static void RETRO_CALLCONV log_stub(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_stub;
GSLocalMemoryPsm gs_lm_psm_table[64];
GSTextureCache g_ref_texture_cache;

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
#define PICK(a) (a)[rnd_n(sizeof(a) / sizeof((a)[0]))]

/* The stand-ins' answers: one stream, restarted for each side */
static u64 s_stub_rng;
static u32 stub_rnd(void)
{
	s_stub_rng ^= s_stub_rng << 13;
	s_stub_rng ^= s_stub_rng >> 7;
	s_stub_rng ^= s_stub_rng << 17;
	return (u32)(s_stub_rng >> 16);
}
static u32 stub_n(u32 n) { return stub_rnd() % n; }

static std::vector<u32> s_log;
static void logw(u32 w) { s_log.push_back(w); }
static void logfl(float f)
{
	u32 w;
	memcpy(&w, &f, 4);
	logw(w);
}
static void logp(const void* p)
{
	const u64 v = (u64)(uintptr_t)p;
	logw((u32)v);
	logw((u32)(v >> 32));
}
static void log64(u64 v)
{
	logw((u32)v);
	logw((u32)(v >> 32));
}
static void logb(const void* p, size_t n)
{
	const unsigned char* b = static_cast<const unsigned char*>(p);
	u32 h = 2166136261u;
	size_t i;
	for (i = 0; i < n; i++)
		h = (h ^ b[i]) * 16777619u;
	logw(h);
}

/* --- what the draws work on ---------------------------------------------- */

#define NVTX 48
#define NTEX 8

static gs_renderer_hw* s_r;
static gs_sw_texture s_tex[NTEX];
static u8 s_tex_buff[NTEX][64];
alignas(32) static GSVertex s_vtx[NVTX];
static u16 s_idx[NVTX * 3];
static u8* s_vm;
static u8* s_vm_pristine;
static GSPixelOffset4* s_po4;
static u32 s_clut[256];
static gs_rasterizer_list s_rl; /* the rasterizer list's stand-in */
static std::vector<u64> s_warm_keys;
static bool s_warm_fail;

/* the case's answers to the queries, which are pure */
static struct
{
	bool mipmap_draw, opaque, covers, ate_ok;
	u32 ate_fm, ate_zm;
} s_q;

/* what the rasterizer was handed: the draw, its dither matrix */
static std::vector<unsigned char> s_drawn;

/* --- the stand-ins ------------------------------------------------------- */

static void log_query(const gs_draw_query* q)
{
	logp(q->vt);
	logp(q->prim);
	logp(q->ctx);
	logp(q->vertex);
	logw(q->vertex_count);
	logw(q->index_count);
	logw(q->hw);
}

static void log_tex0(const GIFRegTEX0* t) { log64(t->U64); }

/* An offset's fields (not its padding, which a copy need not keep) */
static void log_offset(const gs_offset* o)
{
	logb(&o->swz, sizeof(o->swz));
	logw((u32)o->bp);
	logw((u32)o->bw_pg);
	logw((u32)o->psm);
}

static void tc_invalidate_video_mem(const gs_offset* off, const int r[4], bool target, const void* keep, u32 fbmsk)
{
	logw(2);
	log_offset(off);
	logw((u32)r[0]);
	logw((u32)r[1]);
	logw((u32)r[2]);
	logw((u32)r[3]);
	logw(target);
	logp(keep);
	logw(fbmsk);
}

static void tc_invalidate_local_mem(const gs_offset* off, const int r[4], bool full_flush)
{
	logw(3);
	log_offset(off);
	logw((u32)r[0]);
	logw((u32)r[1]);
	logw((u32)r[2]);
	logw((u32)r[3]);
	logw(full_flush);
}

void GSTextureCache::InvalidateVideoMem(const GSOffset& off, const GSVector4i& r, bool target, const void* keep, u32 fbmsk)
{
	tc_invalidate_video_mem(&off, r.v, target, keep, fbmsk);
}

void GSTextureCache::InvalidateLocalMem(const GSOffset& off, const GSVector4i& r, bool full_flush)
{
	tc_invalidate_local_mem(&off, r.v, full_flush);
}

extern "C" {

void gs_tc_flush_parked(u32 bp, u32 end_bp)
{
	logw(1);
	logw(bp);
	logw(end_bp);
}

void gs_tc_invalidate_video_mem(const gs_offset* off, const int r[4])
{
	tc_invalidate_video_mem(off, r, true, NULL, 0);
}

void gs_tc_invalidate_local_mem(const gs_offset* off, const int r[4])
{
	tc_invalidate_local_mem(off, r, false);
}

bool gs_draw_is_mipmap_draw(const gs_draw_query* q)
{
	(void)q;
	return s_q.mipmap_draw;
}

bool gs_draw_is_opaque(const gs_draw_query* q)
{
	(void)q;
	return s_q.opaque;
}

int gs_draw_covers_without_gaps(const gs_draw_query* q)
{
	(void)q;
	return s_q.covers;
}

bool gs_draw_try_alpha_test(const gs_draw_query* q, u32* fm, u32* zm)
{
	logw(10);
	log_query(q);
	logw(*fm);
	logw(*zm);
	if (s_q.ate_ok)
	{
		*fm |= s_q.ate_fm;
		*zm |= s_q.ate_zm;
	}
	return s_q.ate_ok;
}

gs_tex_minmax gs_draw_texture_min_max(const gs_draw_query* q, GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear,
	bool clamp_to_tsize)
{
	gs_tex_minmax r;
	const u32 h = (u32)(TEX0.U64 ^ (TEX0.U64 >> 29) ^ CLAMP.U64 ^ (CLAMP.U64 >> 31)) * 2654435761u;
	logw(11);
	log_query(q);
	log_tex0(&TEX0);
	log64(CLAMP.U64);
	logw(linear | (clamp_to_tsize << 1));
	r.coverage.x = (int)(h & 63);
	r.coverage.y = (int)((h >> 6) & 63);
	r.coverage.z = r.coverage.x + (int)((h >> 12) & 255);
	r.coverage.w = r.coverage.y + (int)((h >> 20) & 255);
	r.uses_boundary = (u8)(h >> 28);
	return r;
}

GIFRegTEX0 gs_draw_tex0_layer(const gs_draw_query* q, u32 lod)
{
	GIFRegTEX0 t;
	logw(12);
	log_query(q);
	logw(lod);
	t.U64 = q->ctx->TEX0.U64 * (lod + 3) ^ ((u64)lod << 40);
	return t;
}

GIFRegTEX0 gs_ctx_size_fixed_tex0(const GIFRegTEX0* tex0, const GIFRegCLAMP* clamp, const float st[4], int linear,
	int mipmap)
{
	GIFRegTEX0 t = *tex0;
	logw(13);
	log_tex0(tex0);
	log64(clamp->U64);
	logfl(st[0]);
	logfl(st[1]);
	logfl(st[2]);
	logfl(st[3]);
	logw(linear | (mipmap << 1));
	if (stub_n(2))
	{
		t.TW = stub_n(12);
		t.TH = stub_n(12);
	}
	return t;
}

void gs_raster_convert_vertices(const struct gs_drawing_regs* ctx, struct GSVertexSW* dst, const union gs_vertex* src,
	u32 count, int primclass, int tme, int fst, int q_div)
{
	u32 i;
	logw(14);
	logp(ctx);
	logp(dst);
	logp(src);
	logw(count);
	logw((u32)primclass | (tme << 4) | (fst << 5) | (q_div << 6));
	for (i = 0; i < count; i++)
	{
		float* f = reinterpret_cast<float*>(&dst[i]);
		const u16* s = reinterpret_cast<const u16*>(&src[i]);
		int k;
		for (k = 0; k < 16; k++)
			f[k] = (float)s[k % 16] * (q_div ? 0.5f : 1.0f) + (float)k;
	}
}

void gs_clut_read32_gpu(gs_clut* c, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	logw(15);
	logp(c);
	log_tex0(TEX0);
	log64(TEXA->U64);
}

void gs_state_refetch_pixel_offsets(struct gs_state* s)
{
	logw(16);
	logp(s);
	s->m_context->offset.fzb4 = s_po4;
	s->m_context->offset.fzbase[0] = 0x1234;
	s->m_context->offset.fzbase[1] = 0x5678;
}

void gs_state_push_draw_transfer(struct gs_state* s, const gs_upload_queue* t)
{
	logw(17);
	logp(s);
	log64(t->blit.U64);
	logb(&t->rect, sizeof(t->rect));
	logw((u32)t->draw);
	logw(t->zero_clear);
}

/* what was made during play, which nothing is: textures, rasterizers */
static int s_made;

/* the textures the renderer makes for itself, in turn */
static int s_made_empty;
gs_sw_texture* gs_sw_texture_new_empty(void)
{
	return s_made_empty < NTEX ? &s_tex[s_made_empty++] : NULL;
}

static int s_room;
static int s_made_threads = -1;
static const void* s_made_ops = &s_made_threads;
void gs_sw_texture_room_acquire(void) { s_room++; }
void gs_sw_texture_room_release(void) { s_room--; }

gs_sw_texture* gs_sw_texture_new(u32 tw0, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	gs_sw_texture* t;
	s_made++;
	logw(18);
	logw(tw0);
	log_tex0(TEX0);
	log64(TEXA->U64);
	if (stub_n(8) == 0)
		return NULL;
	t = &s_tex[stub_n(NTEX)];
	t->m_tw = (TEX0->TW > tw0 ? TEX0->TW : tw0) + 3;
	return t;
}

void gs_sw_texture_reset(gs_sw_texture* t, u32 tw0, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	logw(19);
	logp(t);
	logw(tw0);
	log_tex0(TEX0);
	log64(TEXA->U64);
	t->m_tw = (TEX0->TW > tw0 ? TEX0->TW : tw0) + 3;
}

int gs_sw_texture_update(gs_sw_texture* t, int left, int top, int right, int bottom)
{
	logw(20);
	logp(t);
	logw((u32)left);
	logw((u32)top);
	logw((u32)right);
	logw((u32)bottom);
	return 1;
}

static int s_freed;
void gs_sw_texture_free(gs_sw_texture* t)
{
	s_freed += t != NULL;
}

/* (GSRasterizerData's destructor's, for the heap it never had here) */
void gs_ring_heap_free(void* p) { (void)p; abort(); }

gs_rasterizer_list* GS_SW(gs_rasterizer_list_create)(int threads, const gs_rasterizer_list_ops* ops)
{
	s_made++;
	s_made_threads = threads;
	s_made_ops = ops;
	logw(21);
	logw((u32)threads);
	logp(ops);
	return reinterpret_cast<gs_rasterizer_list*>(&s_rl);
}

static int s_destroyed;
void GS_SW(gs_rasterizer_list_destroy)(gs_rasterizer_list* rl)
{
	if (rl == reinterpret_cast<gs_rasterizer_list*>(&s_rl))
		s_destroyed++;
}

void GS_SW(gs_rasterizer_list_draw)(gs_rasterizer_list* rl, gs_rasterizer_data* data)
{
	gs_rasterizer_data d = *data;
	logw(22);
	logp(rl);
	/* the dither matrix each side keeps: its contents, not where */
	if (d.global.sel.dthe)
	{
		logb(d.global.dimx, sizeof(gs_vec4i) * 8);
		d.global.dimx = NULL;
	}
	s_drawn.assign(reinterpret_cast<const unsigned char*>(&d), reinterpret_cast<const unsigned char*>(&d) + sizeof(d));
	logb(&d, sizeof(d));
}

bool GS_SW(gs_draw_scanline_setup_draw)(gs_draw_scanline* ds, gs_rasterizer_data* data)
{
	(void)ds;
	s_warm_keys.push_back(data->global.sel.key);
	return !s_warm_fail;
}

} /* extern "C" */

/* --- random states ------------------------------------------------------- */

static const u32 s_psms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH,
	PSMZ32, PSMZ24, PSMZ16, PSMZ16S};

static GIFRegTEX0 rnd_tex0(void)
{
	GIFRegTEX0 t;
	t.U64 = rnd64();
	t.PSM = PICK(s_psms);
	if (rnd_n(2))
		t.TW = rnd_n(11);
	if (rnd_n(2))
		t.TH = rnd_n(11);
	return t;
}

static void rnd_v4f(void* p, float lo, float hi)
{
	float* f = static_cast<float*>(p);
	int i;
	for (i = 0; i < 4; i++)
	{
		switch (rnd_n(6))
		{
			case 0: f[i] = 0.0f; break;
			case 1: f[i] = 1.0f; break;
			case 2: f[i] = (float)(int)(lo + (float)rnd_n((u32)(hi - lo))); break;
			default: f[i] = lo + (hi - lo) * (float)rnd_n(10000) / 10000.0f; break;
		}
	}
}

static void rnd_state(bool sprite)
{
	gs_state* gs = &s_r->gs;
	gs_hw_state* hw = &s_r->hw;
	GSDrawingContext* c;
	GSDrawingEnvironment* env = &gs->m_env;
	int i;

	/* (the renderer's own, made with it: the vertex buffer, textures and
	 * rasterizer) */
	{
		gs_hw_state made;
		memcpy(static_cast<void*>(&made), hw, sizeof(made));
		memset(static_cast<void*>(s_r), 0, sizeof(*s_r));
		hw->m_sw_vertex_buffer = made.m_sw_vertex_buffer;
		hw->m_sw_vertex_capacity = made.m_sw_vertex_capacity;
		memcpy(hw->m_sw_texture, made.m_sw_texture, sizeof(made.m_sw_texture));
		hw->m_sw_rasterizer = made.m_sw_rasterizer;
		hw->m_sw_rasterizer_destroy = made.m_sw_rasterizer_destroy;
		hw->m_sw_room = made.m_sw_room;
		hw->SwPrimRender = made.SwPrimRender;
	}

	env->PRIM.U64 = rnd64();
	gs->PRIM = &env->PRIM;
	gs->m_draw_env = env;
	c = &env->CTXT[rnd_n(2)];
	gs->m_context = c;

	env->SCANMSK.U64 = rnd64();
	env->TEXA.U64 = rnd64();
	env->FOGCOL.U64 = rnd64();
	env->PABE.U64 = rnd_n(2);
	env->COLCLAMP.U64 = rnd_n(2);
	env->DTHE.U64 = rnd_n(2);
	env->DIMX.U64 = rnd_n(3) ? rnd64() : 0x1234;

	c->TEST.U64 = rnd64();
	c->FRAME.U64 = rnd64();
	c->FRAME.PSM = PICK(s_psms);
	if (rnd_n(3) == 0)
		c->FRAME.FBMSK = rnd_n(2) ? 0 : 0xffffffff;
	c->ZBUF.U64 = rnd64();
	c->ZBUF.PSM = 0x30 | rnd_n(4);
	if (rnd_n(2))
		c->ZBUF.PSM = PICK(s_psms);
	c->TEX0 = rnd_tex0();
	c->TEX1.U64 = rnd64();
	c->CLAMP.U64 = rnd64();
	c->ALPHA.U64 = rnd64();
	c->FBA.U64 = rnd_n(2);
	c->XYOFFSET.U64 = rnd64();
	{
		/* (each drawn in turn: arguments are evaluated in no set order) */
		const int sx = (int)rnd_n(64), sy = (int)rnd_n(64), sz = (int)rnd_n(1024), sw = (int)rnd_n(1024);
		c->scissor.in = GSVector4i(sx, sy, sz, sw);
	}
	if (sprite)
	{
		/* (32-bit, as the sprite test has them: other formats address
		 * past local memory as words) */
		c->TEX0.PSM = PSMCT32;
	}
	{
		const u32 psm = (sprite || rnd_n(2)) ? PSMCT32 : PICK(s_psms);
		const u32 fbp = rnd_n(0x4000), fbw = 1 + rnd_n(16), zbp = rnd_n(0x4000), zbw = 1 + rnd_n(16);
		c->offset.fb = gs_offset_make(&gs_psm[psm].info, fbp, fbw, psm);
		c->offset.zb = gs_offset_make(&gs_psm[c->ZBUF.PSM].info, zbp, zbw, c->ZBUF.PSM);
	}
	c->offset.fzb4 = rnd_n(4) ? s_po4 : NULL;
	c->offset.fzbase[0] = rnd();
	c->offset.fzbase[1] = rnd();

	hw->m_cached_ctx.TEX0 = rnd_n(2) ? c->TEX0 : rnd_tex0();
	hw->m_cached_ctx.CLAMP.U64 = rnd64();
	hw->m_cached_ctx.TEST.U64 = rnd_n(2) ? c->TEST.U64 : rnd64();
	hw->m_cached_ctx.FRAME.U64 = rnd_n(2) ? c->FRAME.U64 : rnd64();
	hw->m_cached_ctx.ZBUF.U64 = rnd_n(2) ? c->ZBUF.U64 : rnd64();
	if (rnd_n(2))
		hw->m_cached_ctx.FRAME.PSM = PSMCT32;
	if (rnd_n(2))
		hw->m_cached_ctx.TEX0.PSM = PSMCT32;

	/* the trace */
	gs->m_vt.m_primclass = static_cast<GS_PRIM_CLASS>(rnd_n(4));
	gs->m_vt.m_eq.value = rnd();
	if (rnd_n(2))
		gs->m_vt.m_eq.value |= 0xffff;
	gs->m_vt.m_filter.value = rnd();
	rnd_v4f(&gs->m_vt.m_min.p, -16.0f, 1024.0f);
	rnd_v4f(&gs->m_vt.m_max.p, -16.0f, 1024.0f);
	if (rnd_n(4) == 0)
		reinterpret_cast<float*>(&gs->m_vt.m_max.p)[2] = rnd_n(2) ? 4294967296.0f : 65535.0f;
	rnd_v4f(&gs->m_vt.m_min.t, -2.0f, 512.0f);
	rnd_v4f(&gs->m_vt.m_max.t, -2.0f, 512.0f);
	{
		const gs_vec4i c128 = gs_v4i_set32(128);
		const int cx = (int)rnd_n(256), cy = (int)rnd_n(256), cz = (int)rnd_n(256), cw = (int)rnd_n(256);
		const gs_vec4i cr = gs_v4i_set4(cx, cy, cz, cw);
		const gs_vec4i mc = rnd_n(2) ? c128 : cr;
		memcpy(&gs->m_vt.m_min.c, &mc, sizeof(mc));
	}
	reinterpret_cast<float*>(&gs->m_vt.m_lod)[0] = (float)((int)rnd_n(10) - 2);
	reinterpret_cast<float*>(&gs->m_vt.m_lod)[1] = (float)rnd_n(8);
	gs->m_mipmap = rnd_n(2);

	*reinterpret_cast<gs_recti*>(&gs->m_r) = gs_recti{(int)rnd_n(64), (int)rnd_n(64), 0, 0};
	{
		gs_recti* rr = reinterpret_cast<gs_recti*>(&gs->m_r);
		rr->z = rr->x + (int)rnd_n(sprite ? 70 : 1024);
		rr->w = rr->y + (int)rnd_n(sprite ? 70 : 1024);
		if (rnd_n(3) == 0)
		{
			rr->x &= ~1;
			rr->y &= ~1;
			rr->z = rr->x + 2 * (int)rnd_n(34);
			rr->w = rr->y + 2 * (int)rnd_n(34);
		}
	}

	for (i = 0; i < NVTX; i++)
	{
		u32* w = reinterpret_cast<u32*>(&s_vtx[i]);
		int k;
		for (k = 0; k < 8; k++)
			w[k] = rnd();
	}
	if (rnd_n(4) == 0)
	{
		/* sprites on whole 4 or 8 pixel columns (the unchecked fill) */
		const u32 step = rnd_n(2) ? 128 : 64;
		for (i = 0; i < NVTX; i++)
			s_vtx[i].XYZ.X = (u16)(c->XYOFFSET.OFX + step * rnd_n(64) + (rnd_n(16) == 0 ? 16 * rnd_n(8) : 0));
	}
	for (i = 0; i < NVTX * 3; i++)
		s_idx[i] = (u16)rnd_n(NVTX);
	gs->m_vertex.buff = s_vtx;
	gs->m_vertex.next = rnd_n(NVTX + 1);
	gs->m_vertex.tail = rnd_n(3) ? rnd_n(NVTX + 1) : (rnd_n(2) ? 2 : 4);
	gs->m_index.buff = s_idx;
	gs->m_index.tail = rnd_n(NVTX * 3 + 1);
	reinterpret_cast<gs_state_mem*>(&gs->m_mem)->m_clut.m_c.buff32 = s_clut;
	reinterpret_cast<gs_state_mem*>(&gs->m_mem)->lm.m_vm8 = s_vm;

	memset(s_tex, 0, sizeof(s_tex));
	for (i = 0; i < NTEX; i++)
	{
		s_tex[i].m_buff = s_tex_buff[i];
		s_tex[i].m_tw = rnd_n(11);
	}

	s_q.mipmap_draw = rnd_n(2);
	s_q.opaque = rnd_n(2);
	s_q.covers = rnd_n(2);
	s_q.ate_ok = rnd_n(2);
	s_q.ate_fm = rnd_n(2) ? 0xffffffff : 0;
	s_q.ate_zm = rnd_n(2) ? 0xffffffff : 0;
	gs_state_n = (int)rnd_n(100);
}

/* States the sprite test passes, most of the time, then one register
 * put back to random */
static void sprite_candidate(void)
{
	gs_state* gs = &s_r->gs;
	gs_hw_state* hw = &s_r->hw;
	GIFRegPRIM* prim = &gs->m_env.PRIM;
	gs_recti* rr = reinterpret_cast<gs_recti*>(&gs->m_r);
	float* tmin = reinterpret_cast<float*>(&gs->m_vt.m_min.t);
	float* tmax = reinterpret_cast<float*>(&gs->m_vt.m_max.t);
	const int w = 2 * (int)rnd_n(33);
	const int h = 2 * (int)rnd_n(33);

	rr->x = 2 * (int)rnd_n(32);
	rr->y = 2 * (int)rnd_n(32);
	rr->z = rr->x + w;
	rr->w = rr->y + h;
	if (rnd_n(2))
	{
		prim->PRIM = GS_SPRITE;
		gs->m_vt.m_primclass = GS_SPRITE_CLASS;
		gs->m_vertex.tail = 2;
	}
	else
	{
		prim->PRIM = GS_TRIANGLESTRIP;
		gs->m_vt.m_primclass = GS_TRIANGLE_CLASS;
		gs->m_vertex.tail = 4;
		gs->m_vt.m_eq.value |= 0xffff | GS_VT_EQ_Z | (1u << 22);
		/* one of the things a strip must keep equal, sometimes not */
		switch (rnd_n(6))
		{
			case 0: gs->m_vt.m_eq.value &= ~0x8000u; break;
			case 1: gs->m_vt.m_eq.value &= ~GS_VT_EQ_Z; break;
			case 2: gs->m_vt.m_eq.value &= ~(1u << 22); break;
			default: break;
		}
	}
	hw->m_cached_ctx.FRAME.FBMSK = rnd_n(3) == 0 ? 1 : (rnd_n(2) ? 0 : rnd());
	hw->m_cached_ctx.TEST.ZTE = 0;
	hw->m_cached_ctx.FRAME.PSM = PSMCT32;
	hw->m_cached_ctx.TEX0.PSM = PSMCT32;
	s_q.mipmap_draw = false;
	if (rnd_n(2))
	{
		const int tw = 1 << (1 + rnd_n(6));
		hw->m_cached_ctx.TEX0.TW = 0;
		while ((1 << hw->m_cached_ctx.TEX0.TW) < tw)
			hw->m_cached_ctx.TEX0.TW++;
		hw->m_cached_ctx.TEX0.TH = hw->m_cached_ctx.TEX0.TW;
		tmin[0] = (float)((int)rnd_n(7) - 3) * 0.5f;
		tmin[1] = (float)((int)rnd_n(7) - 3) * 0.5f;
		tmax[0] = tmin[0] + (float)(1 << hw->m_cached_ctx.TEX0.TW) + (float)((int)rnd_n(7) - 3) * 0.5f;
		tmax[1] = tmin[1] + (float)(1 << hw->m_cached_ctx.TEX0.TH) + (float)((int)rnd_n(7) - 3) * 0.5f;
		if (rnd_n(4) == 0)
			hw->m_cached_ctx.TEX0.PSM = PICK(s_psms);
		rr->z = rr->x + (1 << hw->m_cached_ctx.TEX0.TW) + 2 * ((int)rnd_n(3) - 1);
		rr->w = rr->y + (1 << hw->m_cached_ctx.TEX0.TH) + 2 * ((int)rnd_n(3) - 1);
		if (rr->z < rr->x)
			rr->z = rr->x;
		if (rr->w < rr->y)
			rr->w = rr->y;
	}
	switch (rnd_n(11))
	{
		case 0: rr->x |= 1; break;
		case 8: rr->x += 1; rr->z += 1; break;
		case 9: rr->y += 1; rr->w += 1; break;
		case 1: rr->z += 1; break;
		case 2: rr->z = rr->x + 66; break;
		case 3: prim->PRIM = rnd_n(8); break;
		case 4: hw->m_cached_ctx.TEST.ZTE = 1; break;
		case 5: hw->m_cached_ctx.FRAME.PSM = PICK(s_psms); break;
		case 6: s_q.mipmap_draw = true; break;
		case 7: gs->m_vertex.tail = rnd_n(6); break;
		default: break;
	}
}

/* --- one side's run ------------------------------------------------------ */

enum Kind
{
	KIND_PRIM,
	KIND_CAN_SPRITE,
	KIND_SPRITE
};

struct Snapshot
{
	std::vector<unsigned char> r, tex, vtx, idx, swv;
};

template <typename T>
static void save(std::vector<unsigned char>& v, const T* p, size_t n)
{
	v.assign(reinterpret_cast<const unsigned char*>(p), reinterpret_cast<const unsigned char*>(p) + n);
}
template <typename T>
static void load(T* p, const std::vector<unsigned char>& v)
{
	memcpy(static_cast<void*>(p), v.data(), v.size());
}

static void snap(Snapshot& s)
{
	save(s.r, s_r, sizeof(*s_r));
	save(s.tex, s_tex, sizeof(s_tex));
	save(s.vtx, s_vtx, sizeof(s_vtx));
	save(s.idx, s_idx, sizeof(s_idx));
	save(s.swv, s_r->hw.m_sw_vertex_buffer, sizeof(GSVertexSW) * (NVTX + 2));
}

static void restore(const Snapshot& s)
{
	load(s_r, s.r);
	load(s_tex, s.tex);
	load(s_vtx, s.vtx);
	load(s_idx, s.idx);
	load(s_r->hw.m_sw_vertex_buffer, s.swv);
}

/* What a sprite left in local memory: the words it can write (two a
 * pixel pair of its rows, as SwSpriteRender addresses them), each then
 * put back as it was */
static unsigned long s_vm_written;
static std::vector<u32> vm_changes(void)
{
	const gs_state* gs = &s_r->gs;
	const gs_recti rr = *reinterpret_cast<const gs_recti*>(&gs->m_r);
	const gs_offset* dpo = &gs->m_context->offset.fb;
	const int dx = rr.x & 0x7ff, dy = rr.y & 0x7ff;
	const int w = (rr.z - rr.x) & 0xfff, h = (rr.w - rr.y) & 0xfff;
	u32* vm = reinterpret_cast<u32*>(s_vm);
	const u32* p = reinterpret_cast<const u32*>(s_vm_pristine);
	std::vector<u32> ch;
	int x, y;

	for (y = 0; y < h; y++)
	{
		gs_pa_helper pa;
		gs_pa_init(&pa, dpo, dx, dy + y);
		for (x = 0; x < w; x += 2)
		{
			const u32 a = gs_pa_value(&pa, x) & (VM_SIZE / 4 - 1);
			int k;
			for (k = 0; k < 2; k++)
			{
				const u32 i = (a + (u32)k) & (VM_SIZE / 4 - 1);
				ch.push_back(i);
				ch.push_back(vm[i]);
				s_vm_written += vm[i] != p[i];
				vm[i] = p[i];
			}
		}
	}
	return ch;
}

/* Whether anything else in local memory changed (now and then: it reads
 * all of it) */
static bool vm_untouched(void)
{
	return memcmp(s_vm, s_vm_pristine, VM_SIZE) == 0;
}

struct Result
{
	bool ret;
	std::vector<u32> log, vm;
	std::vector<unsigned char> drawn;
	Snapshot after;
};

static void run(Kind kind, int seed, bool reference, bool add, bool inval, Result* out)
{
	GSRendererHW* ref = static_cast<GSRendererHW*>(reinterpret_cast<gs_state*>(s_r));

	s_log.clear();
	s_drawn.clear();
	s_stub_rng = 0x2545f4914f6cdd1dull ^ ((u64)seed << 1);
	out->ret = false;
	switch (kind)
	{
		case KIND_PRIM:
			out->ret = reference ? ref_sw_prim_render(*ref, inval, add)
			                     : GS_SW(gs_renderer_hw_sw_prim_render)(s_r, inval, add);
			break;
		case KIND_CAN_SPRITE:
			out->ret = reference ? ref->CanUseSwSpriteRender() : gs_renderer_hw_can_use_sw_sprite_render(s_r);
			break;
		case KIND_SPRITE:
			if (reference)
				ref->SwSpriteRender();
			else
				gs_renderer_hw_sw_sprite_render(s_r);
			break;
	}
	out->log = s_log;
	out->drawn = s_drawn;
	out->vm = kind == KIND_SPRITE ? vm_changes() : std::vector<u32>();
	snap(out->after);
}

static int s_failures;
static unsigned long s_checks;
#define CHECK(c, what, i) \
	do \
	{ \
		s_checks++; \
		if (!(c)) \
		{ \
			if (s_failures++ < 20) \
				printf("  FAIL: %s (case %d)\n", what, i); \
		} \
	} while (0)

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 60000;
	unsigned long calls[3] = {0, 0, 0}, drew = 0, accepted = 0, wrote = 0;
	int i;

	gs_tables_init();
	gs_psm_init();
	gs_util_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i], &gs_psm[i], sizeof(gs_psm[i]));

	s_r = static_cast<gs_renderer_hw*>(memalign_alloc(64, sizeof(gs_renderer_hw)));
	/* (mapped four times over, as the core's: addresses run past it) */
	s_vm = static_cast<u8*>(GSAllocateWrappedMemory(VM_SIZE, 4));
	s_vm_pristine = static_cast<u8*>(malloc(VM_SIZE));
	s_po4 = static_cast<GSPixelOffset4*>(calloc(1, sizeof(GSPixelOffset4)));
	if (!s_r || !s_vm || !s_vm_pristine || !s_po4)
		return 1;
	memset(static_cast<void*>(s_r), 0, sizeof(*s_r));
	for (i = 0; i < (int)(VM_SIZE / 4); i++)
		reinterpret_cast<u32*>(s_vm)[i] = rnd();
	memcpy(s_vm_pristine, s_vm, VM_SIZE);
	/* what the CPU draws need, made with the renderer */
	gs_renderer_hw_cpu_init(s_r);
	CHECK(s_r->hw.SwPrimRender == GS_SW(gs_renderer_hw_sw_prim_render), "the tier picked", 0);
	CHECK(s_r->hw.m_sw_vertex_buffer && ((uintptr_t)s_r->hw.m_sw_vertex_buffer & 31) == 0 &&
			  s_r->hw.m_sw_vertex_capacity == ((GS_STATE_VERTEX_CAPACITY + 1) & ~1u),
		"the vertices of the largest draw", 0);
	CHECK(s_made_empty == 8 && s_r->hw.m_sw_texture[0] == &s_tex[0] && s_r->hw.m_sw_texture[7] == &s_tex[7] &&
			  s_room == 1 && s_r->hw.m_sw_room,
		"a texture each level, in the textures' room", 0);
#ifndef ARCH_ARM64
	CHECK(s_made == 1 && s_r->hw.m_sw_rasterizer == reinterpret_cast<gs_rasterizer_list*>(&s_rl) &&
			  s_r->hw.m_sw_rasterizer_destroy == GS_SW(gs_rasterizer_list_destroy) && s_made_threads == 0 &&
			  s_made_ops == NULL,
		"the rasterizer, on this thread", 0);
#else
	CHECK(s_made == 0 && s_r->hw.m_sw_rasterizer == NULL, "no rasterizer on arm64", 0);
#endif
	/* Expanded-memory data writes must be accepted from this draw's
	 * vertices, even though the early dispatch still holds a previous,
	 * wide draw in m_r. Nothing may address the upper bank or wrap it. */
#ifndef ARCH_ARM64
	{
		gs_state* gs = &s_r->gs;
		GSDrawingContext* c;
		rnd_state(false);
		c = gs->m_context;
		reinterpret_cast<gs_state_mem*>(&gs->m_mem)->lm.m_vm_bytes = 2u * VM_SIZE;
		gs->m_env.PRIM.U64 = 0x206;
		gs->m_env.SCANMSK.U64 = 0;
		c->FRAME.U64 = 0x100c0;
		c->TEST.U64 = 0x20000;
		c->ZBUF.U64 = 0;
		c->XYOFFSET.U64 = 0;
		c->scissor.in = GSVector4i(0,0,66,2048);
		gs->m_vt.m_primclass = GS_SPRITE_CLASS;
		gs->m_vertex.next = gs->m_vertex.tail = 2;
		s_vtx[0].XYZ.X = s_vtx[0].XYZ.Y = 0;
		s_vtx[1].XYZ.X = 64 * 16;
		s_vtx[1].XYZ.Y = 1104 * 16;
		gs->m_r = GSVector4i(0,0,720,480);
		s_warm_keys.clear();
		GS_SW(gs_renderer_hw_sw_rasterizer_make)(s_r);
		std::sort(s_warm_keys.begin(),s_warm_keys.end());
		CHECK(s_warm_keys.size()==16 && std::adjacent_find(s_warm_keys.begin(),s_warm_keys.end())==s_warm_keys.end(),"complete boot-time data-write cover",0);
		CHECK(gs_renderer_hw_is_low_bank_sprite_data(s_r),"bounded expanded-memory data draw",0);
		{
			const float lo[4] = {0,0,0,0}, hi[4] = {64,1104,0,0};
			memcpy(&gs->m_vt.m_min.p,lo,sizeof(lo));
			memcpy(&gs->m_vt.m_max.p,hi,sizeof(hi));
			gs->m_index.tail = 2;
			s_idx[0] = 0;
			s_idx[1] = 1;
			s_r->hw.m_cached_ctx.FRAME = c->FRAME;
			s_r->hw.m_cached_ctx.ZBUF = c->ZBUF;
			s_r->hw.m_cached_ctx.TEST = c->TEST;
			s_q.opaque = true;
			s_drawn.clear();
			CHECK(gs_renderer_hw_sw_prim_render(s_r,true,true) && !s_drawn.empty(),"expanded-memory data draw reaches native rasterizer",0);
		}
		s_vtx[0].XYZ.X = 1;
		CHECK(gs_renderer_hw_is_low_bank_sprite_data(s_r),"fractional edges conservatively bounded",0);
		c->FRAME.FBP = 511;
		CHECK(!gs_renderer_hw_is_low_bank_sprite_data(s_r),"cross-bank draw rejected",0);
		c->FRAME.FBP = 192;
		gs->m_env.PRIM.TME = 1;
		CHECK(!gs_renderer_hw_is_low_bank_sprite_data(s_r),"textured draw rejected",0);
		gs->m_env.PRIM.TME = 0;
		s_warm_fail = true;
		GS_SW(gs_renderer_hw_sw_rasterizer_make)(s_r);
		CHECK(!gs_renderer_hw_is_low_bank_sprite_data(s_r),"exhausted warm-up retains GPU path",0);
		s_warm_fail = false;
		reinterpret_cast<gs_state_mem*>(&gs->m_mem)->lm.m_vm_bytes = 0;
	}
#endif
	s_made = 0;

	for (i = 0; i < n; i++)
	{
		const Kind kind = static_cast<Kind>(rnd_n(3));
		const bool add = rnd_n(2), inval = rnd_n(2);
		Result a, b;
		Snapshot before;

		rnd_state(kind == KIND_SPRITE);
		if (kind != KIND_PRIM && rnd_n(4))
			sprite_candidate();
		if (kind == KIND_SPRITE)
		{
			/* (no wider than the sprite test lets through either: a
			 * negative width is 4095 as the transfer holds it) */
			gs_recti* rr = reinterpret_cast<gs_recti*>(&s_r->gs.m_r);
			if (rr->z < rr->x)
				rr->z = rr->x + (int)rnd_n(66);
			if (rr->w < rr->y)
				rr->w = rr->y + (int)rnd_n(66);
			/* (the source within a texel of the texture's origin, as the
			 * sprite test lets through: the rows' tables end at 2048) */
			float* tmin = reinterpret_cast<float*>(&s_r->gs.m_vt.m_min.t);
			tmin[0] = rnd_n(2) ? (float)((int)rnd_n(15) - 7) * 0.25f : (float)rnd_n(1200) * 0.25f;
			tmin[1] = rnd_n(2) ? (float)((int)rnd_n(15) - 7) * 0.25f : (float)rnd_n(1200) * 0.25f;
		}
		snap(before);

		run(kind, i, false, add, inval, &a);
		restore(before);
		run(kind, i, true, add, inval, &b);

		CHECK(a.ret == b.ret, "what it returns", i);
		CHECK(a.log == b.log, "the calls made, in order", i);
		if (a.log != b.log && getenv("GSHWCPU_DUMP") && s_failures == 1)
		{
			size_t k;
			printf("  kind %d, %zu and %zu words:\n", (int)kind, a.log.size(), b.log.size());
			for (k = 0; k < a.log.size() || k < b.log.size(); k++)
				printf("   %3zu %08x %08x%s\n", k, k < a.log.size() ? a.log[k] : 0, k < b.log.size() ? b.log[k] : 0,
					(k < a.log.size() && k < b.log.size() && a.log[k] == b.log[k]) ? "" : "  <");
		}
		CHECK(a.drawn == b.drawn, "the draw the rasterizer was handed", i);
		CHECK(a.after.r == b.after.r, "the renderer after", i);
		CHECK(a.after.tex == b.after.tex, "the textures after", i);
		CHECK(a.after.swv == b.after.swv, "the software vertices", i);
		CHECK(a.after.vtx == b.after.vtx && a.after.idx == b.after.idx, "the vertices after", i);
		CHECK(a.vm == b.vm, "local memory after", i);
		if (kind == KIND_SPRITE && (i % 256) == 0)
			CHECK(vm_untouched(), "local memory past the sprite", i);

		calls[kind]++;
		if (!a.drawn.empty())
			drew++;
		if (kind == KIND_CAN_SPRITE && a.ret)
			accepted++;
		(void)wrote;
	}

	CHECK(s_made == 0, "nothing made during play", 0);

	/* The plumbing: called through the tier, no drawing past the vertices
	 * made, what was made let go */
	{
		size_t k;
		rnd_state(false);
		s_r->gs.m_context->TEST.DATE = 1;
		s_r->gs.m_context->FRAME.PSM = PSMCT24;
		s_log.clear();
		CHECK(!gs_renderer_hw_sw_prim_render(s_r, false, false) && !s_log.empty(), "SwPrimRender through the tier", 0);
		rnd_state(false);
		s_r->gs.m_vertex.next = 9;
		s_r->hw.m_sw_vertex_capacity = 9;
		s_log.clear();
		CHECK(!gs_renderer_hw_sw_prim_render(s_r, false, false) && s_log.empty(), "no draw past the vertices made", 0);
		s_r->hw.m_sw_vertex_capacity = 10;
		CHECK(s_log.empty() && (gs_renderer_hw_sw_prim_render(s_r, false, false), !s_log.empty()),
			"a draw within them", 0);
#ifndef ARCH_ARM64
		{
			/* a draw with no rasterizer made: the rest as it was */
			int tries;
			bool seen = false;
			for (tries = 0; tries < 1000 && !seen; tries++)
			{
				Snapshot before;
				bool ret;
				std::vector<u32> with;
				rnd_state(false);
				snap(before);
				s_log.clear();
				ret = gs_renderer_hw_sw_prim_render(s_r, false, false);
				with = s_log;
				if (std::find(with.begin(), with.end(), 22u) == with.end())
					continue;
				seen = true;
				restore(before);
				s_r->hw.m_sw_rasterizer = NULL;
				s_log.clear();
				CHECK(gs_renderer_hw_sw_prim_render(s_r, false, false) == ret &&
						  std::find(s_log.begin(), s_log.end(), 22u) == s_log.end(),
					"no rasterizer, no rasterizing", tries);
				s_r->hw.m_sw_rasterizer = reinterpret_cast<gs_rasterizer_list*>(&s_rl);
			}
			CHECK(seen, "a draw to try without the rasterizer", 0);
		}
#endif
		s_r->hw.m_sw_texture[3] = NULL;
		s_destroyed = 0;
		s_freed = 0;
		gs_renderer_hw_sw_release(s_r);
		CHECK(s_r->hw.m_sw_vertex_buffer == NULL && s_r->hw.m_sw_vertex_capacity == 0, "the vertices let go", 0);
#ifndef ARCH_ARM64
		CHECK(s_destroyed == 1 && s_r->hw.m_sw_rasterizer == NULL, "the rasterizer let go", 0);
#endif
		{
			bool none = true;
			for (k = 0; k < 8; k++)
				none = none && s_r->hw.m_sw_texture[k] == NULL;
			CHECK(s_freed == 7 && none, "the textures let go", 0);
		}
		CHECK(s_room == 0 && !s_r->hw.m_sw_room, "the textures' room let go", 0);
		gs_renderer_hw_sw_release(s_r);
		CHECK(s_room == 0, "the room let go once", 0);
	}

	printf("gshwcpu: %d cases (%lu prim, %lu sprite test, %lu sprite), %lu drawn, %lu sprites accepted, "
	       "%lu words written, %lu checks, %d failures\n",
		n, calls[0], calls[1], calls[2], drew, accepted, s_vm_written, s_checks, s_failures);
	free(s_po4);
	free(s_vm_pristine);
	GSFreeWrappedMemory(s_vm, VM_SIZE, 4);
	memalign_free(s_r);
	return s_failures ? 1 : 0;
}
