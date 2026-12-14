/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawFinish.c against the C++ it replaces (reference.cpp). A
 * draw with its targets and source finishes, from registers, vertices, a
 * source, targets, settings and the earlier parts' results all random: a
 * clear on the targets that skips the draw or not, the targets' dirty
 * areas brought up (by age, shuffle, or a dirty area in the rect; the
 * alpha that keeps it unscaled), a shared source's texture followed, the
 * game's hook and the FMV blit ending the draw, the sprite fixes for
 * upscaling (half a pixel, rounding linear or nearest), the draw sent
 * (changing the shuffle state, as a draw can), the old targets of a double
 * buffer and what the draw wrote invalidated, the targets marked drawn.
 * What the part asks of the rest of the renderer and the texture cache are
 * stand-ins that answer the same for both sides; the queries count
 * whichever order they come in, the calls that change something in the
 * order made. Both take the same call from the same state; the vertices,
 * the targets' and source's fields, the trace's alpha and every call made
 * must match. */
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
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCInvalidate.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/Common/GSDirtyRect.h"
#include "GS/Renderers/Common/GSTextureBase.h"
#include "GS/gs_vector.h"

void ref_draw_finish(gs_renderer_hw* r, gs_hw_draw_start* d);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
int gs_state_n;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static const int s_env_tag = 1;
static const int s_drop_tag = 2;
static void RETRO_CALLCONV hwf_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwf_log;

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }
static void rnd_bytes(void* p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++)
		((u8*)p)[i] = (u8)rnd();
}

/* the colour target, the depth target, the source's, an old one of each */
#define HWF_NTGT 5
#define HWF_NVTX 10
typedef struct hwf_side
{
	gs_renderer_hw* r;
	gs_tc_target* tgt[HWF_NTGT];
	gs_texture* tex[HWF_NTGT + 1]; /* the targets', the source's own */
	gs_tc_source* src;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
	union gs_vertex* vtx;
} hwf_side;
static hwf_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	bool skip, oi_ret, fmv, upscale, sample_map;
	u32 shuffle_fbmsk;
	int dirty[4];
	int amax;
	int ts_after;        /* the shuffle a draw leaves: -1 as it was */
	int channel_after;   /* the channel shuffle flag it leaves: -1 as was */
} s_a;

static u32 s_calls, s_queries;
static bool s_fbmsk_seen;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hq(u32 v) { s_queries += v * 2654435761u; }
static void hh_rect(const int r[4])
{
	hh((u32)r[0]);
	hh((u32)r[1]);
	hh((u32)r[2]);
	hh((u32)r[3]);
}
static u32 hwf_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < HWF_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hwf_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWF_NTGT + 1; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static gs_renderer_hw* hwf_r(void) { return s_side[s_cur].r; }

/* --- the queries --------------------------------------------------------- */
bool gs_hw_can_upscale(void)
{
	hq(1u);
	return s_a.upscale;
}
bool gs_hw_is_sample_map_draw(gs_renderer_hw* r, const gs_tc_source* tex)
{
	hq(3u + (r == hwf_r()) + 2u * (tex == s_side[s_cur].src));
	return s_a.sample_map;
}
u32 gs_hw_texture_shuffle_fbmsk(const gs_renderer_hw* r)
{
	/* (a pure query: the C asks once what the C++ asks twice) */
	if (!s_fbmsk_seen)
		hq(7u + (r == hwf_r()));
	s_fbmsk_seen = true;
	return s_a.shuffle_fbmsk;
}
gs_vec4i gs_dirty_total_rect(const gs_dirty_rect* d, size_t n, u32 tex_psm, int w, int h)
{
	hq(9u + (u32)n * 3u + tex_psm * 5u + (u32)w * 7u + (u32)h * 11u + (d != NULL));
	return gs_v4i_loadu(s_a.dirty);
}
const gs_tc_invalidate_env* gs_tc_invalidate_env_of(gs_tc* tc)
{
	hq(13u + (tc == &s_tc));
	return (const gs_tc_invalidate_env*)(const void*)&s_env_tag;
}
const gs_tc_drop_env* gs_tc_drop_env_of(gs_tc* tc)
{
	hq(15u + (tc == &s_tc));
	return (const gs_tc_drop_env*)(const void*)&s_drop_tag;
}

