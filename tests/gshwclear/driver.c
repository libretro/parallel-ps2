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
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/HW/GSTCRelayout.h"
#include "GS/Renderers/Common/GSDeviceBase.h"

/* (reference.cpp's, as C sees them; C++ references are pointers) */
void ref_replace_vertices_with_sprite_uv(gs_renderer_hw* r, const gs_recti* rect, const gs_recti* uv_rect,
	const gs_point* size, const gs_recti* scissor);
void ref_replace_vertices_with_sprite(gs_renderer_hw* r, const gs_recti* rect, const gs_point* size);
void ref_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm);
void ref_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm);
bool ref_detect_striped_double_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds);
bool ref_detect_redundant_buffer_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds, u32 fm_mask);
bool ref_detect_double_half_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds);
void ref_clear_gs_local_memory(gs_renderer_hw* r, const gs_offset* off, const gs_recti* rc, u32 vert_color);
bool ref_try_target_clear(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_target* ds, bool preserve_rt_color, bool preserve_depth);
bool ref_write_depth_into_colour_memory(gs_renderer_hw* r, bool no_rt, bool* no_ds);
bool ref_try_gs_mem_clear(gs_renderer_hw* r, bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp,
	bool no_ds, bool preserve_z, bool invalidate_z, u32 ds_end_bp);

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

/* The texture cache: each lookup answers from the case's script, in the
 * order asked, the same for either side; what each asks and invalidates
 * goes into a hash compared after */
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static gs_tc_target s_targets[3];
static u32 rnd(void);
static u32 rnd_n(u32 n);
static u64 rnd64(void);
static const u32 s_fpsm[4];
static int s_script[8]; /* a target's index, or -1 for none */
/* Each side its own copy of the case's targets, and each target a
 * texture of its own (a GSTexture's common part, room for the rest) */
#define HWC_TEX_BYTES 512
static gs_tc_target s_tside[2][3];
static gs_texture* s_tex[2][4];
static int s_cur; /* the side asking: 0 the C, 1 the C++ */
static u32 s_asked;
static u32 s_lookups; /* the hash */
static void hwc_hash(u32 v)
{
	s_lookups = (s_lookups ^ v) * 16777619u;
}
static gs_tc_target* hwc_answer(u32 a, u32 b, u32 c, u32 d)
{
	hwc_hash(a);
	hwc_hash(b);
	hwc_hash(c);
	hwc_hash(d);
	{
		const int k = s_script[s_asked++ & 7];
		return k < 0 ? NULL : &s_tside[s_cur][k];
	}
}
gs_tc_target* gs_tc_target_with_shared_bits(gs_fast_list* const lists[2], u32 BP, u32 PSM)
{
	(void)lists;
	return hwc_answer(1, BP, PSM, 0);
}
gs_tc_target* gs_tc_get_exact_target(gs_fast_list* l, u32 BP, u32 BW, u32 end_bp)
{
	return hwc_answer(2 + (u32)(l - &s_tc.dst[0]), BP, BW, end_bp);
}
/* (the env is the cache's addresses and its download setting, the same
 * on every call: the C builds it once for its invalidates, the C++ once
 * each; which env an invalidate gets is what counts) */
static gs_tc_drop_env s_drop_env;
const gs_tc_drop_env* gs_tc_drop_env_of(gs_tc* tc)
{
	return tc == &s_tc ? &s_drop_env : NULL;
}
void gs_tc_invalidate_type(const gs_tc_drop_env* e, int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only,
	const gs_tc_target* keep)
{
	hwc_hash(e == &s_drop_env ? 11u : 13u);
	hwc_hash(100u + (u32)type);
	hwc_hash(bp);
	hwc_hash(write_psm);
	hwc_hash(write_fbmsk);
	hwc_hash(dirty_only ? 17u : 19u);
	hwc_hash(keep ? 23u : 29u);
}

