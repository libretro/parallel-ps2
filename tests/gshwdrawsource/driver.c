/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawSource.c against the C++ it replaces (reference.cpp). A
 * draw with its texture and targets fits the source to them, from
 * registers, a trace, a source, targets and the earlier parts' results
 * all random: texture shuffles detected (a split one dropped, the frame's
 * source invalidated or not), a channel shuffle found (its source made
 * the target's, the shuffle's range at either format, wrapping or not),
 * repeats the source cannot do clamped or moved to the shader, the mip
 * levels uploaded or not (from the hash cache, depth), and the targets'
 * 32-bit flags. What the part asks of the rest of the renderer and the
 * texture cache are stand-ins that answer the same for both sides; the
 * queries count whichever order they come in, the calls that change
 * something in the order made. Both take the same call from the same
 * state; whether the draw goes on, the texels read handed on, the
 * registers, the trace, the source's and targets' fields, the renderer's
 * shuffle state and every call made must match. */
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
#include "GS/Renderers/HW/GSTCInvalidate.h"
#include "GS/Renderers/HW/GSTCSourceUpdate.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/Common/GSTextureBase.h"

bool ref_draw_source(gs_renderer_hw* r, gs_hw_draw_start* d);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static const int s_env_tag = 1;
static void RETRO_CALLCONV hws_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hws_log;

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

/* the colour target, the depth target, the source's target elsewhere */
#define HWS_NTGT 3
typedef struct hws_side
{
	gs_renderer_hw* r;
	gs_tc_target* tgt[HWS_NTGT];
	gs_texture* tex[HWS_NTGT + 1]; /* the targets', the source's */
	gs_tc_source* src;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
} hws_side;
static hws_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	int ts_type, ts_type2;
	bool split, possible, identity, page_copy;
	u64 layer_seed;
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
static u32 hws_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < HWS_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hws_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWS_NTGT + 1; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static gs_renderer_hw* hws_r(void) { return s_side[s_cur].r; }

/* --- the queries --------------------------------------------------------- */
bool gs_hw_is_split_texture_shuffle(gs_renderer_hw* r, const gs_tc_target* rt)
{
	hq(1u + (r == hws_r()) + 2u * hws_tgt_id(rt));
	return s_a.split;
}
bool gs_hw_is_possible_channel_shuffle(const gs_renderer_hw* r) { hq(11u + (r == hws_r())); return s_a.possible; }
bool gs_hw_is_channel_shuffle_identity(const gs_renderer_hw* r, bool position)
{
	hq(13u + (r == hws_r()) + 2u * position);
	return s_a.identity;
}
bool gs_hw_is_page_copy(const gs_renderer_hw* r) { hq(17u + (r == hws_r())); return s_a.page_copy; }
const gs_tc_invalidate_env* gs_tc_invalidate_env_of(gs_tc* tc)
{
	hq(19u + (tc == &s_tc));
	return (const gs_tc_invalidate_env*)(const void*)&s_env_tag;
}
gs_tc_hash_read gs_tc_hash_read_of(gs_tc* tc, const struct gs_draw_query* q)
{
	gs_tc_hash_read rd;
	hq(21u + (tc == &s_tc) + 2u * (q == NULL));
	memset(&rd, 0, sizeof(rd));
	rd.preloading = 7;
	return rd;
}
GIFRegTEX0 gs_draw_tex0_layer(const gs_draw_query* q, u32 lod)
{
	GIFRegTEX0 t;
	hq(25u + (q->prim == s_side[s_cur].prim) + 2u * lod);
	t.U64 = (s_a.layer_seed * (lod + 1u)) ^ (s_a.layer_seed >> 7);
	return t;
}
gs_tex_minmax gs_draw_texture_min_max(const gs_draw_query* q, GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, bool clamp_to_tsize)
{
	gs_tex_minmax m;
	hh(1u);
	hh(q->prim == s_side[s_cur].prim);
	hh((u32)TEX0.U64);
	hh((u32)CLAMP.U64);
	hh((u32)(CLAMP.U64 >> 32));
	hh(linear);
	hh(clamp_to_tsize);
	{
		/* (the trace as halved, read by the query) */
		const float* const tmin = (const float*)(const void*)&hws_r()->gs.m_vt.m_min.t;
		const float* const tmax = (const float*)(const void*)&hws_r()->gs.m_vt.m_max.t;
		int j;
		for (j = 0; j < 4; j++)
		{
			hhf(tmin[j]);
			hhf(tmax[j]);
		}
	}
	m.coverage.x = (int)(TEX0.U64 & 63);
	m.coverage.y = (int)((TEX0.U64 >> 6) & 63);
	m.coverage.z = m.coverage.x + (int)((CLAMP.U64 >> 3) & 511);
	m.coverage.w = m.coverage.y + (int)((CLAMP.U64 >> 13) & 511);
	m.uses_boundary = (u8)(TEX0.U64 >> 20 & 15);
	return m;
}

