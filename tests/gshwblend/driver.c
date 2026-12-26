/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWBlend.c against the C++ it replaces (reference.cpp): random
 * draws, each blended by the C and by the reference from the same state;
 * the draw's configuration they leave (byte for byte, the target's texture
 * by which it is), the DATE flags and the alpha scale they hand back, the
 * target, the device's colour clip texture, and every call either makes
 * (the colour clip resolve, the recycle, the alpha scale, the next draw
 * asked about), in order, must match. The device's features, the accurate
 * blending level, the colour clip texture and the next draw are random. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSOptionEnums.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Metal/GSMetalPipelineKey.h"

void ref_emulate_blending(gs_renderer_hw* r, int rt_alpha_min, int rt_alpha_max, bool DATE, bool* DATE_PRIMID,
	bool* DATE_BARRIER, gs_tc_target* rt, bool can_scale_rt_alpha, bool* new_rt_alpha_scale);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hwb_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwb_log;
/* (GSDrawQuery.c's textured alpha range, which nothing here reaches) */
void gs_clut_alpha_minmax(gs_clut* c, int* amin, int* amax)
{
	(void)c;
	*amin = 0;
	*amax = 255;
}

/* (the equations' table, as GSDevice.c holds it) */
#include "GS/Renderers/Common/GSHwBlendMap.inl"

/* The calls either side makes, hashed in order */
static u32 s_calls;
static void hwb_hash(u32 v)
{
	s_calls = (s_calls ^ v) * 16777619u;
}

/* Two sides, each its own state, target and textures */
#define VCAP 16
#define HWB_TEX_BYTES 512
typedef struct side
{
	gs_renderer_hw* r;
	union gs_vertex* vtx;
	u16* idx;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	gs_tc_target* rt;
	gs_texture* rt_tex;
	gs_texture* colclip; /* the device's colour clip texture, when it has one */
} side;
static side s_side[2];
static int s_cur;

static u32 hwb_tex_id(const void* t)
{
	int k;
	for (k = 0; k < 2; k++)
	{
		if (t == (const void*)s_side[k].rt_tex)
			return 1;
		if (t == (const void*)s_side[k].colclip)
			return 2;
	}
	return t ? 0xffffffffu : 0;
}

/* The next draw clips colour, or not: the case's answer */
static u32 s_next_colclip;
bool gs_hw_next_draw_col_clip(const gs_renderer_hw* r)
{
	hwb_hash(3u);
	hwb_hash(r == s_side[s_cur].r ? 5u : 7u);
	return (s_next_colclip & 1u) != 0;
}
/* The target's alpha scaled: what it does to the target that matters here */
void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale)
{
	hwb_hash(11u);
	hwb_hash(t == s_side[s_cur].rt ? 13u : 17u);
	hwb_hash(scale ? 19u : 23u);
	t->m_rt_alpha_scale = scale;
}
/* The device: the colour clip resolve stretched, its texture recycled */
static gs_device s_dev[2];
static struct gs_device_ops s_dev_ops;
gs_device* g_gs_device_c;
static u32 hwb_fbits(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	return u;
}
static void hwb_stretch_rect(gs_device* dev, gs_texture* sTex, const gs_rectf* sRect, gs_texture* dTex, const gs_rectf* dRect,
	int shader, bool linear)
{
	hwb_hash(29u);
	hwb_hash(dev == g_gs_device_c ? 31u : 37u);
	hwb_hash(hwb_tex_id(sTex));
	hwb_hash(hwb_fbits(sRect->x));
	hwb_hash(hwb_fbits(sRect->y));
	hwb_hash(hwb_fbits(sRect->z));
	hwb_hash(hwb_fbits(sRect->w));
	hwb_hash(hwb_tex_id(dTex));
	hwb_hash(hwb_fbits(dRect->x));
	hwb_hash(hwb_fbits(dRect->y));
	hwb_hash(hwb_fbits(dRect->z));
	hwb_hash(hwb_fbits(dRect->w));
	hwb_hash((u32)shader);
	hwb_hash(linear ? 41u : 43u);
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	hwb_hash(47u);
	hwb_hash(dev == g_gs_device_c ? 53u : 59u);
	hwb_hash(hwb_tex_id(t));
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
	s->r       = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	s->vtx     = (union gs_vertex*)memalign_alloc(64, sizeof(union gs_vertex) * VCAP);
	s->idx     = (u16*)memalign_alloc(64, sizeof(u16) * VCAP);
	s->ctx     = (gs_drawing_context*)memalign_alloc(64, sizeof(gs_drawing_context));
	s->prim    = (GIFRegPRIM*)memalign_alloc(64, sizeof(GIFRegPRIM));
	s->rt      = (gs_tc_target*)memalign_alloc(64, sizeof(gs_tc_target));
	s->rt_tex  = (gs_texture*)memalign_alloc(64, HWB_TEX_BYTES);
	s->colclip = (gs_texture*)memalign_alloc(64, HWB_TEX_BYTES);
}
static void side_free(side* s)
{
	memalign_free(s->colclip);
	memalign_free(s->rt_tex);
	memalign_free(s->rt);
	memalign_free(s->prim);
	memalign_free(s->ctx);
	memalign_free(s->idx);
	memalign_free(s->vtx);
	memalign_free(s->r);
}