static gs_tc_invalidate_env s_inv_env;
const gs_tc_invalidate_env* gs_tc_invalidate_env_of(gs_tc* tc)
{
	return tc == &s_tc ? &s_inv_env : NULL;
}
void gs_tc_invalidate_write(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int rect[4], bool target,
	const gs_tc_target* keep, u32 fbmsk)
{
	hwc_hash(e == &s_inv_env ? 31u : 37u);
	hwc_hash(bp);
	hwc_hash(bw);
	hwc_hash(psm);
	hwc_hash((u32)rect[0]);
	hwc_hash((u32)rect[1]);
	hwc_hash((u32)rect[2]);
	hwc_hash((u32)rect[3]);
	hwc_hash(target ? 41u : 43u);
	hwc_hash(keep ? 47u : 53u);
	hwc_hash(fbmsk);
}
void gs_tc_invalidate_contained_targets(const gs_tc_drop_env* e, u32 start_bp, u32 end_bp, u32 write_psm)
{
	hwc_hash(e == &s_drop_env ? 59u : 61u);
	hwc_hash(start_bp);
	hwc_hash(end_bp);
	hwc_hash(write_psm);
}
/* The draw transfer the memory clear queues: the fields it sets */
int gs_state_n;
void gs_state_push_draw_transfer(struct gs_state* st, const gs_upload_queue* q)
{
	const gs_recti* rc = (const gs_recti*)&q->rect;
	(void)st;
	hwc_hash(67u);
	hwc_hash(q->blit.DBP);
	hwc_hash(q->blit.DBW);
	hwc_hash(q->blit.DPSM);
	hwc_hash((u32)rc->x);
	hwc_hash((u32)rc->y);
	hwc_hash((u32)rc->z);
	hwc_hash((u32)rc->w);
	hwc_hash((u32)q->draw);
	hwc_hash(q->zero_clear ? 71u : 73u);
}

/* A target or texture of either side, by its index (-1: neither) */
static u32 hwc_target_id(const gs_tc_target* t)
{
	int k, i;
	for (k = 0; k < 2; k++)
		for (i = 0; i < 3; i++)
			if (t == &s_tside[k][i])
				return 1000u * (u32)k + (u32)i;
	return 0xffffffffu;
}
static u32 hwc_tex_id(const void* t)
{
	int k, i;
	for (k = 0; k < 2; k++)
		for (i = 0; i < 4; i++)
			if (t == (const void*)s_tex[k][i])
				return (u32)i; /* (the same on both sides) */
	return 0xffffffffu;
}
static u32 hwc_fbits(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	return u;
}
gs_tc_target* gs_tc_find_colour_under_depth_write(gs_fast_list* const lists[2], u32 zbp, u32 bw, u32 zpsm, const int r[4])
{
	(void)lists;
	hwc_hash(79u);
	hwc_hash((u32)r[0]);
	hwc_hash((u32)r[1]);
	hwc_hash((u32)r[2]);
	hwc_hash((u32)r[3]);
	return hwc_answer(zbp, bw, zpsm, 83u);
}
static u32 s_widen_ok;
bool gs_tc_widen_target(gs_tc_target* t, int new_width)
{
	hwc_hash(89u);
	hwc_hash(hwc_target_id(t) % 1000u);
	hwc_hash((u32)new_width);
	return (s_widen_ok & 1u) != 0;
}
void gs_tc_target_update_validity(gs_tc_target* t, const int r[4], bool can_resize)
{
	hwc_hash(97u);
	hwc_hash(hwc_target_id(t) % 1000u);
	hwc_hash((u32)r[0]);
	hwc_hash((u32)r[1]);
	hwc_hash((u32)r[2]);
	hwc_hash((u32)r[3]);
	hwc_hash(can_resize ? 101u : 103u);
}
/* The device: a render target made (the fill texel), stretched, recycled */
static gs_device s_dev;
static struct gs_device_ops s_dev_ops;
gs_device* g_gs_device_c = &s_dev;
static int s_rt_fail;
static u32 s_fills; /* fill texels made: the depth write reaching the GPU */
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	s_fills++;
	hwc_hash(dev == &s_dev ? 107u : 109u);
	hwc_hash((u32)w);
	hwc_hash((u32)h);
	hwc_hash(format);
	hwc_hash(clear ? 113u : 127u);
	if (s_rt_fail)
		return NULL;
	memset(s_tex[s_cur][3], 0, HWC_TEX_BYTES);
	return s_tex[s_cur][3];
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	hwc_hash(dev == &s_dev ? 131u : 137u);
	hwc_hash(hwc_tex_id(t));
	/* the texel's clear, as the fill set it */
	if (t)
	{
		hwc_hash(t->m_state);
		hwc_hash(t->m_clear_value.color);
	}
}
static void hwc_stretch_rect_mask(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex,
	const gs_rectf* dRect, bool red, bool green, bool blue, bool alpha, int shader)
{
	hwc_hash(dev == &s_dev ? 139u : 149u);
	hwc_hash(hwc_tex_id(sTex));
	hwc_hash(hwc_fbits(sRect->x));
	hwc_hash(hwc_fbits(sRect->y));
	hwc_hash(hwc_fbits(sRect->z));
	hwc_hash(hwc_fbits(sRect->w));
	hwc_hash(hwc_tex_id(dTex));
	hwc_hash(hwc_fbits(dRect->x));
	hwc_hash(hwc_fbits(dRect->y));
	hwc_hash(hwc_fbits(dRect->z));
	hwc_hash(hwc_fbits(dRect->w));
	hwc_hash((red ? 1u : 0u) | (green ? 2u : 0u) | (blue ? 4u : 0u) | (alpha ? 8u : 0u));
	hwc_hash((u32)shader);
}

