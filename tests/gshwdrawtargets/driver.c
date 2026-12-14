/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawTargets.c against the C++ it replaces (reference.cpp). A
 * draw that has its texture finds its targets, from registers, a trace, a
 * source and the earlier parts' flags all random: a scaled sprite's
 * edges snapped or not (shuffles, offsets, 16-bit on 16-bit, a field
 * shown whole), its size grown or not for a black draw, the rect clamped
 * to it, the scale drawn at (down, up, kept for a copy, a shuffle's,
 * native for a palette drawn), and the colour and depth targets found,
 * made, or not made (a clear with none done in memory, the draw dropped).
 * What the part asks of the rest of the renderer and the texture cache
 * are stand-ins that answer the same for both sides; the queries count
 * whichever order they come in, the calls that change something in the
 * order made. Both take the same call from the same state; whether the
 * draw goes on, what is handed on, the rects, the renderer's and the
 * source's fields and every call made must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS.h"
#include "GS/GSDrawQuery.h"
#include "GS/GSPCRTC.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCCreate.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCLookup.h"
#include "GS/Renderers/HW/GSTCSurface.h"

bool ref_draw_targets(gs_renderer_hw* r, gs_hw_draw_start* d);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
int gs_state_n;
int lrps2_patch_fields_shown_whole;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static gs_local_memory s_lm;
static const int s_env_tag[2] = {1, 2};
static void RETRO_CALLCONV hwg_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwg_log;

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }
static float rnd_f(float lo, float hi) { return lo + (hi - lo) * (float)rnd_n(1u << 16) / 65536.0f; }
static void rnd_bytes(void* p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		((u8*)p)[i] = (u8)rnd();
}

/* the colour found, the depth found, the colour made, the depth made, the
 * source's target, a sub-target seeded */
#define HWG_NTGT 6
typedef struct hwg_side
{
	gs_renderer_hw* r;
	gs_tc_target* tgt[HWG_NTGT];
	gs_texture* tex[HWG_NTGT];
	gs_tc_source* src;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
} hwg_side;
static hwg_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	bool possible, sample_map, magnifies, keeps_layout, discard_rgb, discard_alpha;
	float tex_scale;
	int scaling, t_size[2], valid_size[2], res_x;
	u32 clear_color, clear_depth;
	bool rt_found, ds_found, rt_made, ds_made, seed_calls;
	int amin, amax;
} s_a;

static u32 s_calls, s_queries;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hq(u32 v) { s_queries += v * 2654435761u; }
static void hhf(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	hh(u);
}
static u32 hwg_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < HWG_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hwg_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWG_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static gs_renderer_hw* hwg_r(void) { return s_side[s_cur].r; }

/* --- the queries: counted in any order ---------------------------------- */
bool gs_hw_is_possible_channel_shuffle(const gs_renderer_hw* r) { hq(1u + (r == hwg_r())); return s_a.possible; }
bool gs_hw_is_sample_map_draw(gs_renderer_hw* r, const gs_tc_source* tex)
{
	hq(3u + (r == hwg_r()) + 2u * (tex == s_side[s_cur].src));
	return s_a.sample_map;
}
bool gs_hw_magnifies_texture(const gs_renderer_hw* r) { hq(7u + (r == hwg_r())); return s_a.magnifies; }
bool gs_hw_shuffle_keeps_layout(const gs_renderer_hw* r) { hq(9u + (r == hwg_r())); return s_a.keeps_layout; }
float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r) { hq(11u + (r == hwg_r())); return s_a.tex_scale; }
int gs_hw_is_scaling_draw(gs_renderer_hw* r, const gs_tc_source* src, bool no_gaps)
{
	hq(13u + (r == hwg_r()) + 2u * (src == s_side[s_cur].src) + 4u * no_gaps);
	return s_a.scaling;
}
bool gs_hw_is_discarding_dst_rgb(gs_renderer_hw* r) { hq(21u + (r == hwg_r())); return s_a.discard_rgb; }
bool gs_hw_is_discarding_dst_alpha(const gs_renderer_hw* r) { hq(23u + (r == hwg_r())); return s_a.discard_alpha; }
u32 gs_hw_constant_clear_color(const gs_renderer_hw* r) { hq(25u + (r == hwg_r())); return s_a.clear_color; }
u32 gs_hw_constant_clear_depth(const gs_renderer_hw* r) { hq(27u + (r == hwg_r())); return s_a.clear_depth; }
gs_point gs_pcrtc_resolution(const gs_pcrtc* p)
{
	gs_point res;
	hq(29u + (p == &hwg_r()->gs.PCRTCDisplays));
	res.x = s_a.res_x;
	res.y = 448;
	return res;
}
void gs_hw_get_valid_size(gs_renderer_hw* r, const gs_tc_source* tex, int size[2])
{
	hq(31u + (r == hwg_r()) + 2u * (tex == s_side[s_cur].src));
	size[0] = s_a.valid_size[0];
	size[1] = s_a.valid_size[1];
}
const gs_tc_lookup_env* gs_tc_lookup_env_of(gs_tc* tc)
{
	hq(37u + (tc == &s_tc));
	return (const gs_tc_lookup_env*)(const void*)&s_env_tag[0];
}
const gs_tc_create_env* gs_tc_create_env_of(gs_tc* tc)
{
	hq(39u + (tc == &s_tc));
	return (const gs_tc_create_env*)(const void*)&s_env_tag[1];
}