/* --- the calls that change something ------------------------------------- */
void gs_draw_calc_alpha_min_max(const gs_draw_query* q, int tex_min, int tex_max)
{
	struct gs_vt_alpha* const a = &hwf_r()->gs.m_vt.m_alpha;
	hh(1u);
	hh(q->prim == s_side[s_cur].prim);
	hh((u32)tex_min);
	hh((u32)tex_max);
	a->valid = true;
	a->min = 0;
	a->max = s_a.amax;
}
/* (GSRendererHWQuery.c's) */
const struct gs_vt_alpha* gs_hw_alpha_min_max(gs_renderer_hw* r)
{
	if (!r->gs.m_vt.m_alpha.valid)
	{
		const gs_draw_query q = gs_state_draw_query(&r->gs);
		gs_draw_calc_alpha_min_max(&q, 0, GS_INVALID_ALPHA_MINMAX);
	}
	return &r->gs.m_vt.m_alpha;
}
bool gs_hw_try_target_clear(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_target* ds, bool preserve_rt_color, bool preserve_depth)
{
	hh(2u);
	hh(r == hwf_r());
	hh(hwf_tgt_id(rt));
	hh(hwf_tgt_id(ds));
	hh(preserve_rt_color);
	hh(preserve_depth);
	return s_a.skip;
}
void gs_tc_target_update(gs_tc_target* t, bool cannot_scale)
{
	hh(3u);
	hh(hwf_tgt_id(t));
	hh(cannot_scale);
}
static bool hwf_oi(struct gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, gs_tc_source* t)
{
	hh(4u);
	hh(r == hwf_r());
	hh(hwf_tex_id(rt));
	hh(hwf_tex_id(ds));
	hh(t == s_side[s_cur].src);
	return s_a.oi_ret;
}
bool gs_hw_oi_blit_fmv(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_source* tex, const int r_draw[4])
{
	hh(5u);
	hh(r == hwf_r());
	hh(hwf_tgt_id(rt));
	hh(tex == s_side[s_cur].src);
	hh_rect(r_draw);
	return s_a.fmv;
}
void gs_hw_round_sprite_offset_linear(gs_renderer_hw* r)
{
	hh(6u);
	hh(r == hwf_r());
}
void gs_hw_round_sprite_offset_nearest(gs_renderer_hw* r)
{
	hh(7u);
	hh(r == hwf_r());
}
void gs_hw_draw_prims(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_target* ds, gs_tc_source* tex, const gs_tex_minmax* tmm)
{
	hh(8u);
	hh(r == hwf_r());
	hh(hwf_tgt_id(rt));
	hh(hwf_tgt_id(ds));
	hh(tex == s_side[s_cur].src);
	hh((u32)tmm->coverage.x);
	hh((u32)tmm->coverage.y);
	hh((u32)tmm->coverage.z);
	hh((u32)tmm->coverage.w);
	hh(tmm->uses_boundary);
	/* (a draw can end a shuffle, or start one) */
	if (s_a.ts_after >= 0)
		r->hw.m_texture_shuffle_info.type = s_a.ts_after;
	if (s_a.channel_after >= 0)
		r->gs.m_channel_shuffle = s_a.channel_after != 0;
	/* (and the rect may move after: the invalidations take the one drawn) */
	((int*)(void*)&r->gs.m_r)[0] += 3;
	((int*)(void*)&r->gs.m_r)[3] -= 5;
}
void gs_tc_drop_temporary(gs_tc* tc)
{
	hh(9u);
	hh(tc == &s_tc);
}
void gs_tc_invalidate_type(const gs_tc_drop_env* e, int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only,
	const gs_tc_target* keep)
{
	hh(10u);
	hh((const void*)e == (const void*)&s_drop_tag);
	hh((u32)type);
	hh(bp);
	hh(write_psm);
	hh(write_fbmsk);
	hh(dirty_only);
	hh(hwf_tgt_id(keep));
}
void gs_tc_target_update_validity(gs_tc_target* t, const int r[4], bool can_resize)
{
	hh(11u);
	hh(hwf_tgt_id(t));
	hh_rect(r);
	hh(can_resize);
}
void gs_tc_invalidate_write(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int rect[4], bool target,
	const gs_tc_target* keep, u32 fbmsk)
{
	hh(12u);
	hh((const void*)e == (const void*)&s_env_tag);
	hh(bp);
	hh(bw);
	hh(psm);
	hh_rect(rect);
	hh(target);
	hh(hwf_tgt_id(keep));
	hh(fbmsk);
}
void gs_hw_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src)
{
	hh(13u);
	hh(r == hwf_r());
	hh(invalidate_temp_src);
}