/* Both sides' copies of the case's targets, and their textures */
static void sides_from_targets(void)
{
	int k, i;
	for (k = 0; k < 2; k++)
	{
		for (i = 0; i < 4; i++)
		{
			memset(s_tex[k][i], 0, HWC_TEX_BYTES);
			if (i < 3)
			{
				s_tex[k][i]->m_format = (u8)((rnd_n(8) == 0) ? GS_TEX_DEPTH_STENCIL : GS_TEX_COLOR);
				s_tex[k][i]->m_state  = (u8)rnd_n(3);
			}
		}
		/* (the same draws on both sides) */
		if (k == 1)
			for (i = 0; i < 3; i++)
			{
				s_tex[1][i]->m_format = s_tex[0][i]->m_format;
				s_tex[1][i]->m_state  = s_tex[0][i]->m_state;
			}
		for (i = 0; i < 3; i++)
		{
			s_tside[k][i] = s_targets[i];
			s_tside[k][i].m_texture = (GS_TC_TEX*)s_tex[k][i];
			s_tside[k][i].m_dirty.items = NULL;
		}
	}
}

/* What the targets were left as, and their textures' clears */
static int targets_same(void)
{
	int i;
	for (i = 0; i < 3; i++)
	{
		const gs_tc_target* a = &s_tside[0][i];
		const gs_tc_target* b = &s_tside[1][i];
		const gs_texture* ta  = s_tex[0][i];
		const gs_texture* tb  = s_tex[1][i];
		if (a->m_alpha_max != b->m_alpha_max || a->m_alpha_min != b->m_alpha_min || a->m_alpha_range != b->m_alpha_range
			|| a->m_rt_alpha_scale != b->m_rt_alpha_scale || a->m_dirty.count != b->m_dirty.count
			|| a->m_valid_rgb != b->m_valid_rgb || a->m_valid_alpha_low != b->m_valid_alpha_low
			|| a->m_valid_alpha_high != b->m_valid_alpha_high
			|| ta->m_state != tb->m_state || ta->m_clear_value.color != tb->m_clear_value.color)
			return 0;
	}
	return 1;
}

/* The case's targets and the order they answer in */
static void make_targets(void)
{
	u32 i;
	for (i = 0; i < 3; i++)
	{
		gs_tc_target* t = &s_targets[i];
		gs_recti* v     = (gs_recti*)&t->m_valid;
		memset(t, 0, sizeof(*t));
		t->m_valid_rgb        = (rnd() & 3) != 0;
		t->m_valid_alpha_low  = (rnd() & 1) != 0;
		t->m_valid_alpha_high = (rnd() & 1) != 0;
		t->m_age              = (int)rnd_n(4);
		t->m_alpha_max        = (rnd() & 1) ? 0 : (int)rnd_n(256);
		t->m_unscaled_size.x  = 64 * (1 + (int)rnd_n(16));
		t->m_unscaled_size.y  = (int)rnd_n(1024);
		t->m_TEX0.U64         = rnd64();
		t->m_TEX0.TBW         = 1 + rnd_n(20);
		t->m_TEX0.PSM         = s_fpsm[rnd_n(4)];
		t->m_base_block       = rnd() & 0x3fff;
		v->x = (int)rnd_n(64);
		v->y = (int)rnd_n(64);
		v->z = v->x + 1 + (int)rnd_n(1024);
		v->w = v->y + 1 + (int)rnd_n(1024);
	}
	for (i = 0; i < 8; i++)
		s_script[i] = (rnd_n(3) == 0) ? -1 : (int)rnd_n(3);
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
	u8* vm; /* local memory, its own */
} side;

#define HWC_VM_BYTES (2u * VM_SIZE)

static void side_init(side* s)
{
	s->r    = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	s->vtx  = (union gs_vertex*)memalign_alloc(64, sizeof(union gs_vertex) * VCAP);
	s->idx  = (u16*)memalign_alloc(64, sizeof(u16) * VCAP * 3);
	s->ctx  = (gs_drawing_context*)memalign_alloc(64, sizeof(gs_drawing_context));
	s->prim = (GIFRegPRIM*)memalign_alloc(64, sizeof(GIFRegPRIM));
	s->vm   = (u8*)memalign_alloc(64, HWC_VM_BYTES);
}