/* The case, made on side 0 and copied to side 1 */
typedef struct hwb_case
{
	int amin, amax;
	bool DATE, DATE_PRIMID, DATE_BARRIER, can_scale, new_scale;
	bool has_colclip;
} hwb_case;

static void make_case(hwb_case* k)
{
	side* s = &s_side[0];
	struct gs_state* g = &s->r->gs;
	gs_hw_cached_ctx* c = &s->r->hw.m_cached_ctx;
	gs_hw_draw_config* conf = &s->r->hw.m_conf;
	gs_recti* rr = (gs_recti*)&g->m_r;
	gs_recti* vr;
	u32 i;
	static const int alphas[] = { 0, 1, 64, 127, 128, 129, 200, 255 };

	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	rnd_bytes((void*)s->ctx, sizeof(gs_drawing_context));
	g->m_vertex.buff = s->vtx;
	g->m_index.buff  = s->idx;
	g->m_context     = s->ctx;
	g->PRIM          = s->prim;
	g->m_draw_env    = &g->m_env;
	GS_STATE_LM(g)->m_vm_bytes = 4u << 20;

	/* the equation: A, B, C, D each 0-2 (3 is not one) */
	s->ctx->ALPHA.U64 = rnd64();
	s->ctx->ALPHA.A   = rnd_n(3);
	s->ctx->ALPHA.B   = rnd_n(3);
	s->ctx->ALPHA.C   = rnd_n(3);
	s->ctx->ALPHA.D   = rnd_n(3);
	s->ctx->ALPHA.FIX = (u8)((rnd() & 1) ? (u32)alphas[rnd_n(8)] : rnd());
	s->prim->U64      = rnd64();
	s->prim->ABE      = (rnd() & 7) != 0;
	rnd_bytes(&g->m_env, sizeof(g->m_env));
	g->m_env.PABE.PABE       = rnd_n(4) == 0;
	g->m_env.COLCLAMP.CLAMP  = (rnd() & 3) != 0;
	g->m_env.FOGCOL.U64      = (rnd() & 1) ? 0 : rnd64();
	c->FRAME.U64 = rnd64();
	c->FRAME.FBMSK = (rnd() & 1) ? 0 : (rnd() & 1) ? 0xFF000000u : (rnd() & 1) ? 0x00FFFFFFu : rnd();
	c->ZBUF.U64  = rnd64();
	c->TEST.U64  = rnd64();
	c->TEX0.U64  = rnd64();

	g->m_vt.m_primclass   = (GS_PRIM_CLASS)rnd_n(4);
	g->m_vt.m_eq.value    = rnd();
	g->m_vt.m_alpha.valid = true;
	g->m_vt.m_alpha.min   = alphas[rnd_n(8)];
	g->m_vt.m_alpha.max   = (rnd() & 1) ? g->m_vt.m_alpha.min : pcsx2_max_i(g->m_vt.m_alpha.min, alphas[rnd_n(8)]);
	for (i = 0; i < 4; i++)
		((s32*)&g->m_vt.m_max.c)[i] = (rnd() & 1) ? 0 : (s32)rnd_n(256);
	rnd_bytes(&g->m_vt.m_max.p, sizeof(g->m_vt.m_max.p));
	g->m_prim_overlap = (int)rnd_n(3);
	g->m_primitive_covers_without_gaps = (int)rnd_n(4);
	g->m_drawlist.count = (rnd() & 1) ? rnd_n(100) : 100 + rnd_n(100);
	g->m_vertex.next = 2;
	for (i = 0; i < VCAP; i++)
		rnd_bytes(&s->vtx[i], sizeof(s->vtx[i]));

	/* the configuration as the draw's setup left it */
	rnd_bytes(conf, sizeof(*conf));
	conf->rt = conf->ds = conf->tex = conf->pal = NULL;
	conf->verts    = NULL;
	conf->indices  = NULL;
	conf->drawlist = NULL;
	conf->ps.dst_fmt          = rnd_n(3);
	conf->ps.a_masked         = 0;
	conf->ps.colclip          = 0;
	conf->ps.colclip_hw       = 0;
	conf->ps.pabe             = 0;
	conf->ps.blend_hw         = 0;
	conf->ps.blend_mix        = 0;
	conf->ps.round_inv        = 0;
	conf->ps.rta_correction   = 0;
	conf->ps.shuffle          = rnd_n(6) == 0;
	conf->require_one_barrier  = rnd_n(4) == 0;
	conf->require_full_barrier = rnd_n(4) == 0;
	memset(&conf->blend_multi_pass, 0, sizeof(conf->blend_multi_pass));

	/* the device, its features and colour clip texture */
	memset(&s_dev[0], 0, sizeof(s_dev[0]));
	s_dev[0].m_ops = &s_dev_ops;
	s_dev[0].m_features.texture_barrier   = rnd() & 1;
	s_dev[0].m_features.framebuffer_fetch = rnd_n(4) == 0;
	s_dev[0].m_features.dual_source_blend = (rnd() & 3) != 0;
	s_dev[0].m_features.colclip_hw        = (rnd() & 3) != 0;
	GSConfig.AccurateBlendingUnit = (AccBlendLevel)rnd_n(6);
	GSConfig.Dithering            = rnd_n(3);

	/* the target, its texture and valid rect; the draw over all of it or not */
	memset(s->rt, 0, sizeof(*s->rt));
	memset(s->rt_tex, 0, HWB_TEX_BYTES);
	memset(s->colclip, 0, HWB_TEX_BYTES);
	s->rt->m_texture        = (GS_TC_TEX*)s->rt_tex;
	s->rt->m_rt_alpha_scale = (rnd() & 1) != 0;
	s->rt_tex->m_size.x     = 64 * (1 + (int)rnd_n(10));
	s->rt_tex->m_size.y     = 32 * (1 + (int)rnd_n(16));
	s->colclip->m_size      = s->rt_tex->m_size;
	if (rnd_n(4) == 0)
		s->colclip->m_size.y += 32;
	vr = (gs_recti*)&s->rt->m_valid;
	vr->x = (int)rnd_n(8);
	vr->y = (int)rnd_n(8);
	vr->z = vr->x + 1 + (int)rnd_n(640);
	vr->w = vr->y + 1 + (int)rnd_n(480);
	rr->x = vr->x - (int)rnd_n(3);
	rr->y = vr->y - (int)rnd_n(3);
	rr->z = vr->z + (int)rnd_n(3) - ((rnd_n(6) == 0) ? 2 : 0);
	rr->w = vr->w + (int)rnd_n(3);
	{
		gs_recti* a = &conf->colclip_update_area;
		a->x = (int)rnd_n(64);
		a->y = (int)rnd_n(64);
		a->z = a->x + (int)rnd_n(640);
		a->w = a->y + (int)rnd_n(480);
	}

	k->amin = alphas[rnd_n(8)];
	k->amax = (rnd() & 1) ? k->amin : pcsx2_max_i(k->amin, alphas[rnd_n(8)]);
	k->DATE         = rnd_n(4) == 0;
	k->DATE_PRIMID  = rnd_n(3) == 0;
	k->DATE_BARRIER = rnd_n(4) == 0;
	k->can_scale    = (rnd() & 1) != 0;
	k->new_scale    = rnd_n(3) == 0;
	k->has_colclip  = rnd_n(3) == 0;
	s_next_colclip  = rnd();
}