/* --- the calls that change something ------------------------------------- */
void gs_hw_detect_texture_shuffle(gs_renderer_hw* r)
{
	hh(2u);
	hh(r == hws_r());
	r->hw.m_texture_shuffle_info.type = s_a.ts_type;
}
void gs_hw_detect_texture_shuffle_second_pass(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex)
{
	hh(3u);
	hh(r == hws_r());
	hh(hws_tgt_id(rt));
	hh(tex == s_side[s_cur].src);
	if (r->hw.m_texture_shuffle_info.type == 0)
		r->hw.m_texture_shuffle_info.type = s_a.ts_type2;
}
void gs_hw_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src)
{
	hh(4u);
	hh(r == hws_r());
	hh(invalidate_temp_src);
}
void gs_tc_invalidate_write(const gs_tc_invalidate_env* e, u32 bp, u32 bw, u32 psm, const int rect[4], bool target,
	const gs_tc_target* keep, u32 fbmsk)
{
	hh(5u);
	hh((const void*)e == (const void*)&s_env_tag);
	hh(bp);
	hh(bw);
	hh(psm);
	hh((u32)rect[0]);
	hh((u32)rect[1]);
	hh((u32)rect[2]);
	hh((u32)rect[3]);
	hh(target);
	hh(hws_tgt_id(keep));
	hh(fbmsk);
}
void gs_tc_replace_source_texture(gs_tc* tc, gs_tc_source* s, GS_TC_TEX* tex, float scale, int w, int h, gs_tc_hash_entry* hc,
	bool shared)
{
	hh(6u);
	hh(tc == &s_tc);
	hh(s == s_side[s_cur].src);
	hh(hws_tex_id(tex));
	hhf(scale);
	hh((u32)w);
	hh((u32)h);
	hh(hc != NULL);
	hh(shared);
	s->m_texture = tex;
	s->m_scale = scale;
	s->m_unscaled_size.x = w;
	s->m_unscaled_size.y = h;
}
void gs_tc_source_update_layer(gs_tc_source* s, const GIFRegTEX0* TEX0, const int rect[4], int layer, const gs_tc_hash_read* rd)
{
	hh(7u);
	hh(s == s_side[s_cur].src);
	hh((u32)TEX0->U64);
	hh((u32)rect[0]);
	hh((u32)rect[1]);
	hh((u32)rect[2]);
	hh((u32)rect[3]);
	hh((u32)layer);
	hh((u32)rd->preloading);
}
/* (GSTCSurface.c's: the region's size) */
void gs_tc_region_size(gs_tc_region r, int tw, int th, int out[2])
{
	out[0] = gs_tc_region_has_x(r) ? gs_tc_region_max_x(r) - gs_tc_region_min_x(r) : tw;
	out[1] = gs_tc_region_has_y(r) ? gs_tc_region_max_y(r) - gs_tc_region_min_y(r) : th;
}