static void side_free(side* s)
{
	memalign_free(s->vm);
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
	GS_STATE_LM(&s->r->gs)->m_vm8 = s->vm;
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

static const u32 s_fpsm[4] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S };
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

/* A draw on the double half clear's way: depth always passing and
 * written, colour and depth one constant value, the two buffers a few
 * pages apart, the next context's registers and the flush's reason
 * random, nothing masked mostly */
static void steer_double_half(side* s)
{
	struct gs_state* g  = &s->r->gs;
	gs_hw_cached_ctx* c = &s->r->hw.m_cached_ctx;
	GSDrawingEnvironment* env = &g->m_env;
	gs_recti* rr = (gs_recti*)&g->m_r;
	const u32 grp = rnd_n(3); /* 32, 24 or 16 bits */
	u32 i, v, nx;
	rnd_bytes(env, sizeof(*env));
	g->m_state_flush_reason = (int)((rnd() & 1) ? 0 : (rnd() & 1) ? GS_FLUSH_CLUTCHANGE : GS_FLUSH_CONTEXTCHANGE);
	/* the context the detector takes for the next draw's, mostly */
	nx = (g->m_state_flush_reason == GS_FLUSH_CONTEXTCHANGE) ? env->PRIM.CTXT : 1 - env->PRIM.CTXT;
	if (rnd_n(8) == 0)
		nx ^= 1;

	c->TEST.ZTST = (rnd_n(8) == 0) ? rnd_n(4) : ZTST_ALWAYS;
	c->ZBUF.ZMSK = rnd_n(8) == 0;
	c->FRAME.PSM = (grp == 0) ? PSMCT32 : (grp == 1) ? PSMCT24 : PSMCT16;
	c->ZBUF.PSM  = (rnd_n(3) == 0) ? s_zpsm[rnd_n(4)] : ((grp == 0) ? PSMZ32 : (grp == 1) ? PSMZ24 : PSMZ16);
	c->FRAME.FBMSK = (rnd() & 1) ? 0 : (rnd() & 1) ? 0xFF000000u : rnd();
	c->FRAME.FBW = 1 + rnd_n(10);
	c->FRAME.FBP = rnd_n(256);
	c->ZBUF.ZBP  = (rnd() & 1) ? c->FRAME.FBP + 1 + rnd_n(40) : (u32)(c->FRAME.FBP - 1 - rnd_n(40)) & 0x1ff;
	g->m_vt.m_eq.value = (rnd_n(8) == 0) ? rnd() : 0xffffffffu;
	((s32*)&g->m_vt.m_max.c)[3] = (rnd() & 1) ? 0 : (s32)rnd_n(256);
	((gs_rectf*)&g->m_vt.m_max.p)->z = (rnd() & 1) ? 0.0f : (float)(rnd() >> 4);
	s->prim->ABE = rnd_n(4) == 0;
	/* the clear value: black, one a 16-bit depth keeps whole, or any */
	v = (rnd() & 1) ? 0 : (rnd() & 1) ? 1 + rnd_n(0xFFFF) : rnd();
	if (rnd_n(4) == 0)
		s->ctx->FBA.FBA = 0;
	if (rnd_n(6) == 0)
	{
		/* a 32-bit colour with its alpha masked over a 24-bit Z, black */
		c->FRAME.PSM   = PSMCT32;
		c->ZBUF.PSM    = PSMZ24;
		c->FRAME.FBMSK = 0xFF000000u;
		s->ctx->FBA.FBA = 0;
		s->prim->ABE   = 0;
		v = 0;
	}
	/* the clear value, in colour and depth both: 0 often */
	for (i = 0; i < VCAP; i++)
	{
		s->vtx[i].w[2]    = v;
		s->vtx[i].f.XYZ.Z = v;
	}

	/* a page-sized draw, the frame's width, or a column into the page
	 * after; the width doubling's edge (z one past a page at FBW odd) */
	rr->x = (rnd() & 3) ? 0 : (int)rnd_n(128);
	rr->y = (rnd() & 3) ? 0 : (int)rnd_n(128);
	rr->z = (rnd() & 1) ? (int)(c->FRAME.FBW * 64) : rr->x + 1 + (int)rnd_n(640);
	if (rnd_n(4) == 0)
		rr->z = (rr->z & ~63) + 1;
	if (rnd_n(4) == 0)
	{
		c->FRAME.FBW |= 1;
		rr->x = 0;
		rr->z = 64 * (int)((c->FRAME.FBW - 1) / 2) + 1;
	}
	rr->w = rr->y + 1 + (int)rnd_n(512);

	/* the next draw: the same pair, as wide, or twice; its scissor this
	 * draw's height, or one less; a clear, but for its DATE */
	if (rnd() & 1)
	{
		env->CTXT[nx].FRAME.FBP = c->FRAME.FBP;
		env->CTXT[nx].ZBUF.ZBP  = c->ZBUF.ZBP;
		env->CTXT[nx].ZBUF.PSM  = c->ZBUF.PSM;
		env->CTXT[nx].FRAME.FBW = (rnd() & 1) ? c->FRAME.FBW : c->FRAME.FBW * 2 - (rnd() & 1);
	}
	if (rnd() & 1)
		env->CTXT[nx].SCISSOR.SCAY1 = (u32)(rr->w - rr->y) - 1 + (rnd() & 1);
	if (rnd() & 1)
	{
		env->PRIM.TME          = 0;
		env->SCANMSK.MSK       = 0;
		env->CTXT[nx].TEST.ATE = 0;
		env->CTXT[nx].TEST.ZTE = 0;
		env->CTXT[nx].TEST.DATE = rnd() & 1;
	}

	/* the targets: alpha up to 1, widths twice the frame's or one less,
	 * valid rects starting past the draw */
	for (i = 0; i < 3; i++)
	{
		gs_tc_target* t = &s_targets[i];
		gs_recti* vr    = (gs_recti*)&t->m_valid;
		t->m_alpha_max = (int)rnd_n(3);
		t->m_age       = (int)rnd_n(3);
		if (rnd() & 1)
			t->m_TEX0.TBW = c->FRAME.FBW * 2 - (rnd() & 1);
		if (rnd_n(4) == 0)
		{
			vr->x = 640 + (int)rnd_n(256);
			vr->z = vr->x + 1 + (int)rnd_n(256);
		}
	}
}

