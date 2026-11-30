/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSHwHack.c against the C++ it replaces (reference.cpp): random draw
 * and move states, the fix the game database picks (UpdateRenderFixes)
 * run on each, and everything compared after - the return, the skip
 * count, the renderer, the vertices, the targets and textures, and every
 * call into the renderer, texture cache and device in order with its
 * arguments, which the stand-ins below record. Both run from the same
 * state, the stand-ins answering from the same random stream. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include <memalign.h>

#include "reference.h"

EmuGSOptions GSConfig;
int gs_state_n;
gs_device* g_gs_device_c;
GSTextureCache g_ref_texture_cache;
RefDevice g_ref_device;
GSRendererHW::GSC_Ptr ref_gsc;
GSRendererHW::OI_Ptr ref_oi;
GSRendererHW::MV_Ptr ref_mv;

static u64 s_rng = 0x9e3779b97f4a7c15ull;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }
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
static void logb(const void* p, size_t n)
{
	/* FNV-1a of the bytes */
	const unsigned char* b = static_cast<const unsigned char*>(p);
	u32 h = 2166136261u;
	size_t i;
	for (i = 0; i < n; i++)
		h = (h ^ b[i]) * 16777619u;
	logw(h);
}

/* --- what the fixes work on ---------------------------------------------- */

#define NTEX 6
#define NTGT 5
#define NSRC 2
#define NVTX 64

static gs_renderer_hw* s_r;
static gs_texture s_tex[NTEX];
static GSTCTarget s_tgt[NTGT];
static GSTCSource* s_src;
alignas(32) static GSVertex s_vtx[NVTX];
static u16 s_idx[NVTX];
alignas(16) static gs_hw_draw_config s_conf;
static u32 s_clut[256];

struct Snapshot
{
	std::vector<unsigned char> r, tex, tgt, src, vtx, idx, conf;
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
	save(s.tgt, s_tgt, sizeof(s_tgt));
	save(s.src, s_src, sizeof(GSTCSource) * NSRC);
	save(s.vtx, s_vtx, sizeof(s_vtx));
	save(s.idx, s_idx, sizeof(s_idx));
	save(s.conf, &s_conf, sizeof(s_conf));
}

static void restore(const Snapshot& s)
{
	load(s_r, s.r);
	load(s_tex, s.tex);
	load(s_tgt, s.tgt);
	load(s_src, s.src);
	load(s_vtx, s.vtx);
	load(s_idx, s.idx);
	load(&s_conf, s.conf);
}

static GSTexture* tex(int i) { return static_cast<GSTexture*>(&s_tex[i]); }

/* --- the stand-ins ------------------------------------------------------- */

static gs_tc_target* stub_target(void)
{
	return stub_n(5) == 0 ? NULL : &s_tgt[stub_n(NTGT)];
}

static void log_tex0(const GIFRegTEX0* t)
{
	logw((u32)t->U64);
	logw((u32)(t->U64 >> 32));
}

static gs_tc_target* tc_lookup(const GIFRegTEX0* TEX0, int w, int h, float scale, int type, bool used, u32 fbmask,
	bool is_frame, bool preload, bool preserve_rgb, bool preserve_alpha, const int rc[4], bool is_shuffle,
	bool possible_clear, bool preserve_scale, const void* keep, const void* in_use)
{
	logw(8);
	log_tex0(TEX0);
	logw((u32)w);
	logw((u32)h);
	logfl(scale);
	logw((u32)type);
	logw(used | (is_frame << 1) | (preload << 2) | (preserve_rgb << 3) | (preserve_alpha << 4) | (is_shuffle << 5) |
		 (possible_clear << 6) | (preserve_scale << 7));
	logw(fbmask);
	logw((u32)rc[0]);
	logw((u32)rc[1]);
	logw((u32)rc[2]);
	logw((u32)rc[3]);
	logp(keep);
	logp(in_use);
	return stub_target();
}

extern "C" {

/* (the renderer's scale and target size are pure queries: answered
 * the same within a case, unlogged, as the order C++ evaluated them in
 * as arguments was the compiler's) */
static float s_case_scale;
static gs_point s_case_size;

float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r)
{
	(void)r;
	return s_case_scale;
}

gs_point gs_renderer_hw_target_size(gs_renderer_hw* r)
{
	(void)r;
	return s_case_size;
}

gs_hw_draw_config* gs_renderer_hw_begin_hle_draw(gs_renderer_hw* r, GSTexture* rt, GSTexture* ds, float rt_scale,
	GSTexture* t, float tex_scale, const int unscaled_rect[4])
{
	unsigned char* b = reinterpret_cast<unsigned char*>(&s_conf);
	size_t i;
	logw(3);
	logp(r);
	logp(rt);
	logp(ds);
	logfl(rt_scale);
	logp(t);
	logfl(tex_scale);
	for (i = 0; i < 4; i++)
		logw((u32)unscaled_rect[i]);
	/* what the renderer set up, arbitrary */
	for (i = 0; i < sizeof(s_conf); i++)
		b[i] = (unsigned char)stub_rnd();
	return &s_conf;
}

void gs_renderer_hw_end_hle_draw(gs_renderer_hw* r, bool force_copy_on_hazard)
{
	logw(4);
	logp(r);
	logw(force_copy_on_hazard);
	logb(&s_conf, sizeof(s_conf));
}

bool gs_renderer_hw_sw_prim_render(gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer)
{
	logw(5);
	logp(r);
	logw(invalidate_tc | (add_ee_transfer << 1));
	return false;
}

bool gs_renderer_hw_can_use_sw_sprite_render(gs_renderer_hw* r)
{
	logw(6);
	logp(r);
	return stub_n(2) != 0;
}

void gs_renderer_hw_sw_sprite_render(gs_renderer_hw* r)
{
	logw(7);
	logp(r);
}

gs_tc_target* gs_tc_lookup_target(const GIFRegTEX0* TEX0, gs_point size, float scale, int type)
{
	static const int zero[4] = {0, 0, 0, 0};
	return tc_lookup(TEX0, size.x, size.y, scale, type, true, 0, false, GSConfig.PreloadFrameWithGSData, true, true,
		zero, false, false, false, NULL, NULL);
}