/* --- the calls that change something: hashed in order ------------------- */
void gs_hw_snap_sprite_edges(gs_renderer_hw* r, bool centre_linear, bool target_copy)
{
	int* const mr = (int*)(void*)&r->gs.m_r;
	hh(1u);
	hh(r == hwg_r());
	hh(centre_linear);
	hh(target_copy);
	/* (a snap moves the rect: the scissor is applied to it after) */
	mr[0] -= 3;
	mr[2] += 5;
}
void gs_draw_calc_alpha_min_max(const gs_draw_query* q, int tex_min, int tex_max)
{
	struct gs_vertex_trace* const vt = (struct gs_vertex_trace*)(void*)q->vt;
	hh(2u);
	hh(vt == &hwg_r()->gs.m_vt);
	hh((u32)tex_min);
	hh((u32)tex_max);
	vt->m_alpha.min = s_a.amin;
	vt->m_alpha.max = s_a.amax;
	vt->m_alpha.valid = true;
}
void gs_hw_get_target_size(gs_renderer_hw* r, const gs_tc_source* tex, bool can_expand, int size[2])
{
	hh(3u);
	hh(r == hwg_r());
	hh(tex == s_side[s_cur].src);
	hh(can_expand);
	size[0] = s_a.t_size[0];
	size[1] = s_a.t_size[1];
}
gs_tc_target* gs_tc_find_target(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a)
{
	u32 i;
	hh(4u);
	hh((const void*)e == (const void*)&s_env_tag[0]);
	hh((u32)a->TEX0.U64);
	hh((u32)(a->TEX0.U64 >> 32));
	hh(a->base_block);
	hh(a->vm_bytes);
	hh((u32)a->size[0]);
	hh((u32)a->size[1]);
	hhf(a->scale);
	hh((u32)a->type);
	hh(a->used);
	hh(a->fbmask);
	hh(a->is_frame);
	hh(a->preload);
	hh(a->preserve_rgb);
	hh(a->preserve_alpha);
	for (i = 0; i < 4; i++)
		hh((u32)a->draw_rect[i]);
	hh(a->is_shuffle);
	hh(a->possible_clear);
	hh(a->preserve_scale);
	hh(hwg_tgt_id(a->keep));
	hh(hwg_tgt_id(a->in_use));
	if (a->type == GS_TC_RENDER_TARGET)
		return s_a.rt_found ? s_side[s_cur].tgt[0] : NULL;
	return s_a.ds_found ? s_side[s_cur].tgt[1] : NULL;
}
static gs_tc_target* hwg_new(u32 kind, const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src)
{
	u32 i;
	hh(kind);
	hh((const void*)e == (const void*)&s_env_tag[1]);
	hh((u32)TEX0.U64);
	hh((u32)(TEX0.U64 >> 32));
	hh((u32)size[0]);
	hh((u32)size[1]);
	hh((u32)valid_size[0]);
	hh((u32)valid_size[1]);
	hhf(scale);
	hh((u32)type);
	hh(used);
	hh(fbmask);
	hh(is_frame);
	hh(preload);
	hh(preserve_target);
	for (i = 0; i < 4; i++)
		hh((u32)draw_rect[i]);
	hh(src == s_side[s_cur].src);
	if (type == GS_TC_RENDER_TARGET)
		return s_a.rt_made ? s_side[s_cur].tgt[2] : NULL;
	return s_a.ds_made ? s_side[s_cur].tgt[3] : NULL;
}
gs_tc_target* gs_tc_new_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src)
{
	return hwg_new(5u, e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target, draw_rect, src);
}
gs_tc_target* gs_tc_new_target_at(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src, u32 bp, u32 bytes)
{
	hh(bp);
	hh(bytes);
	return hwg_new(6u, e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target, draw_rect, src);
}
void gs_tc_target_update(gs_tc_target* t, bool cannot_scale)
{
	hh(7u);
	hh(hwg_tgt_id(t));
	hh(cannot_scale);
}
void gs_tc_seed_sub_target(gs_fast_list* rts, gs_tc_target* rt, gs_tc_update_fn update, void* ctx)
{
	hh(8u);
	hh(rts == &s_tc.dst[GS_TC_RENDER_TARGET]);
	hh(hwg_tgt_id(rt));
	hh(ctx == (void*)&s_tc);
	/* (a sub-target seeded: brought up to date through the callback) */
	if (s_a.seed_calls)
		update(ctx, s_side[s_cur].tgt[5]);
}
bool gs_hw_try_gs_mem_clear(gs_renderer_hw* r, bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp, bool no_ds,
	bool preserve_z, bool invalidate_z, u32 ds_end_bp)
{
	hh(9u);
	hh(r == hwg_r());
	hh(no_rt);
	hh(preserve_rt);
	hh(invalidate_rt);
	hh(rt_end_bp);
	hh(no_ds);
	hh(preserve_z);
	hh(invalidate_z);
	hh(ds_end_bp);
	return true;
}
void gs_hw_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src)
{
	hh(10u);
	hh(r == hwg_r());
	hh(invalidate_temp_src);
}
/* (GSRendererHWQuery.c's, as it is) */
const struct gs_vt_alpha* gs_hw_alpha_min_max(gs_renderer_hw* r)
{
	if (!r->gs.m_vt.m_alpha.valid)
	{
		const gs_draw_query q = gs_state_draw_query(&r->gs);
		gs_draw_calc_alpha_min_max(&q, 0, GS_INVALID_ALPHA_MINMAX);
	}
	return &r->gs.m_vt.m_alpha;
}