/* A whole-buffer clear for local memory: sane frame and depth offsets
 * (widths up to 10 pages, heights up to 512, which keeps every address in
 * 8MB), rects from the page-aligned fill's case to ragged ones */
static void steer_mem_clear(side* s)
{
	struct gs_state* g  = &s->r->gs;
	gs_hw_cached_ctx* c = &s->r->hw.m_cached_ctx;
	gs_recti* rr        = (gs_recti*)&g->m_r;
	const u32 vm        = GS_STATE_LM(g)->m_vm_bytes;
	u32 pg;
	c->FRAME.PSM   = s_fpsm[rnd_n(4)];
	c->ZBUF.PSM    = s_zpsm[rnd_n(4)];
	c->FRAME.FBW   = 1 + rnd_n(10);
	c->FRAME.FBP   = rnd_n(512);
	c->ZBUF.ZBP    = rnd_n(512);
	c->ZBUF.ZMSK   = 0;
	c->FRAME.FBMSK = (rnd() & 1) ? 0 : (rnd() & 1) ? 0xFF000000u : rnd();
	s->ctx->offset.fb = gs_offset_make(&gs_lm_psm_table[c->FRAME.PSM].attr.info, gs_frame_block_for_memory(&c->FRAME, vm),
		c->FRAME.FBW, c->FRAME.PSM);
	s->ctx->offset.zb = gs_offset_make(&gs_lm_psm_table[c->ZBUF.PSM].attr.info, gs_zbuf_block_for_memory(&c->ZBUF, vm),
		c->FRAME.FBW, c->ZBUF.PSM);
	g->m_primitive_covers_without_gaps = (int)rnd_n(3);
	gs_state_n = (int)rnd();
	pg = 64;
	rr->x = (rnd() & 3) ? 0 : (int)rnd_n(64);
	rr->y = (rnd() & 3) ? 0 : (int)rnd_n(64);
	rr->z = (rnd() & 1) ? (int)(c->FRAME.FBW * pg) - (int)(rnd_n(3) * pg) : rr->x + (int)rnd_n((u32)c->FRAME.FBW * pg);
	if (rnd_n(8) == 0)
		rr->z += (int)pg; /* past the frame's width */
	if (rr->z < rr->x)
		rr->z = rr->x;
	rr->w = rr->y + (int)rnd_n(512 - (u32)rr->y);
}

/* A draw clearing its targets on the GPU: one colour and depth mostly,
 * its rect covering the targets' valid rects or not, alpha around 0x80,
 * dithering on or off, the depth range either way */