gs_tc_target* gs_tc_lookup_target_ex(const GIFRegTEX0* TEX0, gs_point size, float scale, int type, bool used,
	u32 fbmask, bool is_frame, bool preload, bool preserve_rgb, bool preserve_alpha, const int draw_rc[4])
{
	return tc_lookup(TEX0, size.x, size.y, scale, type, used, fbmask, is_frame, preload, preserve_rgb,
		preserve_alpha, draw_rc, false, false, false, NULL, NULL);
}

static gs_tc_target* tc_create(const GIFRegTEX0* TEX0, gs_point size, gs_point valid_size, float scale, int type,
	bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rc[4], const void* src)
{
	logw(9);
	log_tex0(TEX0);
	logw((u32)size.x);
	logw((u32)size.y);
	logw((u32)valid_size.x);
	logw((u32)valid_size.y);
	logfl(scale);
	logw((u32)type);
	logw(used | (is_frame << 1) | (preload << 2) | (preserve_target << 3));
	logw(fbmask);
	logw((u32)draw_rc[0]);
	logw((u32)draw_rc[1]);
	logw((u32)draw_rc[2]);
	logw((u32)draw_rc[3]);
	logp(src);
	return stub_target();
}

gs_tc_target* gs_tc_create_target(const GIFRegTEX0* TEX0, gs_point size, gs_point valid_size, float scale, int type,
	bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rc[4])
{
	return tc_create(TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target, draw_rc,
		NULL);
}

GSTexture* gs_tc_lookup_palette_object(const u32* clut, u16 pal, bool need_gs_texture)
{
	logw(10);
	logp(clut);
	logw(pal);
	logw(need_gs_texture);
	return stub_n(4) == 0 ? NULL : tex((int)stub_n(NTEX));
}

static void tc_invalidate(int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only, const void* keep)
{
	logw(11);
	logw((u32)type);
	logw(bp);
	logw(write_psm);
	logw(write_fbmsk);
	logw(dirty_only);
	logp(keep);
}

void gs_tc_invalidate_video_mem_type(int type, u32 bp)
{
	tc_invalidate(type, bp, PSMCT32, 0, false, NULL);
}

void gs_tc_invalidate_temporary_source(void)
{
	logw(12);
}

void gs_tc_target_scale_rt_alpha(gs_tc_target* t)
{
	logw(13);
	logp(t);
	logw(t->m_rt_alpha_scale | ((u32)t->m_alpha_min << 8) | ((u32)t->m_alpha_max << 20));
	t->m_rt_alpha_scale = true;
}

bool gs_tc_target_resize_texture(gs_tc_target* t, int new_unscaled_width, int new_unscaled_height)
{
	logw(14);
	logp(t);
	logw((u32)new_unscaled_width);
	logw((u32)new_unscaled_height);
	t->m_unscaled_size.x = new_unscaled_width;
	t->m_unscaled_size.y = new_unscaled_height;
	t->m_texture = tex((int)stub_n(NTEX));
	return stub_n(2) != 0;
}

/* (a full dirty list applied: the texture cache's, emptied here) */
void gs_tc_target_apply_dirty(gs_tc_target* t)
{
	logw(22);
	logp(t);
	t->m_dirty.count = 0;
}

void gs_tc_target_update(gs_tc_target* t, bool cannot_scale)
{
	logw(15);
	logp(t);
	logw(cannot_scale);
}

void gs_clut_read32_gpu(gs_clut* c, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	logw(16);
	logp(c);
	log_tex0(TEX0);
	logw((u32)TEXA->U64);
	logw((u32)(TEXA->U64 >> 32));
}

/* (a pure query too: the display's registers) */
static gs_point s_case_res;
gs_point gs_pcrtc_resolution(const gs_pcrtc* p)
{
	(void)p;
	return s_case_res;
}

bool gs_draw_try_alpha_test(const gs_draw_query* q, u32* fm, u32* zm)
{
	logw(18);
	logp(q->prim);
	logp(q->vertex);
	logw(q->vertex_count);
	logw(*fm);
	logw(*zm);
	*fm = stub_n(2) ? 0 : 0xffffffffu;
	*zm = stub_n(2) ? 0 : 0xffffffffu;
	return stub_n(2) != 0;
}

} /* extern "C" */

static void dev_copy_rect(gs_device* dev, gs_texture* sTex, gs_texture* dTex, const gs_recti* r, u32 destX, u32 destY)
{
	logw(19);
	logp(dev);
	logp(sTex);
	logp(dTex);
	logw((u32)r->x);
	logw((u32)r->y);
	logw((u32)r->z);
	logw((u32)r->w);
	logw(destX);
	logw(destY);
}

static void log_rectf(const gs_rectf* r)
{
	logfl(r->x);
	logfl(r->y);
	logfl(r->z);
	logfl(r->w);
}

static void dev_stretch_rect(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, int shader, bool linear)
{
	logw(20);
	logp(dev);
	logp(sTex);
	log_rectf(sRect);
	logp(dTex);
	log_rectf(dRect);
	logw((u32)shader);
	logw(linear);
}

static void dev_stretch_rect_mask(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, bool red, bool green, bool blue, bool alpha, int shader)
{
	logw(21);
	logp(dev);
	logp(sTex);
	log_rectf(sRect);
	logp(dTex);
	log_rectf(dRect);
	logw(red | (green << 1) | (blue << 2) | (alpha << 3));
	logw((u32)shader);
}

/* The reference's texture cache, on the same stand-ins */
GSTCTarget* GSTextureCache::LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used,
	u32 fbmask, bool is_frame, bool preload, bool preserve_rgb, bool preserve_alpha, const GSVector4i draw_rc,
	bool is_shuffle, bool possible_clear, bool preserve_scale, const Target* keep, const Target* in_use)
{
	return static_cast<GSTCTarget*>(tc_lookup(&TEX0, size.x, size.y, scale, type, used, fbmask, is_frame, preload,
		preserve_rgb, preserve_alpha, draw_rc.v, is_shuffle, possible_clear, preserve_scale, keep, in_use));
}