/* Side 1 a copy of side 0, its own pointers */
static void copy_side(void)
{
	side* a = &s_side[0];
	side* b = &s_side[1];
	memcpy((void*)b->r, (const void*)a->r, sizeof(gs_renderer_hw));
	memcpy((void*)b->vtx, (const void*)a->vtx, sizeof(union gs_vertex) * VCAP);
	memcpy(b->idx, a->idx, sizeof(u16) * VCAP);
	memcpy((void*)b->ctx, (const void*)a->ctx, sizeof(gs_drawing_context));
	memcpy(b->prim, a->prim, sizeof(GIFRegPRIM));
	memcpy(b->rt, a->rt, sizeof(gs_tc_target));
	memcpy(b->rt_tex, a->rt_tex, HWB_TEX_BYTES);
	memcpy(b->colclip, a->colclip, HWB_TEX_BYTES);
	b->r->gs.m_vertex.buff = b->vtx;
	b->r->gs.m_index.buff  = b->idx;
	b->r->gs.m_context     = b->ctx;
	b->r->gs.PRIM          = b->prim;
	b->r->gs.m_draw_env    = &b->r->gs.m_env;
	b->rt->m_texture       = (GS_TC_TEX*)b->rt_tex;
	s_dev[1] = s_dev[0];
}