static void steer_target_clear(side* s)
{
	struct gs_state* g  = &s->r->gs;
	gs_hw_cached_ctx* c = &s->r->hw.m_cached_ctx;
	gs_recti* rr        = (gs_recti*)&g->m_r;
	u32 i, v;
	/* colour and depth constant, or the colour only, or neither */
	g->m_vt.m_eq.value = (rnd_n(4) == 0) ? ((rnd() & 1) ? GS_VT_EQ_RGBA : rnd()) : 0xffffffffu;
	s_dev.m_features.clip_control = rnd() & 1;
	GSConfig.Dithering = rnd_n(3);
	g->m_draw_env      = &g->m_env;
	g->m_env.DTHE.DTHE = rnd() & 1;
	g->m_env.DIMX.U64  = (rnd() & 1) ? rnd64() : 0;
	c->FRAME.PSM = s_fpsm[rnd_n(4)];
	c->ZBUF.PSM  = s_zpsm[rnd_n(4)];
	s->prim->ABE = rnd_n(4) == 0;
	v = rnd();
	if (rnd() & 1)
		v = (v & 0x00FFFFFFu) | ((0x7Eu + rnd_n(5)) << 24); /* alpha by 0x80 */
	for (i = 0; i < VCAP; i++)
		s->vtx[i].w[2] = v;
	for (i = 0; i < 3; i++)
	{
		gs_tc_target* t = &s_targets[i];
		const gs_recti* vr = (const gs_recti*)&t->m_valid;
		t->m_TEX0.PSM       = (i == 2) ? s_zpsm[rnd_n(4)] : s_fpsm[rnd_n(4)];
		t->m_32_bits_fmt    = (rnd() & 1) != 0;
		t->m_rt_alpha_scale = (rnd() & 1) != 0;
		t->m_alpha_range    = (rnd() & 1) != 0;
		t->m_dirty.count    = rnd_n(4);
		if (rnd_n(10) == 0)
			((gs_recti*)&t->m_valid)->z = vr->x; /* none valid, its width */
		/* the draw over all of it, or short of it */
		if (i == 0 || (rnd() & 1))
		{
			rr->x = vr->x - (int)rnd_n(2);
			rr->y = vr->y - (int)rnd_n(2);
			rr->z = vr->z + (int)rnd_n(2) - ((rnd_n(6) == 0) ? 1 : 0);
			rr->w = vr->w + (int)rnd_n(2);
			/* ending left of the valid rect, but wide enough past it */
			if (rnd_n(8) == 0)
				rr->z = vr->x - 1 - (int)rnd_n(8);
		}
	}
}

/* A sprite of one depth over whole Z pages, always passing, written; the
 * frame on other pages or the same; targets a fill can take */