GSTCTarget* GSTextureCache::CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size,
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target,
	const GSVector4i draw_rc, GSTCSource* src)
{
	gs_point s, v;
	s.x = size.x;
	s.y = size.y;
	v.x = valid_size.x;
	v.y = valid_size.y;
	return static_cast<GSTCTarget*>(tc_create(&TEX0, s, v, scale, type, used, fbmask, is_frame, preload,
		preserve_target, draw_rc.v, src));
}

GSTexture* GSTextureCache::LookupPaletteObject(const u32* clut, u16 pal, bool need_gs_texture)
{
	return gs_tc_lookup_palette_object(clut, pal, need_gs_texture);
}

void GSTextureCache::InvalidateVideoMemType(int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only,
	const Target* keep)
{
	tc_invalidate(type, bp, write_psm, write_fbmsk, dirty_only, keep);
}

void GSTextureCache::InvalidateTemporarySource()
{
	gs_tc_invalidate_temporary_source();
}

bool ref_sw_prim_render(GSRendererHW& r, bool invalidate_tc, bool add_ee_transfer)
{
	return gs_renderer_hw_sw_prim_render(r.AsC(), invalidate_tc, add_ee_transfer);
}

/* --- random states ------------------------------------------------------- */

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

static const u32 s_psms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMCT16, PSMCT16S, PSMT8, PSMT8, PSMT4, PSMT8H,
	PSMZ32, PSMZ24, PSMZ24, PSMZ16, PSMZ16S, PSMZ16S, 0x3f};
/* the blocks the fixes look for, and some near them */
static u32 s_blocks[48];
static u32 s_nblocks;
static const u32 s_tbps[] = {0x1400, 0x0, 0xe00, 0x3e00, 0x3d80, 0x2e80, 0x2d80, 0x1c00, 0x2bc0, 0x200, 0x1ff, 0x201,
	0x1180, 0x1a40, 0x2300, 0x2c97, 0x2ace, 0x3d0, 0x2448, 0x1000, 0x1001, 0x3980, 0x2800, 0x1d00, 0x1d01, 0x2a00,
	0x1500, 0x0e00, 0x3000, 0x3c20, 0xfff, 0x1234};
static const u32 s_fbmsks[] = {0, 0, 0xFFFFFF, 0xFF000000, 0x00FFFFFF, 0xFFFFFFFF, 0xFF000001, 0x12345678};
static const u32 s_fbws[] = {1, 2, 3, 4, 5, 6, 8, 8, 10, 10, 16, 20, 63};
static const float s_vtf[] = {0.0f, 0.0f, 64.0f, 448.0f, 512.0f, 256.0f, 224.0f, 16.0f, 640.0f, 1.0f, 63.5f, 447.0f};

static u32 rnd_block(void)
{
	return rnd_n(4) ? s_blocks[rnd_n(s_nblocks)] : (rnd_n(0x200) << 5);
}

static void rnd_ctx_regs(GIFRegTEX0* TEX0, GIFRegFRAME* FRAME, GIFRegZBUF* ZBUF, GIFRegTEST* TEST, GIFRegCLAMP* CLAMP)
{
	TEX0->U64 = ((u64)rnd() << 32) | rnd();
	TEX0->TBP0 = rnd_n(4) ? PICK(s_tbps) : rnd_n(0x4000);
	TEX0->TBW = rnd_n(3) ? PICK(s_fbws) : rnd_n(64);
	TEX0->PSM = PICK(s_psms);
	if (rnd_n(3) == 0)
	{
		TEX0->TW = 3;
		TEX0->TH = 3;
	}
	FRAME->U64 = 0;
	FRAME->FBP = rnd_block() >> 5;
	FRAME->FBW = PICK(s_fbws);
	FRAME->PSM = PICK(s_psms);
	FRAME->FBMSK = PICK(s_fbmsks);
	ZBUF->U64 = ((u64)rnd() << 32) | rnd();
	ZBUF->ZBP = rnd_n(3) ? rnd_block() >> 5 : (((FRAME->FBP << 5) + 0x700) >> 5);
	ZBUF->PSM = PICK(s_psms);
	ZBUF->ZMSK = rnd_n(2);
	TEST->U64 = ((u64)rnd() << 32) | rnd();
	if (rnd_n(2))
	{
		TEST->ATE = 1;
		TEST->ATST = ATST_NEVER;
		TEST->AFAIL = AFAIL_FB_ONLY;
	}
	CLAMP->U64 = ((u64)rnd() << 32) | rnd();
	if (rnd_n(2))
	{
		CLAMP->WMS = CLAMP_REGION_CLAMP;
		CLAMP->WMT = CLAMP_REGION_CLAMP;
	}
}

static void rnd_v4f(void* p, bool small)
{
	float* f = static_cast<float*>(p);
	int i;
	for (i = 0; i < 4; i++)
		f[i] = small ? PICK(s_vtf) : (float)rnd_n(2048);
}