static void* hws_alloc(size_t n)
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
	static gs_tc_target tgt0[HWS_NTGT];
	static gs_tc_source src0;
	u32 seed, i, fails = 0, calls = 0, gone_on = 0, split = 0, shuffles = 0, made_target = 0, clamped = 0, levels = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	for (k = 0; k < 2; k++)
	{
		hws_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hws_alloc(sizeof(gs_renderer_hw));
		for (i = 0; i < HWS_NTGT; i++)
			s->tgt[i] = (gs_tc_target*)hws_alloc(sizeof(gs_tc_target));
		for (i = 0; i < HWS_NTGT + 1; i++)
			s->tex[i] = (gs_texture*)hws_alloc(sizeof(gs_texture));
		s->src = (gs_tc_source*)hws_alloc(sizeof(gs_tc_source));
		s->ctx = (gs_drawing_context*)hws_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hws_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hws_alloc(sizeof(GSDrawingEnvironment));
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_hw_draw_start d0;
		float tmin[4], tmax[4];
		int m_r[4];
		u32 vm_bytes, filter, from;
		bool process_texture, has_rt, has_ds, channel_shuffle, mipgen;
		gs_point lod;
		struct hws_out_probe
		{
			bool ret;
			gs_tex_minmax tmm;
			gs_hw_cached_ctx cc;
			struct gs_vt_vertex vt[2];
			bool shuffle, partial, page_copy;
			int ts_type;
			u32 last_fbmsk, last_fbp, last_tbw, last_end;
			gs_point last_pgs;
			u32 src_tex, src_from;
			float src_scale;
			gs_point src_usize;
			GIFRegTEX0 src_from_TEX0;
			u32 src_from_bb;
			bool src_target, src_direct;
			gs_vec4i src_valid;
			GSAlphaMinMax src_alpha;
			bool mipgen;
			bool b32[2];
			u32 calls, queries;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		vm_bytes = rnd_n(3) == 0 ? 2u * VM_SIZE : VM_SIZE;
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		rnd_bytes(&ctx0.offset.fb, sizeof(ctx0.offset.fb));
		ctx0.offset.fb.swz.page_shift_x = (u8)(6 + rnd_n(2));
		rnd_bytes(&prim0, sizeof(prim0));
		rnd_bytes(&cc0, sizeof(cc0));
		cc0.FRAME.FBP = rnd_n(0x200);
		cc0.FRAME.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT32 : PSMCT16) : rnd_n(64);
		cc0.ZBUF.PSM = rnd_n(2) ? (rnd_n(2) ? PSMZ32 : PSMZ16) : rnd_n(64);
		cc0.TEX0.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT32 : PSMZ32) : rnd_n(64);
		cc0.TEX0.TW = rnd_n(11);
		cc0.TEX0.TH = rnd_n(11);
		if (rnd_n(2))
			cc0.TEX0.TBP0 = cc0.FRAME.FBP << 5;
		cc0.CLAMP.WMS = rnd_n(2) ? CLAMP_REPEAT : rnd_n(4);
		cc0.CLAMP.WMT = rnd_n(2) ? CLAMP_REPEAT : rnd_n(4);
		for (i = 0; i < 4; i++)
		{
			tmin[i] = rnd_f(-1100.0f, 1100.0f);
			tmax[i] = rnd_f(-1100.0f, 1100.0f);
		}
		for (i = 0; i < 4; i++)
			m_r[i] = (int)rnd_n(1024);
		filter = rnd_n(16);
		process_texture = rnd_n(5) != 0;
		has_rt = rnd_n(5) != 0;
		has_ds = rnd_n(2) != 0;
		channel_shuffle = rnd_n(2) != 0;
		lod.x = (int)rnd_n(3);
		lod.y = lod.x + (int)rnd_n(4);
		mipgen = rnd_n(2) != 0;

		for (i = 0; i < HWS_NTGT; i++)
		{
			gs_tc_target* const t = &tgt0[i];
			memset(t, 0, sizeof(*t));
			t->m_scale = rnd_n(2) ? 1.0f : rnd_f(0.5f, 4.0f);
			t->m_unscaled_size.x = 1 + (int)rnd_n(1100);
			t->m_unscaled_size.y = 1 + (int)rnd_n(1100);
			rnd_bytes(&t->m_TEX0, sizeof(t->m_TEX0));
			t->m_TEX0.PSM = rnd_n(2) ? PSMCT32 : (rnd_n(2) ? PSMZ16 : rnd_n(64));
			t->m_base_block = rnd_n(0x4000);
			t->m_end_block = rnd_n(3) == 0 ? t->m_base_block - 1 - rnd_n(16) : t->m_base_block + rnd_n(0x800);
			rnd_bytes(&t->m_valid, sizeof(t->m_valid));
			t->m_alpha_min = (int)rnd_n(256);
			t->m_alpha_max = (int)rnd_n(256);
			t->m_32_bits_fmt = rnd_n(2) != 0;
		}
		memset(&src0, 0, sizeof(src0));
		src0.m_target = rnd_n(2) != 0;
		src0.m_unscaled_size.x = 1 + (int)rnd_n(1100);
		src0.m_unscaled_size.y = 1 + (int)rnd_n(1100);
		if (rnd_n(2))
		{
			/* the texture's size, or just off it */
			src0.m_unscaled_size.x = (1 << cc0.TEX0.TW) + (int)rnd_n(3) - 1;
			src0.m_unscaled_size.y = (1 << cc0.TEX0.TH) + (int)rnd_n(3) - 1;
		}
		if (rnd_n(2))
			gs_tc_region_set_x(&src0.m_region, (int)rnd_n(64), 64 + (int)rnd_n(512));
		if (rnd_n(2))
			gs_tc_region_set_y(&src0.m_region, (int)rnd_n(64), 64 + (int)rnd_n(512));
		rnd_bytes(&src0.m_from_target_TEX0, sizeof(src0.m_from_target_TEX0));
		src0.m_from_target_TEX0.PSM = rnd_n(2) ? tgt0[0].m_TEX0.PSM : rnd_n(64);
		src0.m_from_target_TEX0.TBP0 = rnd_n(0x4000);
		src0.m_from_target_base_block = rnd_n(0x4000);
		src0.m_from_hash_cache = rnd_n(4) == 0 ? (gs_tc_hash_entry*)(void*)&s_env_tag : NULL;
		src0.m_alpha_minmax.min = 1;
		src0.m_alpha_minmax.max = 2;
		from = rnd_n(3); /* none, the colour target, elsewhere */
		/* (a channel shuffle with no colour target makes its source the
		 * target's in neither version: both read the target first) */
		if (!has_rt)
			src0.m_target = true;
		if (from && rnd_n(3) == 0)
			/* the range's end exactly at the colour target's base */
			src0.m_from_target_TEX0.TBP0 = tgt0[from == 1 ? 0 : 2].m_end_block;
		if (rnd_n(3) == 0)
			for (i = 0; i < 2; i++)
			{
				/* the trace at the edges of the texture a source short of it
				 * leaves */
				const int tw = 1 << (i ? cc0.TEX0.TH : cc0.TEX0.TW);
				const int sz = i ? src0.m_unscaled_size.y : src0.m_unscaled_size.x;
				tmin[i] = (float)-(tw - sz) + (rnd_n(2) ? 0.0f : 0.5f);
				tmax[i] = (float)tw - (rnd_n(2) ? 0.0f : 0.5f);
			}

		memset(&d0, 0, sizeof(d0));
		d0.draw_TEX0 = cc0.TEX0;
		d0.draw_tmm.coverage.x = (int)rnd_n(64);
		d0.draw_tmm.coverage.y = (int)rnd_n(64);
		d0.draw_tmm.coverage.z = d0.draw_tmm.coverage.x + (int)rnd_n(1024);
		d0.draw_tmm.coverage.w = d0.draw_tmm.coverage.y + (int)rnd_n(1024);
		d0.draw_tmm.uses_boundary = (u8)rnd_n(16);
		d0.draw_mipmap_active = rnd_n(2) != 0;

		s_a.ts_type = rnd_n(2) ? 0 : (int)rnd_n(4);
		s_a.ts_type2 = rnd_n(2) ? 0 : (int)rnd_n(4);
		s_a.split = rnd_n(4) == 0;
		s_a.possible = rnd_n(2) != 0;
		s_a.identity = rnd_n(2) != 0;
		s_a.page_copy = rnd_n(2) != 0;
		s_a.layer_seed = ((u64)rnd() << 32) | rnd();

		for (k = 0; k < 2; k++)
		{
			hws_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_tc_source* const src = s->src;
			gs_hw_draw_start d = d0;

			for (i = 0; i < HWS_NTGT; i++)
			{
				*s->tgt[i] = tgt0[i];
				s->tgt[i]->m_texture = (GS_TC_TEX*)s->tex[i];
			}
			for (i = 0; i < HWS_NTGT + 1; i++)
				s->tex[i]->m_needs_mipmaps_generated = mipgen;
			*src = src0;
			src->m_texture = (GS_TC_TEX*)s->tex[3];
			src->m_scale = 1.5f;
			src->m_from_target = from == 0 ? NULL : from == 1 ? s->tgt[0] : s->tgt[2];
			d.draw_src = process_texture ? src : (rnd_n(2) ? src : NULL);
			d.draw_rt = has_rt ? s->tgt[0] : NULL;
			d.draw_ds = has_ds ? s->tgt[1] : NULL;

			*s->ctx = ctx0;
			*s->prim = prim0;
			memset(&r->gs.m_mem, 0, sizeof(r->gs.m_mem));
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			r->gs.m_draw_env = s->env;
			memcpy(&r->gs.m_r, m_r, sizeof(m_r));
			memcpy(&r->gs.m_vt.m_min.t, tmin, sizeof(tmin));
			memcpy(&r->gs.m_vt.m_max.t, tmax, sizeof(tmax));
			r->gs.m_vt.m_filter.value = filter;
			r->gs.m_process_texture = process_texture;
			r->gs.m_channel_shuffle = channel_shuffle;

			r->hw.m_cached_ctx = cc0;
			r->hw.m_lod = lod;
			r->hw.m_texture_shuffle_info.type = 2;
			r->hw.m_channel_shuffle_partial = true;
			r->hw.m_channel_shuffle_page_copy = true;
			r->hw.m_last_channel_shuffle_fbmsk = 1;
			r->hw.m_last_channel_shuffle_fbp = 2;
			r->hw.m_last_channel_shuffle_tbw = 3;
			r->hw.m_last_channel_shuffle_end_block = 4;
			r->hw.m_last_channel_shuffle_pgs.x = r->hw.m_last_channel_shuffle_pgs.y = 5;

			s_cur = k;
			s_calls = 0;
			s_queries = 0;
			memset(&out[k], 0, sizeof(out[k]));
			out[k].ret = k == 0 ? gs_hw_draw_source(r, &d) : ref_draw_source(r, &d);
			/* (field by field: a struct returned by value brings its padding) */
			out[k].tmm.coverage = d.draw_tmm.coverage;
			out[k].tmm.uses_boundary = d.draw_tmm.uses_boundary;
			out[k].cc = r->hw.m_cached_ctx;
			out[k].vt[0] = r->gs.m_vt.m_min;
			out[k].vt[1] = r->gs.m_vt.m_max;
			out[k].shuffle = r->gs.m_channel_shuffle;
			out[k].partial = r->hw.m_channel_shuffle_partial;
			out[k].page_copy = r->hw.m_channel_shuffle_page_copy;
			out[k].ts_type = r->hw.m_texture_shuffle_info.type;
			out[k].last_fbmsk = r->hw.m_last_channel_shuffle_fbmsk;
			out[k].last_fbp = r->hw.m_last_channel_shuffle_fbp;
			out[k].last_tbw = r->hw.m_last_channel_shuffle_tbw;
			out[k].last_end = r->hw.m_last_channel_shuffle_end_block;
			out[k].last_pgs = r->hw.m_last_channel_shuffle_pgs;
			out[k].src_tex = hws_tex_id(src->m_texture);
			out[k].src_from = hws_tgt_id(src->m_from_target);
			out[k].src_scale = src->m_scale;
			out[k].src_usize = src->m_unscaled_size;
			out[k].src_from_TEX0 = src->m_from_target_TEX0;
			out[k].src_from_bb = src->m_from_target_base_block;
			out[k].src_target = src->m_target;
			out[k].src_direct = src->m_target_direct;
			out[k].src_valid = src->m_valid_rect;
			out[k].src_alpha = src->m_alpha_minmax;
			out[k].mipgen = s->tex[3]->m_needs_mipmaps_generated;
			out[k].b32[0] = s->tgt[0]->m_32_bits_fmt;
			out[k].b32[1] = s->tgt[1]->m_32_bits_fmt;
			out[k].calls = s_calls;
			out[k].queries = s_queries;
		}
		calls++;
		gone_on += out[0].ret;
		split += !out[0].ret;
		shuffles += process_texture && out[0].shuffle;
		made_target += process_texture && !src0.m_target && out[0].src_target;
		clamped += process_texture && (out[0].cc.CLAMP.WMS != cc0.CLAMP.WMS || out[0].cc.CLAMP.WMT != cc0.CLAMP.WMT);
		levels += process_texture && out[0].ret && !out[0].mipgen && mipgen;
		if (memcmp(&out[0], &out[1], sizeof(out[0])) != 0 && fails++ < 12)
		{
			printf("FAIL seed %u\n", seed);
			if (getenv("HWS_DEBUG"))
			{
				const u8* a0 = (const u8*)&out[0];
				const u8* a1 = (const u8*)&out[1];
				size_t o;
				for (o = 0; o < sizeof(out[0]); o++)
					if (a0[o] != a1[o])
					{
						printf(" first differing byte at %u (cc at %u, vt at %u..%u, calls at %u)\n", (unsigned)o, (unsigned)offsetof(struct hws_out_probe, cc),
							(unsigned)offsetof(struct hws_out_probe, vt), (unsigned)(offsetof(struct hws_out_probe, vt) + sizeof(out[0].vt)),
							(unsigned)offsetof(struct hws_out_probe, calls));
						break;
					}
			}
		}
	}
	printf("%s: gshwdrawsource, %u draws (%u go on, %u split shuffles dropped, %u channel shuffles, %u sources made "
		   "their target's, %u repeats moved, %u with levels uploaded), %u differ\n",
		fails ? "FAIL" : "PASS", calls, gone_on, split, shuffles, made_target, clamped, levels, fails);
	return fails != 0;
}