/* The Metal renderer makes every pipeline state a draw can ask for before
 * the first frame (GSMetalPipelineKey.h): what the C's blending leaves has
 * to be among them, for each way that renderer reads the target. */
/* (what its utility passes write, which no draw is) */
u32 gs_shader_convert_write_mask(int shader) { (void)shader; return 15; }
bool gs_shader_convert_has_depth_output(int shader) { (void)shader; return false; }
/* (by whether there is a second colour) */
static gs_mtl_pipeline_key s_cover[2][GS_MTL_READ_COUNT][GS_MTL_MAX_COVER];
static u32 s_cover_count[2][GS_MTL_READ_COUNT];
static bool hwb_covered(const gs_hw_draw_config* c, const gs_hw_ps_selector* ps, const gs_hw_blend_state* blend, u32 read,
	bool verdict)
{
	gs_hw_blend_state b = *blend;
	gs_mtl_pipeline_key k;
	gs_hw_ps_selector own = *ps;
	const u32 two = s_dev[0].m_features.dual_source_blend;
	u32 i;
	ps = &own;
	if (read == GS_MTL_READ_FETCH && gs_mtl_blend_in_shader(&own, &b))
		memset(&b, 0, sizeof(b));
	if (verdict)
	{
		/* the alpha test's, as GSRendererHWDrawPrims.c adds it */
		if (!b.enable)
		{
			memset(&b, 0, sizeof(b));
			b.enable     = 1;
			b.src_factor = GS_HW_BLEND_CONST_ONE;
			b.op         = GS_HW_BLEND_OP_ADD;
			b.dst_factor = GS_HW_BLEND_CONST_ZERO;
		}
		b.src_factor_alpha = GS_HW_BLEND_SRC1_ALPHA;
		b.dst_factor_alpha = GS_HW_BLEND_INV_SRC1_ALPHA;
	}
	gs_mtl_pipeline_key_make(&k, gs_mtl_tfx_ps(ps, read), ps->colclip_hw ? GS_MTL_TARGET_RGBA16 : GS_MTL_TARGET_RGBA8,
		ps->zclamp || (rnd() & 1), c->colormask.wrgba, &b);
	/* (what reads the attachment does the alpha for itself) */
	if (read == GS_MTL_READ_FETCH && gs_mtl_ps_reads_target(ps) && GS_MTL_BLEND_SRC_A(k.blend) == GS_HW_BLEND_SRC1_ALPHA)
		gs_mtl_pipeline_key_make_bits(&k, k.ps, k.target, k.depth != 0, k.mask,
			(k.blend & ~0x0FF00000u) | (GS_HW_BLEND_CONST_ONE << 20) | (GS_HW_BLEND_CONST_ZERO << 24));
	gs_mtl_pipeline_key_covered(&k);
	for (i = 0; i < s_cover_count[two][read]; i++)
		if (!memcmp(&k, &s_cover[two][read][i], sizeof(k)))
			return true;
	printf("not made ahead: function %u target %u depth %u mask %x blend %08x (read %u)\n", (unsigned)k.ps, (unsigned)k.target,
		(unsigned)k.depth, (unsigned)k.mask, (unsigned)k.blend, (unsigned)read);
	return false;
}

/* (such a device has a float target; it reads the
 * attachment where the core is told so) */