static void rnd_state(void)
{
	gs_state* gs = &s_r->gs;
	gs_hw_state* hw = &s_r->hw;
	gs_recti* rr = reinterpret_cast<gs_recti*>(&gs->m_r);
	int i;

	/* the renderer: zero but for what the fixes read */
	memset(static_cast<void*>(s_r), 0, sizeof(*s_r));
	gs->m_env.PRIM.U64 = ((u64)rnd() << 32) | rnd();
	gs->m_env.PRIM.PRIM = rnd_n(2) ? GS_SPRITE : rnd_n(8);
	gs->PRIM = &gs->m_env.PRIM;
	gs->m_draw_env = &gs->m_env;
	for (i = 0; i < 2; i++)
	{
		GSDrawingContext* c = &gs->m_env.CTXT[i];
		rnd_ctx_regs(&c->TEX0, &c->FRAME, &c->ZBUF, &c->TEST, &c->CLAMP);
		c->XYOFFSET.U64 = 0;
		c->XYOFFSET.OFX = rnd_n(0x10000);
		c->XYOFFSET.OFY = rnd_n(0x10000);
		c->FRAME.FBW = rnd_n(2) ? rnd_n(6) : PICK(s_fbws);
		if (rnd_n(2))
			c->TEX0.TBW = 1;
		c->scissor.in = GSVector4i(rnd_n(64), rnd_n(64), rnd_n(1024), rnd_n(1024));
	}
	gs->m_context = &gs->m_env.CTXT[rnd_n(2)];
	gs->m_env.TEXA.U64 = ((u64)rnd() << 32) | rnd();
	gs->m_env.BITBLTBUF.U64 = ((u64)rnd() << 32) | rnd();
	if (rnd_n(2))
	{
		gs->m_env.BITBLTBUF.SPSM = PSMCT32;
		gs->m_env.BITBLTBUF.DPSM = PSMCT32;
	}
	gs->m_env.TRXREG.U64 = 0;
	gs->m_env.TRXREG.RRW = rnd_n(3) ? 32 : rnd_n(64);
	gs->m_env.TRXREG.RRH = rnd_n(3) ? 16 : rnd_n(64);

	rnd_ctx_regs(&hw->m_cached_ctx.TEX0, &hw->m_cached_ctx.FRAME, &hw->m_cached_ctx.ZBUF, &hw->m_cached_ctx.TEST,
		&hw->m_cached_ctx.CLAMP);
	if (rnd_n(4) == 0)
		hw->m_cached_ctx.TEX0.TBP0 = hw->m_cached_ctx.FRAME.FBP << 5;
	if (rnd_n(4) == 0)
		hw->m_cached_ctx.FRAME.FBW = hw->m_cached_ctx.TEX0.TBW / 2;
	if (rnd_n(4) == 0)
	{
		/* the next draw reads this one */
		GSDrawingContext* n = &gs->m_env.CTXT[gs->m_env.PRIM.CTXT];
		n->TEX0.TBP0 = hw->m_cached_ctx.FRAME.FBP << 5;
		n->TEX0.PSM = PSMT8H;
	}
	if (rnd_n(4) == 0)
		hw->m_cached_ctx.FRAME.PSM = hw->m_cached_ctx.TEX0.PSM;

	rnd_v4f(&gs->m_vt.m_min.p, rnd_n(2));
	rnd_v4f(&gs->m_vt.m_max.p, rnd_n(2));
	rnd_v4f(&gs->m_vt.m_max.t, rnd_n(2));
	if (rnd_n(3) == 0)
	{
		gs->m_vt.m_max.t.x = 64.0f;
		gs->m_vt.m_max.t.y = 448.0f;
	}
	if (rnd_n(3) == 0)
		gs->m_vt.m_max.p.y = rnd_n(2) ? 512.0f : 448.0f;

	switch (rnd_n(4))
	{
		case 0: *rr = gs_recti{0, 0, 16, 16}; break;
		case 1: *rr = gs_recti{0, 0, 64, 64}; break;
		default:
			rr->x = (int)rnd_n(64);
			rr->y = (int)rnd_n(64);
			rr->z = (int)rnd_n(1024);
			rr->w = (int)rnd_n(1024);
	}

	/* vertices: stripes 32 pixels wide some of the time */
	{
		const bool stripes = rnd_n(2);
		for (i = 0; i < NVTX; i++)
		{
			u32* w = reinterpret_cast<u32*>(&s_vtx[i]);
			int k;
			for (k = 0; k < 8; k++)
				w[k] = rnd();
			if (stripes && (i & 1))
				s_vtx[i].XYZ.X = (u16)(s_vtx[i - 1].XYZ.X + 512 + (int)rnd_n(16) - 8);
			if (rnd_n(4) == 0)
				s_vtx[i].XYZ.Z = 0;
		}
		for (i = 0; i < NVTX; i++)
			s_idx[i] = (u16)rnd();
	}
	gs->m_vertex.buff = s_vtx;
	gs->m_vertex.head = rnd_n(8);
	gs->m_vertex.tail = rnd_n(3) ? rnd_n(41) : 2;
	gs->m_vertex.next = rnd_n(3) ? rnd_n(NVTX + 1) : 2;
	gs->m_index.buff = s_idx;
	gs->m_index.tail = rnd_n(2) ? 32 : rnd_n(NVTX);
	reinterpret_cast<gs_state_mem*>(&gs->m_mem)->m_clut.m_c.buff32 = s_clut;

	hw->m_skip = rnd_n(2) ? 0 : (int)rnd_n(6);
	hw->m_skip_offset = (int)rnd_n(4);

	/* textures, targets, sources */
	memset(s_tex, 0, sizeof(s_tex));
	for (i = 0; i < NTEX; i++)
	{
		s_tex[i].m_size.x = (int)rnd_n(1024) + 1;
		s_tex[i].m_size.y = (int)rnd_n(1024) + 1;
		s_tex[i].m_state = static_cast<GSTextureState>(rnd_n(3));
		s_tex[i].m_clear_value.color = rnd();
	}
	for (i = 0; i < NTGT; i++)
	{
		gs_tc_target* t = &s_tgt[i];
		memset(static_cast<void*>(t), 0, sizeof(*t));
		gs_dirty_rect_list_init(&t->m_dirty);
		t->m_dirty.count = rnd_n(4);
		t->m_texture = tex((int)rnd_n(NTEX));
		t->m_TEX0.U64 = ((u64)rnd() << 32) | rnd();
		t->m_unscaled_size.x = (int)rnd_n(1024) + 1;
		t->m_unscaled_size.y = (int)rnd_n(1024) + 1;
		t->m_scale = rnd_n(2) ? 1.0f : 2.5f;
		t->m_type = (int)rnd_n(2);
		t->m_alpha_max = (int)rnd_n(256);
		t->m_alpha_min = (int)rnd_n(256);
		t->m_alpha_range = rnd_n(2);
		t->m_rt_alpha_scale = rnd_n(2);
		if (rnd_n(4))
			t->m_valid = GSVector4i(0, 0, (int)rnd_n(1024), (int)rnd_n(1024));
		if (rnd_n(2))
			t->m_drawn_since_read = GSVector4i(0, 0, (int)rnd_n(1024), (int)rnd_n(1024));
	}
	memset(static_cast<void*>(s_src), 0, sizeof(GSTCSource) * NSRC);
	for (i = 0; i < NSRC; i++)
	{
		s_src[i].m_texture = tex((int)rnd_n(NTEX));
		s_src[i].m_from_target = rnd_n(2) ? &s_tgt[rnd_n(NTGT)] : nullptr;
	}
	memset(&s_conf, 0, sizeof(s_conf));

	gs_state_n = (int)rnd_n(3);
}