static void steer_depth_write(side* s)
{
	struct gs_state* g  = &s->r->gs;
	gs_hw_cached_ctx* c = &s->r->hw.m_cached_ctx;
	gs_recti* rr        = (gs_recti*)&g->m_r;
	const u32 vm        = GS_STATE_LM(g)->m_vm_bytes;
	u32 i, z;
	c->ZBUF.PSM  = (rnd_n(8) == 0) ? s_zpsm[rnd_n(4)] : (rnd() & 1) ? PSMZ32 : PSMZ24;
	c->ZBUF.ZMSK = rnd_n(10) == 0;
	c->TEST.ZTST = (rnd_n(10) == 0) ? rnd_n(4) : ZTST_ALWAYS;
	c->TEST.ATE  = rnd_n(10) == 0;
	g->m_env.SCANMSK.MSK = (rnd_n(10) == 0) ? 2 : 0;
	g->m_vt.m_primclass  = (rnd_n(10) == 0) ? GS_TRIANGLE_CLASS : GS_SPRITE_CLASS;
	g->m_vt.m_eq.value   = (rnd_n(10) == 0) ? 0 : 0xffffffffu;
	g->m_primitive_covers_without_gaps = (rnd_n(10) == 0) ? (int)rnd_n(3) : GS_GAPS_FULL_COVER;
	c->FRAME.FBP = (rnd() & 1) ? c->ZBUF.ZBP + (u32)rnd_n(3) : rnd_n(512);
	s->ctx->offset.zb = gs_offset_make(&gs_lm_psm_table[c->ZBUF.PSM].attr.info, gs_zbuf_block_for_memory(&c->ZBUF, vm),
		c->FRAME.FBW, c->ZBUF.PSM);
	/* whole 64x32 pages, inside the frame's width mostly */
	rr->x = 64 * (int)rnd_n(c->FRAME.FBW);
	rr->y = 32 * (int)rnd_n(4);
	rr->z = rr->x + 64 * (1 + (int)rnd_n(3));
	rr->w = rr->y + 32 * (1 + (int)rnd_n(4));
	if (rnd_n(10) == 0)
		rr->z -= 8;
	z = rnd();
	s->vtx[1].f.XYZ.Z = z;
	s_widen_ok = rnd();
	s_rt_fail  = rnd_n(10) == 0;
	for (i = 0; i < 3; i++)
	{
		gs_tc_target* t = &s_targets[i];
		t->m_TEX0.PSM       = (rnd_n(6) == 0) ? PSMCT16 : (rnd() & 1) ? PSMCT32 : PSMCT24;
		t->m_TEX0.TBW       = (rnd() & 1) ? c->FRAME.FBW : 1 + rnd_n(12);
		/* at the Z's first page or before it, on a page or not */
		t->m_base_block     = ((gs_zbuf_page_for_memory(&c->ZBUF, vm) - rnd_n(3) + ((rnd_n(6) == 0) ? 1 + rnd_n(2) : 0)) << 5)
			| ((rnd_n(8) == 0) ? 3u : 0u);
		t->m_rt_alpha_scale = rnd_n(4) == 0;
		t->m_scale          = (rnd() & 1) ? 1.0f : (rnd() & 1) ? 2.0f : 1.5f;
		t->m_unscaled_size.x = 64 * (1 + (int)rnd_n(12));
		t->m_unscaled_size.y = 32 * (1 + (int)rnd_n(16));
	}
	for (i = 0; i < 8; i++)
		s_script[i] = (rnd_n(5) == 0) ? -1 : (int)rnd_n(3);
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
static u32 s_rewrites, s_found[11], s_mem_cases;

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	side c, ref;
	u32 seed, i;

	gs_psm_init();
	gs_util_init(); /* (the compatible-bits table) */
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	side_init(&c);
	side_init(&ref);
	for (i = 0; i < 4; i++)
	{
		s_tex[0][i] = (gs_texture*)memalign_alloc(64, HWC_TEX_BYTES);
		s_tex[1][i] = (gs_texture*)memalign_alloc(64, HWC_TEX_BYTES);
	}
	s_dev.m_ops = &s_dev_ops;
	s_dev_ops.stretch_rect_mask = hwc_stretch_rect_mask;
	/* both local memories the same random bytes, kept the same after */
	s_rng = 0x1234567890abcdefull;
	for (i = 0; i < HWC_VM_BYTES / 4; i++)
		((u32*)ref.vm)[i] = rnd();
	memcpy(c.vm, ref.vm, HWC_VM_BYTES);
	for (seed = 1; seed <= n; seed++)
	{
		const u32 m100 = seed % 100;
		const u32 which = (m100 == 7 || m100 == 8) ? 7 : (m100 == 9 || m100 == 10) ? 8 : (m100 == 11 || m100 == 12) ? 10
			: (m100 >= 13 && m100 < 23) ? 9 : seed % 7;
		u32 ra = 0, rb = 0, la, lb;
		bool art = false, ads = false, brt = false, bds = false;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		make_draw(&ref);
		side_copy(&c, &ref);
		make_targets();
		if (which == 6)
			steer_double_half(&ref);
		if (which == 7 || which == 8 || which == 10)
			steer_mem_clear(&ref);
		if (which == 9)
			steer_target_clear(&ref);
		if (which == 10)
			steer_depth_write(&ref);
		side_copy(&c, &ref);
		sides_from_targets();
		s_cur     = 0;
		s_asked   = 0;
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
				s_asked   = 0;
				s_cur     = 1;
				rb = ref_detect_striped_double_clear(ref.r, &brt, &bds);
				lb = s_lookups;
				break;
			case 7:
			{
				/* the frame's or the depth buffer's, any rect in it */
				const bool z = (rnd() & 1) != 0;
				const gs_offset* oc = z ? &c.ctx->offset.zb : &c.ctx->offset.fb;
				const gs_offset* orf = z ? &ref.ctx->offset.zb : &ref.ctx->offset.fb;
				const u32 col = rnd();
				gs_recti rc;
				memcpy(&rc, &c.r->gs.m_r, sizeof(rc));
				gs_hw_clear_gs_local_memory(c.r, oc, &rc, col);
				ref_clear_gs_local_memory(ref.r, orf, &rc, col);
				break;
			}
			case 8:
			{
				const bool nrt = rnd_n(4) == 0, prt = rnd_n(4) == 0, irt = (rnd() & 1) != 0;
				const bool nds = rnd_n(4) == 0, pz = rnd_n(4) == 0, iz = (rnd() & 1) != 0;
				const u32 rte = rnd() & 0x3fff, dse = rnd() & 0x3fff;
				ra = gs_hw_try_gs_mem_clear(c.r, nrt, prt, irt, rte, nds, pz, iz, dse);
				la = s_lookups;
				s_lookups = 0;
				s_asked   = 0;
				s_cur     = 1;
				rb = ref_try_gs_mem_clear(ref.r, nrt, prt, irt, rte, nds, pz, iz, dse);
				lb = s_lookups;
				break;
			}
			case 9:
			{
				/* targets of either side's own, or none */
				const int ki = (int)rnd_n(4), kd = (int)rnd_n(4);
				const bool prt = rnd_n(4) == 0, pd = rnd_n(4) == 0;
				ra = gs_hw_try_target_clear(c.r, ki < 3 ? &s_tside[0][ki] : NULL, kd < 3 ? &s_tside[0][kd] : NULL, prt, pd);
				rb = ref_try_target_clear(ref.r, ki < 3 ? &s_tside[1][ki] : NULL, kd < 3 ? &s_tside[1][kd] : NULL, prt, pd);
				la = lb = 0;
				if (!targets_same() && s_fails++ < 12)
					printf("FAIL seed %u case 9: the targets differ\n", seed);
				break;
			}
			case 10:
			{
				const bool nrt = (rnd() & 1) != 0;
				art = brt = false;
				ads = bds = rnd_n(8) == 0;
				ra = gs_hw_write_depth_into_colour_memory(c.r, nrt, &ads);
				la = s_lookups;
				s_lookups = 0;
				s_asked   = 0;
				s_cur     = 1;
				rb = ref_write_depth_into_colour_memory(ref.r, nrt, &bds);
				lb = s_lookups;
				if (!targets_same() && s_fails++ < 12)
					printf("FAIL seed %u case 10: the targets differ\n", seed);
				break;
			}
			case 6:
				/* (no_rt and no_ds go in, as Draw has them) */
				art = brt = (rnd() & 3) == 0;
				ads = bds = (rnd() & 3) == 0 ? !art : art;
				ra = gs_hw_detect_double_half_clear(c.r, &art, &ads);
				la = s_lookups;
				s_lookups = 0;
				s_asked   = 0;
				s_cur     = 1;
				rb = ref_detect_double_half_clear(ref.r, &brt, &bds);
				lb = s_lookups;
				break;
			default:
			{
				const u32 fm = (rnd() & 1) ? gs_lm_psm_table[c.r->hw.m_cached_ctx.FRAME.PSM].attr.fmsk : rnd();
				ra = gs_hw_detect_redundant_buffer_clear(c.r, &art, &ads, fm);
				la = s_lookups;
				s_lookups = 0;
				s_asked   = 0;
				s_cur     = 1;
				rb = ref_detect_redundant_buffer_clear(ref.r, &brt, &bds, fm);
				lb = s_lookups;
				break;
			}
		}
		if (which < 4 || which == 7)
			la = lb = 0;
		if (which == 7 || which == 8 || which == 10)
		{
			s_mem_cases++;
			if (memcmp(c.vm, ref.vm, HWC_VM_BYTES) != 0)
			{
				if (s_fails++ < 12)
					printf("FAIL seed %u case %u: local memory differs\n", seed, which);
				memcpy(c.vm, ref.vm, HWC_VM_BYTES);
			}
		}
		s_checks++;
		s_rewrites += ra;
		s_found[which] += ra;
		if ((ra != rb || art != brt || ads != bds || la != lb) && s_fails++ < 12)
			printf("FAIL seed %u case %u: C %u %d %d (%u), C++ %u %d %d (%u)\n", seed, which, ra, art, ads, la,
				rb, brt, bds, lb);
		compare(&c, &ref, seed,
			which == 4 ? "striped" : which == 5 ? "redundant" : which == 6 ? "double half" : which == 9 ? "target clear"
			: which == 10 ? "depth write" : which >= 7 ? "mem clear" : "replace/set",
			&s_fails);
	}
	side_free(&c);
	side_free(&ref);
	printf("%s: gshwclear, %u draws, %u detected (striped %u, redundant %u, double half %u), %u memory clears (%u whole), "
		"%u target clears, %u depth writes (%u fills), %ld checks, %ld differ\n",
		s_fails ? "FAIL" : "PASS", n, s_rewrites, s_found[4], s_found[5], s_found[6], s_mem_cases, s_found[8], s_found[9],
		s_found[10], s_fills / 2, s_checks, s_fails);
	return s_fails != 0;
}