static bool hwb_metal_ok(const gs_hw_draw_config* c, bool barrier, bool has_colclip)
{
	const gs_device_features* f = &s_dev[0].m_features;
	const u32 read              = f->framebuffer_fetch ? GS_MTL_READ_FETCH : GS_MTL_READ_TEXTURE;
	gs_hw_ps_selector ps        = c->ps;
	bool verdict                = (rnd() & 1) != 0 && f->dual_source_blend;
	if (!f->colclip_hw || (f->framebuffer_fetch && !f->texture_barrier))
		return true;
	if (f->framebuffer_fetch)
	{
		/* its float target is never made, and what read the target before
		 * the blending asked for a barrier with it */
		if (has_colclip)
			return true;
		if (!barrier)
			ps.tex_is_fb = ps.fbmask = ps.date = 0;
	}
	if (!hwb_covered(c, &ps, &c->blend, read, verdict && !c->blend_multi_pass.enable))
		return false;
	if (!c->blend_multi_pass.enable)
		return true;
	ps.blend_hw = c->blend_multi_pass.blend_hw;
	ps.dither   = c->blend_multi_pass.dither;
	return hwb_covered(c, &ps, &c->blend_multi_pass.blend, read, verdict);
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 300000;
	u32 seed, i, fails = 0, blended = 0, sw = 0, multi = 0, colclip = 0;

	gs_psm_init();
	gs_util_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_dev_ops.stretch_rect = hwb_stretch_rect;
	for (i = GS_MTL_READ_FETCH; i < GS_MTL_READ_COUNT; i++)
	{
		u32 two;
		for (two = 0; two < 2; two++)
		{
			s_cover_count[two][i] = gs_mtl_cover(true, i, two != 0, s_cover[two][i], GS_MTL_MAX_COVER);
			if (!s_cover_count[two][i])
				fails++;
		}
	}
	side_init(&s_side[0]);
	side_init(&s_side[1]);

	for (seed = 1; seed <= n; seed++)
	{
		hwb_case k;
		bool pa, ba, na, pb, bb, nb, barrier;
		u32 ca, cb;
		gs_hw_draw_config* x;
		gs_hw_draw_config* y;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		make_case(&k);
		copy_side();
		barrier = s_side[0].r->hw.m_conf.require_one_barrier || s_side[0].r->hw.m_conf.require_full_barrier;
		s_dev[0].m_colclip_rt = k.has_colclip ? s_side[0].colclip : NULL;
		s_dev[1].m_colclip_rt = k.has_colclip ? s_side[1].colclip : NULL;

		pa = k.DATE_PRIMID;
		ba = k.DATE_BARRIER;
		na = k.new_scale;
		s_cur = 0;
		g_gs_device_c = &s_dev[0];
		s_calls = 0;
		gs_hw_emulate_blending(s_side[0].r, k.amin, k.amax, k.DATE, &pa, &ba, s_side[0].rt, k.can_scale, &na);
		ca = s_calls;

		pb = k.DATE_PRIMID;
		bb = k.DATE_BARRIER;
		nb = k.new_scale;
		s_cur = 1;
		g_gs_device_c = &s_dev[1];
		s_calls = 0;
		ref_emulate_blending(s_side[1].r, k.amin, k.amax, k.DATE, &pb, &bb, s_side[1].rt, k.can_scale, &nb);
		cb = s_calls;

		x = &s_side[0].r->hw.m_conf;
		y = &s_side[1].r->hw.m_conf;
		blended += x->blend.enable;
		sw      += (x->ps.blend_a | x->ps.blend_b | x->ps.blend_d) != 0;
		multi   += x->blend_multi_pass.enable;
		colclip += x->ps.colclip | x->ps.colclip_hw;
		{
			/* the target's texture by which it is */
			const u32 ida = hwb_tex_id(x->rt), idb = hwb_tex_id(y->rt);
			int bad = 0;
			x->rt = y->rt = NULL;
			bad |= memcmp(x, y, sizeof(*x)) != 0;
			bad |= (ida != idb) << 1;
			bad |= (pa != pb || ba != bb || na != nb) << 2;
			bad |= (ca != cb) << 3;
			bad |= (s_side[0].rt->m_rt_alpha_scale != s_side[1].rt->m_rt_alpha_scale) << 4;
			bad |= (hwb_tex_id(s_dev[0].m_colclip_rt) != hwb_tex_id(s_dev[1].m_colclip_rt)) << 5;
			bad |= (memcmp(&s_side[0].r->gs.m_vt.m_alpha, &s_side[1].r->gs.m_vt.m_alpha, sizeof(struct gs_vt_alpha)) != 0) << 6;
			bad |= !hwb_metal_ok(x, barrier, k.has_colclip) << 7;
			if (bad && fails++ < 12)
				printf("FAIL seed %u: differs in %02x\n", seed, (unsigned)bad);
		}
	}
	side_free(&s_side[0]);
	side_free(&s_side[1]);
	printf("%s: gshwblend, %u draws (%u blended in hardware, %u in the shader, %u in two passes, %u colour clipped), "
		"%u differ\n", fails ? "FAIL" : "PASS", n, blended, sw, multi, colclip, fails);
	return fails != 0;
}