/* --- one side's run ------------------------------------------------------ */

enum Kind
{
	KIND_GSC,
	KIND_OI,
	KIND_MV,
	KIND_BAD_FRAME
};

struct Case
{
	Kind kind;
	EmuGSOptions first, second;
	GSTexture* rt;
	GSTexture* ds;
	GSTCSource* src;
	int skip;
};

struct Result
{
	bool ret;
	int skip;
	bool gsc, oi, mv;
	std::vector<u32> log;
	Snapshot after;
};


/* --- states a fix looks for ---------------------------------------------- */

/* Mostly the state the fix picked by the config looks for (one of its
 * cases, by the table's order), so every branch is reached; then one
 * register of it sometimes put back to random, for the edges. */
#define CC (s_r->hw.m_cached_ctx)
#define GS (s_r->gs)
static void set_fbp(u32 block) { CC.FRAME.FBP = block >> 5; }
static void set_zbp(u32 block) { CC.ZBUF.ZBP = block >> 5; }

static void recipe(Kind kind, int id)
{
	const u32 sub = rnd_n(5);
	GIFRegPRIM* prim = &GS.m_env.PRIM;

	if (kind == KIND_GSC || kind == KIND_BAD_FRAME)
	{
		switch (id)
		{
			case 0: /* Manhunt2 */
				prim->TME = 1; set_fbp(0x3c20); CC.FRAME.PSM = PSMCT32; CC.TEX0.TBP0 = 0x1400; CC.TEX0.PSM = PSMT8;
				break;
			case 1: /* MidnightClub3 */
				prim->TME = 1; { static const u32 fbps[] = {0x1d00, 0x1d20, 0x2a00, 0x2a20, 0x2000}; set_fbp(rnd_n(2) ? PICK(fbps) : 0x1d20 + (rnd_n(0x60) << 5)); } CC.FRAME.PSM = PSMCT32;
				CC.TEX0.PSM = PSMT8H;
				break;
			case 2: /* SacredBlaze */
			{
				static const u32 fbps[] = {0x2680, 0x26c0, 0x2780, 0x2880, 0x2a80};
				static const u32 tbps[] = {0x0, 0xe00, 0x3e00};
				static const u32 tbps_off[] = {0x1000, 0x1001, 0x0fff, 0x2000};
				set_fbp(PICK(fbps)); CC.TEX0.PSM = PSMCT32; CC.FRAME.FBW = rnd_n(4);
				prim->TME = rnd_n(2); CC.TEX0.TBP0 = (!prim->TME && rnd_n(2)) ? PICK(tbps_off) : PICK(tbps);
				break;
			}
			case 3: /* SandGrainGames */
			{
				GSDrawingContext* n = &GS.m_env.CTXT[prim->CTXT];
				prim->PRIM = GS_SPRITE; prim->TME = 1; CC.FRAME.PSM = PSMCT16S; CC.TEX0.PSM = PSMZ16S;
				n->TEX0.TBP0 = CC.FRAME.FBP << 5; n->TEX0.PSM = PSMT8H;
				break;
			}
			case 4: /* Simple2000Vol114 */
			{
				static const u32 tbps[] = {0x2c97, 0x2ace, 0x03d0, 0x2448};
				CC.FRAME.FBMSK = 0;
				if (sub & 1) { prim->TME = 0; set_fbp(0x1500); CC.TEX0.TBP0 = PICK(tbps); }
				else { prim->TME = 1; set_fbp(0x0e00); CC.TEX0.TBP0 = 0x1000; }
				break;
			}
			case 5: /* DTGames */
				prim->TME = 1; CC.FRAME.PSM = PSMCT32; CC.TEX0.TBP0 = CC.FRAME.FBP << 5;
				CC.TEX0.PSM = rnd_n(4) ? PSMCT16 : PSMCT32;
				CC.TEST.ATE = 1; CC.TEST.ATST = ATST_NEVER; CC.TEST.AFAIL = AFAIL_FB_ONLY; CC.FRAME.FBMSK = 0xFFFFFF;
				break;
			case 6: /* TalesOfLegendia */
				switch (sub)
				{
					case 0: prim->TME = 1; set_fbp(rnd_n(2) ? 0x3f80 : 0x3fa0); CC.FRAME.PSM = PSMCT32; CC.TEX0.PSM = PSMT8; break;
					case 1: prim->TME = 1; set_fbp(0x3800); CC.FRAME.PSM = PSMCT32; CC.TEX0.PSM = PSMZ32; break;
					case 2: prim->TME = 1; set_fbp(0x20 << rnd_n(9)); CC.FRAME.PSM = PSMCT32; CC.TEX0.TBP0 = 0x3d80; break;
					case 3: prim->TME = 1; set_fbp(0x1c00); CC.TEX0.TBP0 = rnd_n(2) ? 0x2e80 : 0x2d80; CC.TEX0.PSM = 0; CC.FRAME.FBMSK = 0xff000000; break;
					default: prim->TME = 0; set_fbp(0x2a00); CC.TEX0.TBP0 = 0x1c00; CC.TEX0.PSM = 0; CC.FRAME.FBMSK = 0x00FFFFFF; break;
				}
				break;
			case 7: /* TalesofSymphonia */
				prim->TME = 1;
				if (sub & 1)
				{
					static const u32 tbps[] = {0x2bc0, 0x200, 0x201, 0x1ff, 0};
					CC.FRAME.PSM = PSMCT32; CC.TEX0.TBP0 = rnd_n(2) ? PICK(tbps) : rnd_n(0x202);
					CC.FRAME.FBMSK = rnd_n(2) ? 0xFF000000 : 0x00FFFFFF;
				}
				else
				{
					static const u32 tbps[] = {0x1180, 0x1a40, 0x2300};
					static const u32 masks[] = {0xFF000000, 0xFEFFFFFF, 0xFF000001, 0xFFFFFFFF};
					CC.TEX0.TBP0 = PICK(tbps); CC.FRAME.FBMSK = rnd_n(2) ? PICK(masks) : 0xFF000000 + rnd_n(0x1000000);
				}
				break;
			case 8: /* UrbanReign */
				prim->TME = 1;
				if (sub & 1) { set_fbp(0); CC.TEX0.TBP0 = 0x3980; CC.FRAME.PSM = PSMCT32; CC.TEX0.PSM = PSMCT32; CC.FRAME.FBMSK = 0; }
				else
				{
					CC.FRAME.PSM = PSMCT32; CC.TEX0.PSM = PSMCT32; CC.TEX0.TBW = 2 * (1 + rnd_n(30)); CC.FRAME.FBW = CC.TEX0.TBW / 2;
					CC.CLAMP.WMS = CLAMP_REGION_CLAMP; CC.CLAMP.WMT = CLAMP_REGION_CLAMP;
					GS.m_vt.m_max.t = GSVector4(64.0f, 448.0f, rnd_n(3) ? 1.0f : 0.0f, rnd_n(3) ? 2.0f : 0.0f);
				}
				break;
			case 9: /* BlueTongueGames */
				if (sub < 2)
				{
					prim->TME = 1; CC.TEX0.TW = 3; CC.TEX0.TH = 3; CC.TEX0.PSM = 0; CC.FRAME.FBMSK = 0x00FFFFFF; CC.FRAME.FBW = 8;
					GS.m_vertex.tail = 37 + rnd_n(4);
					/* the vertex past the last off the stripes, some of the time */
					if (rnd_n(2))
						s_vtx[GS.m_vertex.tail].XYZ.X = s_vtx[GS.m_vertex.tail - 1].XYZ.X;
				}
				else if (sub < 4)
				{
					static const u32 psms[] = {PSMCT16S, PSMCT32, PSMCT24, PSMCT16};
					GS.m_context->FRAME.PSM = PICK(psms); GS.m_context->FRAME.FBW = rnd_n(7);
				}
				else
				{
					GS.m_context->FRAME.FBW = 8; GS.m_context->FRAME.PSM = PSMCT16; GS.m_index.tail = 32; prim->TME = 1;
					GS.m_context->TEX0.TBW = 1;
				}
				break;
			case 10: /* Battlefield2 */
				set_fbp(0x2000 + (rnd_n(0x40) << 5)); set_zbp((CC.FRAME.FBP << 5) + 0x700);
				break;
			case 11: /* NFSUndercover */
				prim->TME = 1; CC.FRAME.PSM = PSMCT16S; CC.FRAME.FBMSK = 1 + rnd_n(100); CC.FRAME.FBW = 10; CC.TEX0.TBW = 1;
				CC.TEX0.TBP0 = 0x2800; CC.TEX0.PSM = PSMZ16S;
				break;
			case 12: /* MetalGearSolid3 */
				prim->TME = 1; CC.FRAME.PSM = PSMZ24; CC.TEX0.PSM = PSMZ24; CC.ZBUF.ZMSK = rnd_n(2); CC.TEST.ATE = rnd_n(4) != 0;
				break;
			case 13: /* GiTS */
				prim->TME = 1; set_fbp(0x3000); CC.FRAME.PSM = PSMCT32; CC.TEX0.PSM = PSMT8;
				break;
			case 14: /* BigMuthaTruckers */
				prim->TME = 1; CC.FRAME.FBW = 10; CC.TEX0.TBW = 10; CC.TEX0.PSM = PSMCT16;
				if (sub & 1) { GS.m_vt.m_max.p.y = 512.0f; set_fbp(gs_psm_end_block(0xa00, 10, PSMCT32, 640, 256) + 1); }
				else { GS.m_vt.m_max.p.y = 448.0f; set_fbp(gs_psm_end_block(0xa00, 10, PSMCT32, 640, 224) + 1); }
				GS.m_vt.m_min.p.y = 0.0f;
				break;
			default: /* UltramanFightingEvolution */
				prim->TME = 1; set_fbp(0x2a00); CC.FRAME.PSM = PSMZ24; CC.TEX0.TBP0 = 0x1c00; CC.TEX0.PSM = PSMZ24;
				break;
		}
	}
	else if (kind == KIND_OI)
	{
		switch (id)
		{
			case 0: /* DBZBTGames */
			{
				static const gs_recti rects[] = {{0, 0, 16, 16}, {0, 0, 64, 64}, {0, 0, 16, 64}, {0, 0, 64, 16},
					{1, 0, 16, 16}, {0, 1, 64, 64}, {0, 0, 16, 17}, {0, 0, 65, 64}, {0, 0, 17, 16}, {0, 0, 64, 63}};
				*reinterpret_cast<gs_recti*>(&GS.m_r) = rnd_n(3) ? rects[rnd_n(2)] : PICK(rects);
			}
				break;
			case 1: /* RozenMaidenGebetGarden */
				prim->TME = 0;
				if (sub & 1) { set_fbp(0x08c0); set_zbp(0x1a40); }
				else { set_fbp(0); set_zbp(0x1180); }
				break;
			case 2: /* SonicUnleashed */
			{
				static const u32 p16[] = {PSMCT16, PSMCT16S, PSMZ16, PSMZ16S};
				prim->TME = 1; CC.TEX0.PSM = PICK(p16); CC.FRAME.PSM = PICK(p16);
				if (sub & 1) CC.FRAME.FBW = 16; else CC.TEX0.TBW = 16;
				break;
			}
			case 3: /* ArTonelico2 */
				GS.m_vertex.next = 2; prim->TME = 0; CC.FRAME.FBW = 10; s_vtx[0].XYZ.Z = 0; CC.TEST.ZTST = ZTST_ALWAYS;
				break;
			default: /* Battlefield2 */
				prim->TME = 1;
				if (sub & 1) { set_fbp(0); CC.TEX0.TBP0 = 0x1000; }
				else
				{
					static const u32 tbps[] = {0x1cff, 0x1d00, 0x1d01, 0x0fff, 0x1000, 0x1001};
					static const u32 fbps[] = {0, 0xd00, 0xd20, 0x20};
					set_fbp(rnd_n(2) ? PICK(fbps) : rnd_n(0x70) << 5);
					CC.TEX0.TBP0 = rnd_n(2) ? PICK(tbps) : rnd_n(0x1d02);
				}
				break;
		}
	}
	else
	{
		GS.m_env.TRXREG.RRW = 32; GS.m_env.TRXREG.RRH = 16;
		GS.m_env.BITBLTBUF.SPSM = PSMCT32; GS.m_env.BITBLTBUF.DPSM = PSMCT32;
	}

	/* one register back to random, sometimes */
	switch (rnd_n(12))
	{
		case 0: prim->TME ^= 1; break;
		case 1: CC.FRAME.FBP = rnd_n(0x200); break;
		case 2: CC.FRAME.PSM = PICK(s_psms); break;
		case 3: CC.TEX0.TBP0 = rnd_n(0x4000); break;
		case 4: CC.TEX0.PSM = PICK(s_psms); break;
		case 5: CC.FRAME.FBMSK = rnd(); break;
		case 6: CC.FRAME.FBW = rnd_n(64); break;
		case 7: CC.TEX0.TBW = rnd_n(64); break;
		case 8: CC.ZBUF.ZBP = rnd_n(0x200); break;
		default: break;
	}
}
#undef CC
#undef GS