static void* hwf_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static gs_drawing_context ctx0;
	static GIFRegPRIM prim0;
	static gs_hw_cached_ctx cc0;
	static gs_tc_target tgt0[HWF_NTGT];
	static union gs_vertex vtx0[HWF_NVTX];
	u32 seed, i, fails = 0, calls = 0, skipped = 0, updated = 0, hooked = 0, aligned = 0, rounded = 0, drawn = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	for (k = 0; k < 2; k++)
	{
		hwf_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwf_alloc(sizeof(gs_renderer_hw));
		for (i = 0; i < HWF_NTGT; i++)
			s->tgt[i] = (gs_tc_target*)hwf_alloc(sizeof(gs_tc_target));
		for (i = 0; i < HWF_NTGT + 1; i++)
			s->tex[i] = (gs_texture*)hwf_alloc(sizeof(gs_texture));
		s->src = (gs_tc_source*)hwf_alloc(sizeof(gs_tc_source));
		s->ctx = (gs_drawing_context*)hwf_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hwf_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hwf_alloc(sizeof(GSDrawingEnvironment));
		s->vtx = (union gs_vertex*)hwf_alloc(sizeof(union gs_vertex) * HWF_NVTX);
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_hw_draw_start d0;
		bool has_rt, has_ds, has_src, has_old_rt, has_old_ds, channel_shuffle, oi, alpha_valid, src_shared, src_from;
		bool src_scaled_indexed, src_on_target;
		int m_r[4], ts_type, primclass;
		u32 vm_bytes, filter, vnext, state_n;
		float rt_scale;
		struct hwf_out
		{
			int age[HWF_NTGT], last_draw[HWF_NTGT];
			bool at_width[HWF_NTGT];
			u32 src_tex;
			union gs_vertex vtx[HWF_NVTX];
			struct gs_vt_alpha alpha;
			u32 calls, queries;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		vm_bytes = rnd_n(3) == 0 ? 2u * VM_SIZE : VM_SIZE;
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		rnd_bytes(&ctx0.offset.fb, sizeof(ctx0.offset.fb));
		rnd_bytes(&ctx0.offset.zb, sizeof(ctx0.offset.zb));
		ctx0.offset.fb.swz.page_shift_x = (u8)(6 + rnd_n(2));
		ctx0.offset.zb.swz.page_shift_x = (u8)(6 + rnd_n(2));
		rnd_bytes(&prim0, sizeof(prim0));
		rnd_bytes(&cc0, sizeof(cc0));
		cc0.FRAME.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT32 : PSMCT24) : rnd_n(64);
		if (rnd_n(2))
			cc0.FRAME.FBMSK &= rnd_n(2) ? 0x00FFFFFFu : 0xFF000000u | (rnd_n(2) ? 0u : 0x00FFFFFFu);
		rnd_bytes(vtx0, sizeof(vtx0));
		if (rnd_n(2))
		{
			/* the first sprite's X half a pixel off, its U aligned */
			vtx0[1].f.XYZ.X = (u16)(((ctx0.XYOFFSET.OFX + (rnd() & ~0xFu)) | 8u) & 0xFFFFu);
			vtx0[1].f.U &= (u16)~0xFu;
			if (rnd_n(2))
				vtx0[2].f.XYZ.X = vtx0[1].f.XYZ.X;
		}
		for (i = 0; i < 4; i++)
			m_r[i] = (int)rnd_n(1100);
		has_rt = rnd_n(5) != 0;
		has_ds = rnd_n(2) != 0;
		has_src = rnd_n(3) != 0;
		has_old_rt = rnd_n(4) == 0;
		has_old_ds = rnd_n(4) == 0;
		src_shared = rnd_n(2) != 0;
		src_from = rnd_n(2) != 0 || src_shared;
		src_scaled_indexed = rnd_n(4) == 0;
		src_on_target = rnd_n(2) != 0;
		ts_type = rnd_n(2) ? 0 : (int)rnd_n(4);
		channel_shuffle = rnd_n(3) == 0;
		oi = rnd_n(4) == 0;
		alpha_valid = rnd_n(2) != 0;
		primclass = rnd_n(2) ? GS_SPRITE_CLASS : (int)rnd_n(4);
		filter = rnd_n(16);
		vnext = rnd_n(HWF_NVTX - 1);
		state_n = rnd_n(100);
		rt_scale = rnd_n(2) ? 1.0f : (rnd_n(2) ? 2.0f : 0.5f);
		GSConfig.UserHacks_DisableSafeFeatures = rnd_n(4) == 0;
		GSConfig.UserHacks_AlignSpriteX = rnd_n(2);
		GSConfig.UserHacks_RoundSprite = (s8)rnd_n(3);

		for (i = 0; i < HWF_NTGT; i++)
		{
			gs_tc_target* const t = &tgt0[i];
			memset(t, 0, sizeof(*t));
			t->m_scale = i == 0 ? rt_scale : 1.0f;
			t->m_unscaled_size.x = 1 + (int)rnd_n(1100);
			t->m_unscaled_size.y = 1 + (int)rnd_n(1100);
			rnd_bytes(&t->m_TEX0, sizeof(t->m_TEX0));
			t->m_TEX0.PSM = rnd_n(2) ? PSMCT32 : rnd_n(64);
			if (rnd_n(2))
				t->m_TEX0.TBW = cc0.FRAME.FBW;
			t->m_base_block = rnd_n(0x4000);
			t->m_dirty.count = rnd_n(3);
			t->m_last_draw = (int)state_n + (int)rnd_n(3) - 1;
			t->m_age = 5;
			t->m_drawn_at_width = rnd_n(2) != 0;
		}

		memset(&d0, 0, sizeof(d0));
		d0.draw_fm = rnd_n(2) ? 0u : rnd();
		d0.draw_fm_mask = rnd_n(2) ? 0xFFFFFFFFu : rnd();
		if (rnd_n(4) == 0)
			d0.draw_fm = d0.draw_fm_mask;
		d0.draw_zm = rnd_n(3) == 0 ? 0xffffffffu : rnd();
		d0.draw_mem_clear = rnd_n(2) ? 0 : (int)rnd_n(4);
		d0.draw_preserve_depth = rnd_n(2) != 0;
		d0.draw_preserve_rt_color = rnd_n(2) != 0;
		d0.draw_can_update_size = rnd_n(2) != 0;
		d0.draw_sprite_tex = rnd_n(2) != 0;
		d0.draw_resolution.x = (int)rnd_n(800);
		d0.draw_resolution.y = rnd_n(2) ? m_r[3] / 2 + (int)rnd_n(3) - 1 : (int)rnd_n(800);
		d0.draw_tmm.coverage.x = (int)rnd_n(64);
		d0.draw_tmm.coverage.y = (int)rnd_n(64);
		d0.draw_tmm.coverage.z = (int)rnd_n(1024);
		d0.draw_tmm.coverage.w = (int)rnd_n(1024);
		d0.draw_tmm.uses_boundary = (u8)rnd_n(16);

		s_a.skip = rnd_n(3) == 0;
		s_a.oi_ret = rnd_n(4) != 0;
		s_a.fmv = rnd_n(8) != 0;
		s_a.upscale = rnd_n(3) != 0;
		s_a.sample_map = rnd_n(4) == 0;
		s_a.shuffle_fbmsk = rnd();
		for (i = 0; i < 4; i++)
			s_a.dirty[i] = (int)rnd_n(1200);
		s_a.amax = (int)rnd_n(256);
		s_a.ts_after = rnd_n(2) ? -1 : (int)rnd_n(3);
		s_a.channel_after = rnd_n(2) ? -1 : (int)rnd_n(2);

		for (k = 0; k < 2; k++)
		{
			hwf_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_hw_draw_start d = d0;

			for (i = 0; i < HWF_NTGT; i++)
			{
				*s->tgt[i] = tgt0[i];
				s->tgt[i]->m_texture = (GS_TC_TEX*)s->tex[i];
			}
			memset(s->src, 0, sizeof(*s->src));
			s->src->m_shared_texture = src_shared;
			s->src->m_scaled_indexed = src_scaled_indexed;
			s->src->m_from_target = src_from ? s->tgt[2] : NULL;
			s->src->m_texture = (GS_TC_TEX*)(src_on_target ? s->tex[2] : s->tex[HWF_NTGT]);
			d.draw_src = has_src ? s->src : NULL;
			d.draw_rt = has_rt ? s->tgt[0] : NULL;
			d.draw_ds = has_ds ? s->tgt[1] : NULL;
			d.draw_old_rt = has_old_rt ? s->tgt[3] : NULL;
			d.draw_old_ds = has_old_ds ? s->tgt[4] : NULL;

			*s->ctx = ctx0;
			*s->prim = prim0;
			memcpy(s->vtx, vtx0, sizeof(vtx0));
			memset(&r->gs.m_mem, 0, sizeof(r->gs.m_mem));
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			r->gs.m_draw_env = s->env;
			memcpy(&r->gs.m_r, m_r, sizeof(m_r));
			r->gs.m_vt.m_primclass = (GS_PRIM_CLASS)primclass;
			r->gs.m_vt.m_filter.value = filter;
			r->gs.m_vt.m_alpha.valid = alpha_valid;
			r->gs.m_vt.m_alpha.min = 1;
			r->gs.m_vt.m_alpha.max = 200;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_vertex.buff = s->vtx;
			r->gs.m_vertex.next = vnext;

			r->hw.m_cached_ctx = cc0;
			r->hw.m_texture_shuffle_info.type = ts_type;
			r->hw.m_oi = oi ? hwf_oi : NULL;
			gs_state_n = (int)state_n;

			s_cur = k;
			s_calls = 0;
			s_queries = 0;
			s_fbmsk_seen = false;
			memset(&out[k], 0, sizeof(out[k]));
			if (k == 0)
				gs_hw_draw_finish(r, &d);
			else
				ref_draw_finish(r, &d);
			for (i = 0; i < HWF_NTGT; i++)
			{
				out[k].age[i] = s->tgt[i]->m_age;
				out[k].last_draw[i] = s->tgt[i]->m_last_draw;
				out[k].at_width[i] = s->tgt[i]->m_drawn_at_width;
			}
			out[k].src_tex = hwf_tex_id(s->src->m_texture);
			memcpy(out[k].vtx, s->vtx, sizeof(out[k].vtx));
			out[k].alpha.min = r->gs.m_vt.m_alpha.min;
			out[k].alpha.max = r->gs.m_vt.m_alpha.max;
			out[k].alpha.valid = r->gs.m_vt.m_alpha.valid;
			out[k].calls = s_calls;
			out[k].queries = s_queries;
		}
		calls++;
		skipped += s_a.skip && d0.draw_mem_clear && !GSConfig.UserHacks_DisableSafeFeatures;
		updated += has_rt && out[0].age[0] != 5;
		hooked += oi;
		aligned += memcmp(out[0].vtx, vtx0, sizeof(vtx0)) != 0;
		rounded += has_rt && rt_scale > 1.0f && primclass == GS_SPRITE_CLASS && s_a.upscale && GSConfig.UserHacks_RoundSprite;
		drawn += has_rt && out[0].last_draw[0] == (int)state_n;
		if (memcmp(&out[0], &out[1], sizeof(out[0])) != 0 && fails++ < 12)
		{
			printf("FAIL seed %u\n", seed);
			if (getenv("HWF_DEBUG"))
			{
				const u8* a0 = (const u8*)&out[0];
				const u8* a1 = (const u8*)&out[1];
				size_t o;
				for (o = 0; o < sizeof(out[0]); o++)
					if (a0[o] != a1[o])
					{
						printf(" first differing byte at %u (vtx at %u, alpha at %u, calls at %u)\n", (unsigned)o,
							(unsigned)offsetof(struct hwf_out, vtx), (unsigned)offsetof(struct hwf_out, alpha),
							(unsigned)offsetof(struct hwf_out, calls));
						break;
					}
			}
		}
	}
	printf("%s: gshwdrawfinish, %u draws (%u skipped by a clear, %u colour targets updated, %u hooked, %u sprites "
		   "aligned, %u rounding, %u finished), %u differ\n",
		fails ? "FAIL" : "PASS", calls, skipped, updated, hooked, aligned, rounded, drawn, fails);
	return fails != 0;
}