static void* hwg_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

/* A target as the case has it */
typedef struct hwg_tgt_in
{
	float scale;
	gs_point usize;
	bool alpha_low, alpha_high, downscaled, b32;
	u8 psm, tbw;
	u32 base_block;
	int last_draw;
} hwg_tgt_in;

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static GSDrawingEnvironment env0;
	static gs_drawing_context ctx0;
	static GIFRegPRIM prim0;
	static gs_hw_cached_ctx cc0;
	u32 seed, i, fails = 0, calls = 0, gone_on = 0, snapped = 0, rt_made = 0, ds_made = 0, cleared = 0, scaled = 0, kept = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];
	s_tc.host.mem = &s_lm;
	for (k = 0; k < 2; k++)
	{
		hwg_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwg_alloc(sizeof(gs_renderer_hw));
		for (i = 0; i < HWG_NTGT; i++)
		{
			s->tgt[i] = (gs_tc_target*)hwg_alloc(sizeof(gs_tc_target));
			s->tex[i] = (gs_texture*)hwg_alloc(sizeof(gs_texture));
		}
		s->src = (gs_tc_source*)hwg_alloc(sizeof(gs_tc_source));
		s->ctx = (gs_drawing_context*)hwg_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hwg_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hwg_alloc(sizeof(GSDrawingEnvironment));
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_hw_draw_start d0;
		hwg_tgt_in tin[HWG_NTGT];
		int m_r[4], sc[4];
		float pmin[4], pmax[4], tmin[4], tmax[4];
		u32 vm_bytes, primclass, filter, gaps, ts_type, split_pages;
		bool has_src, src_target, src_direct, src_from_rt, src_palette, src_from_null, channel_shuffle, process_texture,
			alpha_valid;
		float src_scale;
		u8 src_psm, src_from_tbw;
		u32 src_base;
		struct
		{
			bool ret;
			gs_hw_draw_start d;
			int m_r[4], m_r_ns[4];
			bool downscale_source, field_rows;
			u32 last_fbp, last_tbw, last_end;
			gs_point last_pgs;
			u32 src_tex;
			float src_scale;
			gs_point src_usize;
			u32 calls, queries;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the settings */
		GSConfig.UpscaleMultiplier = rnd_n(3) == 0 ? 1.0f : (float)(2 + rnd_n(3));
		GSConfig.UserHacks_MergePPSprite = rnd_n(4) == 0;
		GSConfig.UserHacks_HalfPixelOffset = (int)rnd_n(5);
		GSConfig.UserHacks_NativeScaling = (int)rnd_n(3);
		GSConfig.UserHacks_NativePaletteDraw = rnd_n(3) == 0;
		GSConfig.PreloadFrameWithGSData = rnd_n(2);
		lrps2_patch_fields_shown_whole = rnd_n(2);
		vm_bytes = rnd_n(3) == 0 ? 2u * VM_SIZE : VM_SIZE;
		gs_state_n = (int)rnd_n(4);

		/* the registers */
		rnd_bytes(&env0, sizeof(env0));
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		rnd_bytes(&prim0, sizeof(prim0));
		rnd_bytes(&cc0, sizeof(cc0));
		ctx0.ALPHA.A = rnd_n(3);
		ctx0.ALPHA.B = rnd_n(3);
		ctx0.ALPHA.C = rnd_n(3);
		ctx0.ALPHA.D = rnd_n(3);
		ctx0.ALPHA.FIX = rnd_n(2) ? 0 : rnd_n(256);
		env0.COLCLAMP.CLAMP = rnd_n(2);
		cc0.FRAME.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT32 : PSMCT16) : rnd_n(64);
		cc0.TEX0.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT32 : PSMCT16) : rnd_n(64);
		cc0.FRAME.FBP = rnd_n(0x200);
		cc0.FRAME.FBW = rnd_n(3) == 0 ? 1 + rnd_n(4) : rnd_n(16);
		cc0.ZBUF.ZBP = rnd_n(3) == 0 ? cc0.FRAME.FBP : rnd_n(0x200);
		cc0.ZBUF.ZMSK = rnd_n(2);
		cc0.TEST.ZTE = rnd_n(2);
		cc0.TEST.ZTST = rnd_n(4);
		if (rnd_n(2))
			cc0.TEX0.TBP0 = cc0.FRAME.FBP << 5;
		for (i = 0; i < 4; i++)
		{
			pmin[i] = rnd_n(3) == 0 ? (float)rnd_n(640) : rnd_f(-16.0f, 700.0f);
			pmax[i] = pmin[i] + rnd_f(0.0f, 600.0f);
			tmin[i] = rnd_n(3) == 0 ? pmin[i] + rnd_f(0.0f, 0.9f) : rnd_f(-16.0f, 700.0f);
			tmax[i] = rnd_n(3) == 0 ? pmax[i] + rnd_f(0.0f, 0.9f) : tmin[i] + rnd_f(0.0f, 1200.0f);
		}
		if (rnd_n(3) == 0)
		{
			/* a copy: the texels at the pixels, a fraction on, one lane
			 * off now and then */
			for (i = 0; i < 4; i++)
			{
				tmin[i] = pmin[i] + rnd_f(0.0f, 0.9f);
				tmax[i] = pmax[i] + rnd_f(0.0f, 0.9f);
			}
			if (rnd_n(2))
			{
				const u32 lane = rnd_n(8);
				if (lane < 4)
					tmin[lane] += 1.0f;
				else
					tmax[lane - 4] += 1.0f;
			}
		}
		if (rnd_n(4) == 0)
		{
			/* a field shown whole at its edge: 1.5 texel rows a line */
			pmax[1] = pmin[1] + 2.0f;
			tmax[1] = tmin[1] + (rnd_n(2) ? 3.0f : 3.25f);
		}
		m_r[0] = (int)rnd_n(700) - 20;
		m_r[1] = (int)rnd_n(700) - 20;
		m_r[2] = m_r[0] + (int)rnd_n(1100);
		m_r[3] = rnd_n(4) == 0 ? 1023 + (int)rnd_n(3) - 1 : m_r[1] + (int)rnd_n(1100);
		sc[0] = (int)rnd_n(64);
		sc[1] = (int)rnd_n(64);
		sc[2] = sc[0] + (int)rnd_n(1100);
		sc[3] = sc[1] + (int)rnd_n(1100);
		primclass = rnd_n(2) ? GS_SPRITE_CLASS : rnd_n(4);
		filter = rnd_n(16);
		gaps = rnd_n(2) ? GS_GAPS_FULL_COVER : rnd_n(4);
		ts_type = rnd_n(2) ? 0 : rnd_n(4);
		split_pages = rnd_n(3) == 0 ? rnd_n(3) : 0;
		channel_shuffle = rnd_n(4) == 0;
		process_texture = rnd_n(3) != 0;
		alpha_valid = rnd_n(2) != 0;

		/* the targets, the source */
		for (i = 0; i < HWG_NTGT; i++)
		{
			tin[i].scale = rnd_n(3) == 0 ? 1.0f : rnd_n(2) ? (float)(2 + rnd_n(3)) : rnd_f(0.5f, 4.0f);
			tin[i].usize.x = 1 + (int)rnd_n(1024);
			tin[i].usize.y = 1 + (int)rnd_n(1024);
			tin[i].alpha_low = rnd_n(2) != 0;
			tin[i].alpha_high = rnd_n(2) != 0;
			tin[i].downscaled = rnd_n(2) != 0;
			tin[i].b32 = rnd_n(2) != 0;
			tin[i].psm = (u8)(rnd_n(2) ? PSMCT32 : rnd_n(64));
			tin[i].tbw = (u8)rnd_n(16);
			tin[i].base_block = rnd_n(0x4000);
			tin[i].last_draw = (int)rnd_n(5);
		}
		has_src = rnd_n(4) != 0;
		src_target = rnd_n(2) != 0;
		src_direct = rnd_n(2) != 0;
		src_from_rt = rnd_n(3) == 0;
		src_from_null = rnd_n(6) == 0;
		src_palette = rnd_n(3) == 0;
		src_scale = rnd_n(2) ? 1.0f : rnd_f(0.5f, 4.0f);
		src_psm = (u8)(rnd_n(3) == 0 ? PSMT8 : rnd_n(64));
		src_from_tbw = (u8)rnd_n(16);
		src_base = rnd_n(2) ? (u32)(cc0.FRAME.FBP << 5) : rnd_n(0x4000);

		/* the earlier parts' */
		memset(&d0, 0, sizeof(d0));
		d0.draw_fm = rnd();
		d0.draw_no_rt = rnd_n(5) == 0;
		d0.draw_no_ds = rnd_n(2) != 0;
		d0.draw_sprite_tex = rnd_n(2) != 0;
		d0.draw_mem_clear = rnd_n(2) ? 0 : 1 + (int)rnd_n(2);
		d0.draw_not_writing_to_all = rnd_n(2) != 0;
		d0.draw_preserve_depth = rnd_n(2) != 0;
		d0.draw_frame_end_bp = (cc0.FRAME.FBP << 5) + rnd_n(0x800);
		d0.draw_tex_is_rt = rnd_n(2) != 0;
		d0.draw_preserve_rt_rgb = rnd_n(2) != 0;
		d0.draw_preserve_rt_alpha = rnd_n(2) != 0;
		d0.draw_preserve_rt_color = d0.draw_preserve_rt_rgb || d0.draw_preserve_rt_alpha;
		d0.draw_force_preload = rnd_n(2) != 0;

		/* the answers */
		s_a.possible = rnd_n(4) == 0;
		s_a.sample_map = rnd_n(2) != 0;
		s_a.magnifies = rnd_n(2) != 0;
		s_a.keeps_layout = rnd_n(2) != 0;
		s_a.discard_rgb = rnd_n(2) != 0;
		s_a.discard_alpha = rnd_n(2) != 0;
		s_a.tex_scale = rnd_n(3) == 0 ? 1.0f : (float)(2 + rnd_n(3));
		s_a.scaling = (int)rnd_n(4) - 1;
		s_a.t_size[0] = 1 + (int)rnd_n(1100);
		s_a.t_size[1] = rnd_n(3) == 0 ? s_a.t_size[0] + (int)rnd_n(4) - 1 : 1 + (int)rnd_n(1100);
		s_a.valid_size[0] = (int)rnd_n(1024);
		s_a.valid_size[1] = (int)rnd_n(1024);
		s_a.res_x = rnd_n(3) == 0 ? (int)(cc0.FRAME.FBW * 128u + rnd_n(2) * 2u) : rnd_n(2) ? 640 : (int)rnd_n(2048);
		s_a.clear_color = rnd_n(2) ? 0 : rnd();
		s_a.clear_depth = rnd_n(2) ? 0 : rnd();
		s_a.rt_found = rnd_n(2) != 0;
		s_a.ds_found = rnd_n(2) != 0;
		s_a.rt_made = rnd_n(6) != 0;
		s_a.ds_made = rnd_n(6) != 0;
		s_a.seed_calls = rnd_n(2) != 0;
		s_a.amin = (int)rnd_n(256);
		if (rnd_n(3) == 0)
			s_a.amin = 128;
		s_a.amax = s_a.amin + (int)rnd_n(256 - (u32)s_a.amin);

		/* (a channel shuffle that does not keep the layout reads the
		 * source: with one) */
		if (channel_shuffle && !s_a.keeps_layout)
			has_src = true;
		/* (a downscale or a copy at the source's scale reads its target:
		 * with one) */
		if ((s_a.scaling > 0 || s_a.scaling < 0) && has_src)
			src_from_null = false;
		if (s_a.scaling > 0 && !has_src)
			s_a.scaling = 0;
		if (s_a.scaling < 0 && !has_src && d0.draw_mem_clear != 1)
			s_a.scaling = 0;

		for (k = 0; k < 2; k++)
		{
			hwg_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_tc_source* const src = s->src;
			gs_hw_draw_start d = d0;

			s_lm.m_vm_bytes = vm_bytes;
			for (i = 0; i < HWG_NTGT; i++)
			{
				gs_tc_target* const t = s->tgt[i];
				memset(t, 0, sizeof(*t));
				t->m_texture = (GS_TC_TEX*)s->tex[i];
				t->m_scale = tin[i].scale;
				t->m_unscaled_size = tin[i].usize;
				t->m_valid_alpha_low = tin[i].alpha_low;
				t->m_valid_alpha_high = tin[i].alpha_high;
				t->m_downscaled = tin[i].downscaled;
				t->m_32_bits_fmt = tin[i].b32;
				t->m_TEX0.PSM = tin[i].psm;
				t->m_TEX0.TBW = tin[i].tbw;
				t->m_base_block = tin[i].base_block;
				t->m_end_block = tin[i].base_block + 0x100;
				t->m_last_draw = tin[i].last_draw;
			}
			memset(src, 0, sizeof(*src));
			src->m_texture = (GS_TC_TEX*)s->tex[4];
			src->m_target = src_target;
			src->m_target_direct = src_direct;
			src->m_from_target = src_from_null ? NULL : src_from_rt ? s->tgt[0] : s->tgt[4];
			src->m_palette = src_palette ? (GS_TC_TEX*)s->tex[5] : NULL;
			src->m_scale = src_scale;
			src->m_TEX0.PSM = src_psm;
			src->m_base_block = src_base;
			src->m_from_target_TEX0.TBW = src_from_tbw;
			d.draw_src = has_src ? src : NULL;

			*s->env = env0;
			*s->ctx = ctx0;
			memcpy(&s->ctx->scissor.in, sc, sizeof(sc));
			*s->prim = prim0;
			memset(&r->gs.m_mem, 0, sizeof(r->gs.m_mem));
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;
			r->gs.m_draw_env = s->env;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			memcpy(&r->gs.m_r, m_r, sizeof(m_r));
			memset(&r->gs.m_r_no_scissor, 0x11, sizeof(r->gs.m_r_no_scissor));
			memcpy(&r->gs.m_vt.m_min.p, pmin, sizeof(pmin));
			memcpy(&r->gs.m_vt.m_max.p, pmax, sizeof(pmax));
			memcpy(&r->gs.m_vt.m_min.t, tmin, sizeof(tmin));
			memcpy(&r->gs.m_vt.m_max.t, tmax, sizeof(tmax));
			r->gs.m_vt.m_primclass = (GS_PRIM_CLASS)primclass;
			r->gs.m_vt.m_filter.value = filter;
			r->gs.m_vt.m_alpha.valid = alpha_valid;
			r->gs.m_vt.m_alpha.min = 0;
			r->gs.m_vt.m_alpha.max = 200;
			r->gs.m_primitive_covers_without_gaps = (int)gaps;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_process_texture = process_texture;
			r->gs.m_downscale_source = true;

			r->hw.m_cached_ctx = cc0;
			r->hw.m_texture_shuffle_info.type = (int)ts_type;
			r->hw.m_split_texture_shuffle_pages = split_pages;
			r->hw.m_field_rows = true;
			r->hw.m_last_channel_shuffle_fbp = 1;
			r->hw.m_last_channel_shuffle_tbw = 2;
			r->hw.m_last_channel_shuffle_end_block = 3;
			r->hw.m_last_channel_shuffle_pgs.x = r->hw.m_last_channel_shuffle_pgs.y = 4;

			s_cur = k;
			s_calls = 0;
			s_queries = 0;
			memset(&out[k], 0, sizeof(out[k]));
			out[k].ret = k == 0 ? gs_hw_draw_targets(r, &d) : ref_draw_targets(r, &d);
			if (out[k].ret)
			{
				out[k].d = d;
				out[k].d.draw_src = NULL;
				out[k].d.draw_rt = (gs_tc_target*)(size_t)hwg_tgt_id(d.draw_rt);
				out[k].d.draw_ds = (gs_tc_target*)(size_t)hwg_tgt_id(d.draw_ds);
			}
			memcpy(out[k].m_r, &r->gs.m_r, sizeof(out[k].m_r));
			memcpy(out[k].m_r_ns, &r->gs.m_r_no_scissor, sizeof(out[k].m_r_ns));
			out[k].downscale_source = r->gs.m_downscale_source;
			out[k].field_rows = r->hw.m_field_rows;
			out[k].last_fbp = r->hw.m_last_channel_shuffle_fbp;
			out[k].last_tbw = r->hw.m_last_channel_shuffle_tbw;
			out[k].last_end = r->hw.m_last_channel_shuffle_end_block;
			out[k].last_pgs = r->hw.m_last_channel_shuffle_pgs;
			out[k].src_tex = hwg_tex_id(src->m_texture);
			out[k].src_scale = src->m_scale;
			out[k].src_usize = src->m_unscaled_size;
			out[k].calls = s_calls;
			out[k].queries = s_queries;
		}
		calls++;
		gone_on += out[0].ret;
		snapped += out[0].m_r_ns[0] != 0x11111111;
		rt_made += out[0].ret && out[0].d.draw_rt == (gs_tc_target*)(size_t)3;
		ds_made += out[0].ret && out[0].d.draw_ds == (gs_tc_target*)(size_t)4;
		cleared += !out[0].ret && !s_a.rt_found && d0.draw_mem_clear;
		scaled += out[0].downscale_source;
		kept += out[0].ret && out[0].src_tex != 5;
		if (memcmp(&out[0], &out[1], sizeof(out[0])) != 0 && fails++ < 12)
			printf("FAIL seed %u\n", seed);
	}
	printf("%s: gshwdrawtargets, %u draws (%u go on, %u snapped, %u colour targets made, %u depth targets made, %u "
		   "clears or failures without a target, %u downscaled sources, %u sources moved to their target), %u differ\n",
		fails ? "FAIL" : "PASS", calls, gone_on, snapped, rt_made, ds_made, cleared, scaled, kept, fails);
	return fails != 0;
}