static void config(EmuGSOptions* o, Kind kind)
{
	*o = GSConfig;
	o->UpscaleMultiplier = rnd_n(2) ? 1.0f : 2.0f;
	o->UserHacks_DisableRenderFixes = rnd_n(8) == 0;
	o->PreloadFrameWithGSData = rnd_n(2);
	o->GetSkipCountFunctionId = (s16)(rnd_n(10) ? (int)rnd_n(16) : (int)rnd_n(20) - 2);
	o->BeforeDrawFunctionId = (s16)(rnd_n(10) ? (int)rnd_n(5) : (int)rnd_n(9) - 2);
	o->MoveHandlerFunctionId = (s16)(rnd_n(4) ? 0 : (int)rnd_n(4) - 2);
	o->SkipDrawStart = (int)rnd_n(4);
	o->SkipDrawEnd = rnd_n(2) ? 0 : (int)rnd_n(5);
	(void)kind;
}

static void run(const Case& c, int seed, bool reference, Result* out)
{
	s_log.clear();
	s_stub_rng = 0x2545f4914f6cdd1dull ^ ((u64)seed << 1);
	out->skip = c.skip;
	out->ret = false;

	GSConfig = c.first;
	if (reference)
	{
		GSRendererHW* r = static_cast<GSRendererHW*>(reinterpret_cast<gs_state*>(s_r));
		ref_gsc = nullptr;
		ref_oi = nullptr;
		ref_mv = nullptr;
		r->UpdateRenderFixes();
		GSConfig = c.second;
		r->UpdateRenderFixes();
		out->gsc = ref_gsc != nullptr;
		out->oi = ref_oi != nullptr;
		out->mv = ref_mv != nullptr;
		switch (c.kind)
		{
			case KIND_GSC: if (ref_gsc) out->ret = ref_gsc(*r, out->skip); break;
			case KIND_OI: if (ref_oi) out->ret = ref_oi(*r, c.rt, c.ds, c.src); break;
			case KIND_MV: if (ref_mv) out->ret = ref_mv(*r); break;
			case KIND_BAD_FRAME: out->ret = r->IsBadFrame(); break;
		}
	}
	else
	{
		gs_hw_state* hw = &s_r->hw;
		hw->m_gsc = NULL;
		hw->m_oi = NULL;
		hw->m_mv = NULL;
		gs_renderer_hw_update_render_fixes(s_r);
		GSConfig = c.second;
		gs_renderer_hw_update_render_fixes(s_r);
		out->gsc = hw->m_gsc != NULL;
		out->oi = hw->m_oi != NULL;
		out->mv = hw->m_mv != NULL;
		switch (c.kind)
		{
			case KIND_GSC: if (hw->m_gsc) out->ret = hw->m_gsc(s_r, &out->skip); break;
			case KIND_OI: if (hw->m_oi) out->ret = hw->m_oi(s_r, c.rt, c.ds, c.src); break;
			case KIND_MV: if (hw->m_mv) out->ret = hw->m_mv(s_r); break;
			case KIND_BAD_FRAME: out->ret = gs_renderer_hw_is_bad_frame(s_r); break;
		}
		/* (the reference keeps its picks outside the renderer) */
		hw->m_gsc = NULL;
		hw->m_oi = NULL;
		hw->m_mv = NULL;
	}
	out->log = s_log;
	snap(out->after);
}

static void names(void)
{
	static const char* const extra[] = {"", "GSC_", "OI_", "MV_", "GSC_GiTSx", "GSC_Manhunt", "MV_Growlanse",
		"OI_DBZBTGames ", "gsc_gits"};
	size_t i;
	for (i = 0; i < sizeof(GSHwHack::s_get_skip_count_functions) / sizeof(GSHwHack::s_get_skip_count_functions[0]); i++)
	{
		const char* s = GSHwHack::s_get_skip_count_functions[i].name;
		CHECK(GSLookupGetSkipCountFunctionId(s, strlen(s)) == ref_GSLookupGetSkipCountFunctionId(s, strlen(s)) &&
				  GSLookupGetSkipCountFunctionId(s, strlen(s)) == (s16)i,
			"skip count fix names", (int)i);
		CHECK(GSLookupGetSkipCountFunctionId(s, strlen(s) - 1) == -1, "skip count fix name prefixes", (int)i);
	}
	for (i = 0; i < sizeof(GSHwHack::s_before_draw_functions) / sizeof(GSHwHack::s_before_draw_functions[0]); i++)
	{
		const char* s = GSHwHack::s_before_draw_functions[i].name;
		CHECK(GSLookupBeforeDrawFunctionId(s, strlen(s)) == (s16)i, "before draw fix names", (int)i);
		CHECK(GSLookupBeforeDrawFunctionId(s, strlen(s) - 1) == -1, "before draw fix name prefixes", (int)i);
	}
	for (i = 0; i < sizeof(GSHwHack::s_move_handler_functions) / sizeof(GSHwHack::s_move_handler_functions[0]); i++)
	{
		const char* s = GSHwHack::s_move_handler_functions[i].name;
		CHECK(GSLookupMoveHandlerFunctionId(s, strlen(s)) == (s16)i, "move fix names", (int)i);
	}
	for (i = 0; i < sizeof(extra) / sizeof(extra[0]); i++)
	{
		const char* s = extra[i];
		CHECK(GSLookupGetSkipCountFunctionId(s, strlen(s)) == ref_GSLookupGetSkipCountFunctionId(s, strlen(s)) &&
				  GSLookupBeforeDrawFunctionId(s, strlen(s)) == ref_GSLookupBeforeDrawFunctionId(s, strlen(s)) &&
				  GSLookupMoveHandlerFunctionId(s, strlen(s)) == ref_GSLookupMoveHandlerFunctionId(s, strlen(s)),
			"names that are no fix", (int)i);
	}
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 200000;
	static gs_device_ops ops;
	static gs_device dev;
	unsigned long calls[4] = {0, 0, 0, 0};
	unsigned long hits = 0;
	int i;

	gs_tables_init();
	gs_psm_init();
	gs_util_init();

	ops.copy_rect = dev_copy_rect;
	ops.stretch_rect = dev_stretch_rect;
	ops.stretch_rect_mask = dev_stretch_rect_mask;
	dev.m_ops = &ops;
	g_gs_device_c = &dev;

	s_r = static_cast<gs_renderer_hw*>(memalign_alloc(64, sizeof(gs_renderer_hw)));
	s_src = static_cast<GSTCSource*>(memalign_alloc(64, sizeof(GSTCSource) * NSRC));
	if (!s_r || !s_src)
		return 1;

	/* the blocks the fixes compare against, and their neighbours */
	{
		static const u32 base[] = {0x3000, 0x3c20, 0x2680, 0x26c0, 0x2780, 0x2880, 0x2a80, 0x1d00, 0x1d20, 0x2a00,
			0x2a20, 0x1600, 0x3260, 0x3f80, 0x3fa0, 0x3800, 0x1c00, 0x1500, 0x0e00, 0x0000, 0x08c0, 0x1180, 0x2000,
			0x2700, 0x0d00, 0x0d20, 0x1000, 0x1a40, 0x0020, 0x1fe0, 0x2020};
		size_t k;
		for (k = 0; k < sizeof(base) / sizeof(base[0]); k++)
			s_blocks[s_nblocks++] = base[k];
		s_blocks[s_nblocks++] = gs_psm_end_block(0xa00, 10, PSMCT32, 640, 256) + 1;
		s_blocks[s_nblocks++] = gs_psm_end_block(0xa00, 10, PSMCT32, 640, 224) + 1;
	}

	names();

	for (i = 0; i < n; i++)
	{
		Case c;
		Result a, b;
		Snapshot before;

		rnd_state();
		{
			static const float scales[] = {1.0f, 2.0f, 1.5f, 3.0f};
			s_case_scale = PICK(scales);
			s_case_size.x = (int)rnd_n(1024) + 1;
			s_case_size.y = (int)rnd_n(1024) + 1;
			static const int res[][2] = {{640, 448}, {512, 448}, {640, 512}, {320, 240}, {513, 7}};
			const u32 k = rnd_n(5);
			s_case_res.x = res[k][0];
			s_case_res.y = res[k][1];
		}
		c.kind = static_cast<Kind>(rnd_n(4));
		config(&c.first, c.kind);
		config(&c.second, c.kind);
		if (i == 0)
		{
			/* the move fix's first: what it starts from */
			c.kind = KIND_MV;
			c.second.UserHacks_DisableRenderFixes = 0;
			c.second.MoveHandlerFunctionId = 0;
			gs_state_n = 0;
		}
		if (rnd_n(4) != 0 || i == 0)
			recipe(c.kind, c.kind == KIND_OI ? c.second.BeforeDrawFunctionId : c.second.GetSkipCountFunctionId);
		c.rt = rnd_n(4) ? tex((int)rnd_n(NTEX)) : nullptr;
		c.ds = rnd_n(4) ? tex((int)rnd_n(NTEX)) : nullptr;
		c.src = rnd_n(4) ? &s_src[rnd_n(NSRC)] : nullptr;
		c.skip = rnd_n(2) ? 0 : (int)rnd_n(8);
		snap(before);

		run(c, i, false, &a);
		restore(before);
		run(c, i, true, &b);

		CHECK(a.gsc == b.gsc && a.oi == b.oi && a.mv == b.mv, "the fixes picked", i);
		CHECK(a.ret == b.ret, "what the fix returns", i);
		CHECK(a.skip == b.skip, "the draws to skip", i);
		CHECK(a.log == b.log, "the calls made, in order", i);
		if (a.log != b.log && getenv("GSHWHACK_DUMP") && s_failures == 1)
		{
			size_t k;
			printf("  kind %d, %zu and %zu words:\n", (int)c.kind, a.log.size(), b.log.size());
			for (k = 0; k < a.log.size() || k < b.log.size(); k++)
				printf("   %3zu %08x %08x%s\n", k, k < a.log.size() ? a.log[k] : 0, k < b.log.size() ? b.log[k] : 0,
					(k < a.log.size() && k < b.log.size() && a.log[k] == b.log[k]) ? "" : "  <");
		}
		CHECK(a.after.r == b.after.r, "the renderer after", i);
		CHECK(a.after.vtx == b.after.vtx && a.after.idx == b.after.idx, "the vertices after", i);
		CHECK(a.after.tgt == b.after.tgt, "the targets after", i);
		CHECK(a.after.tex == b.after.tex, "the textures after", i);
		CHECK(a.after.src == b.after.src && a.after.conf == b.after.conf, "the sources and draw after", i);
		calls[c.kind]++;
		if (a.log.size() > 0 || a.ret || a.after.r != before.r)
			hits++;
	}

	printf("gshwhack: %d cases (%lu skip, %lu draw, %lu move, %lu bad frame), %lu did something, %lu checks, %d failures\n",
		n, calls[0], calls[1], calls[2], calls[3], hits, s_checks, s_failures);
	memalign_free(s_src);
	memalign_free(s_r);
	return s_failures ? 1 : 0;
}
