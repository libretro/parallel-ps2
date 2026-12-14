/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawResize.c against the C++ it replaces (reference.cpp). A
 * draw with its targets brings them up to it, from registers, vertices,
 * a trace, a source, targets and the earlier parts' results all random:
 * a striped full-screen blit made one sprite (at the framebuffer's size
 * or a pixel off it, STQ or UV), the targets' TEX0 updated or kept
 * (clears, shuffles, a channel shuffle's width), the channels written,
 * the targets resized (a texture shuffle's size halved, a dated draw not
 * resized, a preload of a grown height), an old target next to a grown
 * one copied in or not. What the part asks of the rest of the renderer,
 * the texture cache and the device are stand-ins that answer the same for
 * both sides; the queries count whichever order they come in, the calls
 * that change something in the order made. Both take the same call from
 * the same state; what it hands on, the vertices, the trace's equal
 * flags, the targets' fields and every call made must match. */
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
#include "GS/Renderers/HW/GSTCRelayout.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureBase.h"

void ref_draw_resize(gs_renderer_hw* r, gs_hw_draw_start* d);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
gs_device* g_gs_device_c;
static struct gs_device_ops s_dev_ops;
static void RETRO_CALLCONV hwr_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwr_log;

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

/* the colour target, the depth target, one elsewhere */
#define HWR_NTGT 3
#define HWR_NVTX 8
typedef struct hwr_side
{
	gs_renderer_hw* r;
	gs_device* dev;
	gs_tc_target* tgt[HWR_NTGT];
	gs_texture* tex[HWR_NTGT];
	gs_tc_source* src;
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
	union gs_vertex* vtx;
} hwr_side;
static hwr_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	bool covers_ne, keeps_layout, opaque;
	u32 shuffle_fbmsk;
	gs_point fb, res;
	int overlap[2]; /* per list: none, the target itself, the third, the other */
	u32 end_step;
} s_a;

static u32 s_calls, s_queries;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hq(u32 v) { s_queries += v * 2654435761u; }
static void hh_rect(const int r[4])
{
	hh((u32)r[0]);
	hh((u32)r[1]);
	hh((u32)r[2]);
	hh((u32)r[3]);
}
static u32 hwr_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < HWR_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hwr_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWR_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static gs_renderer_hw* hwr_r(void) { return s_side[s_cur].r; }

/* --- the queries --------------------------------------------------------- */
bool gs_hw_texture_covers_without_gaps_not_equal(const gs_renderer_hw* r)
{
	hq(1u + (r == hwr_r()));
	return s_a.covers_ne;
}
bool gs_hw_shuffle_keeps_layout(const gs_renderer_hw* r)
{
	hq(3u + (r == hwr_r()));
	return s_a.keeps_layout;
}
u32 gs_hw_texture_shuffle_fbmsk(const gs_renderer_hw* r)
{
	hq(5u + (r == hwr_r()));
	return s_a.shuffle_fbmsk;
}
bool gs_draw_is_opaque(const gs_draw_query* q)
{
	hq(17u + (q->prim == s_side[s_cur].prim));
	return s_a.opaque;
}
gs_point gs_pcrtc_framebuffer_size(const gs_pcrtc* p, int display)
{
	hq(7u + (p == &hwr_r()->gs.PCRTCDisplays) + 2u * (u32)(display + 1));
	return s_a.fb;
}
gs_point gs_pcrtc_resolution(const gs_pcrtc* p)
{
	hq(13u + (p == &hwr_r()->gs.PCRTCDisplays));
	return s_a.res;
}

/* --- the calls that change something ------------------------------------- */
void gs_tc_target_update_valid_channels(gs_tc_target* t, u32 psm, u32 fbmsk)
{
	hh(1u);
	hh(hwr_tgt_id(t));
	hh(psm);
	hh(fbmsk);
}
bool gs_tc_target_resize_texture_ex(gs_tc_target* t, int w, int h, bool recycle_old)
{
	gs_texture* const tex = (gs_texture*)t->m_texture;
	hh(2u);
	hh(hwr_tgt_id(t));
	hh((u32)w);
	hh((u32)h);
	hh(recycle_old);
	t->m_unscaled_size.x = w;
	t->m_unscaled_size.y = h;
	tex->m_size.x = w + (int)hwr_tgt_id(t);
	tex->m_size.y = h * 2 - (int)hwr_tgt_id(t);
	return true;
}
void gs_tc_target_resize_drawn(gs_tc_target* t, const int r[4])
{
	hh(3u);
	hh(hwr_tgt_id(t));
	hh_rect(r);
}
void gs_tc_target_update_drawn(gs_tc_target* t, const int r[4], bool can_resize)
{
	hh(4u);
	hh(hwr_tgt_id(t));
	hh_rect(r);
	hh(can_resize);
}
void gs_tc_target_resize_validity(gs_tc_target* t, const int r[4])
{
	hh(5u);
	hh(hwr_tgt_id(t));
	hh_rect(r);
}
void gs_tc_target_update_validity(gs_tc_target* t, const int r[4], bool can_resize)
{
	hh(6u);
	hh(hwr_tgt_id(t));
	hh_rect(r);
	hh(can_resize);
	/* (a valid rect grown moves the end block, or not) */
	if (can_resize)
		t->m_end_block += s_a.end_step;
}
void gs_tc_target_add_dirty(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba)
{
	hh(7u);
	hh(hwr_tgt_id(t));
	hh_rect(r);
	hh(psm);
	hh(bw);
	hh(rgba._u32);
}
static void hwr_size(u32 tag, gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int size[2])
{
	hh(tag);
	hh(heights == &s_tc.heights);
	hh(bp);
	hh(fbw);
	hh(psm);
	hh((u32)min_w);
	hh((u32)min_h);
	hh(can_expand);
	size[0] = (int)bp;
	size[1] = (int)fbw;
}
void gs_tc_target_size(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand,
	int size[2])
{
	hwr_size(8u, heights, bp, fbw, psm, min_width, min_height, can_expand, size);
}
void gs_tc_target_size_at(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand,
	int size[2])
{
	hwr_size(9u, heights, bp, fbw, psm, min_width, min_height, can_expand, size);
}
gs_tc_target* gs_tc_find_target_overlap(gs_fast_list* l, const gs_tc_target* target, u32 psm)
{
	const int list = l == &s_tc.dst[0] ? 0 : l == &s_tc.dst[1] ? 1 : 2;
	hh(10u);
	hh((u32)list);
	hh(hwr_tgt_id(target));
	hh(psm);
	switch (list < 2 ? s_a.overlap[list] : 0)
	{
		case 1: return (gs_tc_target*)target;
		case 2: return s_side[s_cur].tgt[2];
		case 3: return s_side[s_cur].tgt[target == s_side[s_cur].tgt[0] ? 1 : 0];
		default: return NULL;
	}
}
static void hwr_copy_rect(gs_device* dev, gs_texture* sTex, gs_texture* dTex, const gs_recti* r, u32 destX, u32 destY)
{
	hh(11u);
	hh(dev == s_side[s_cur].dev);
	hh(hwr_tex_id(sTex));
	hh(hwr_tex_id(dTex));
	hh((u32)r->x);
	hh((u32)r->y);
	hh((u32)r->z);
	hh((u32)r->w);
	hh(destX);
	hh(destY);
}

static void* hwr_alloc(size_t n)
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
	static gs_tc_target tgt0[HWR_NTGT];
	static gs_point texsize0[HWR_NTGT];
	static union gs_vertex vtx0[HWR_NVTX];
	u32 seed, i, fails = 0, calls = 0, merged = 0, tex0_set = 0, resized = 0, dated = 0, old_copied = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_dev_ops.copy_rect = hwr_copy_rect;
	for (k = 0; k < 2; k++)
	{
		hwr_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwr_alloc(sizeof(gs_renderer_hw));
		s->dev = (gs_device*)hwr_alloc(sizeof(gs_device));
		s->dev->m_ops = &s_dev_ops;
		for (i = 0; i < HWR_NTGT; i++)
		{
			s->tgt[i] = (gs_tc_target*)hwr_alloc(sizeof(gs_tc_target));
			s->tex[i] = (gs_texture*)hwr_alloc(sizeof(gs_texture));
		}
		s->src = (gs_tc_source*)hwr_alloc(sizeof(gs_tc_source));
		s->ctx = (gs_drawing_context*)hwr_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hwr_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hwr_alloc(sizeof(GSDrawingEnvironment));
		s->vtx = (union gs_vertex*)hwr_alloc(sizeof(union gs_vertex) * HWR_NVTX);
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_hw_draw_start d0;
		gs_vec4i src_valid0;
		bool has_rt, has_ds, has_src, channel_shuffle, src_target;
		int m_r[4], ts_type, primclass, gaps;
		u32 vm_bytes, eq, itail, split_pages;
		float maxp[4];
		struct hwr_out
		{
			bool can_update_size, preserve_rt_color, preserve_depth;
			u32 old_rt, old_ds;
			gs_point resolution;
			GIFRegTEX0 tex0[HWR_NTGT];
			u32 base[HWR_NTGT], end[HWR_NTGT];
			bool alpha_low[HWR_NTGT], alpha_high[HWR_NTGT];
			gs_point usize[HWR_NTGT];
			union gs_vertex vtx[HWR_NVTX];
			u32 vhead, vtail, vnext, itail, eq;
			u32 calls, queries;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		vm_bytes = rnd_n(3) == 0 ? 2u * VM_SIZE : VM_SIZE;
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		rnd_bytes(&prim0, sizeof(prim0));
		rnd_bytes(&cc0, sizeof(cc0));
		cc0.FRAME.PSM = rnd_n(2) ? (rnd_n(2) ? PSMCT32 : PSMCT16) : rnd_n(64);
		cc0.ZBUF.PSM = rnd_n(2) ? (rnd_n(2) ? PSMZ32 : PSMZ16) : rnd_n(64);
		if (rnd_n(2))
			cc0.TEST.DATE = cc0.TEST.DATM = 0;
		if (rnd_n(2))
			cc0.FRAME.FBMSK &= rnd_n(2) ? 0x0FFFFFFFu : 0xF0FFFFFFu;
		if (rnd_n(2))
			cc0.ZBUF.ZMSK = 0;
		rnd_bytes(vtx0, sizeof(vtx0));
		m_r[0] = (int)rnd_n(64);
		m_r[1] = (int)rnd_n(64);
		m_r[2] = m_r[0] + (int)rnd_n(1100);
		m_r[3] = m_r[1] + (int)rnd_n(1100);
		if (rnd_n(8) == 0)
		{
			/* a rect at the origin with no width or height: its edges at
			 * the clamps' bounds */
			m_r[rnd_n(2) * 2] = 0;
			m_r[1 + rnd_n(2) * 2] = 0;
			if (m_r[2] < m_r[0])
				m_r[2] = m_r[0];
			if (m_r[3] < m_r[1])
				m_r[3] = m_r[1];
		}
		has_rt = rnd_n(5) != 0;
		has_ds = rnd_n(2) != 0;
		has_src = rnd_n(3) != 0;
		src_target = rnd_n(2) != 0;
		ts_type = rnd_n(2) ? 0 : (int)rnd_n(4);
		channel_shuffle = rnd_n(3) == 0;
		split_pages = rnd_n(3) == 0 ? 1u + rnd_n(4) : 0;
		primclass = rnd_n(2) ? GS_SPRITE_CLASS : (int)rnd_n(4);
		gaps = rnd_n(2) ? GS_GAPS_FULL_COVER : (int)rnd_n(3);
		itail = 1u + rnd_n(HWR_NVTX);
		eq = rnd();
		if (rnd_n(2))
			eq |= GS_VT_EQ_RGBA;
		/* (the C++ reads the source's target flag on a channel shuffle, and
		 * the colour target's width on a texture shuffle, unchecked) */
		if (channel_shuffle)
			has_src = true;
		if (ts_type)
			has_rt = true;

		for (i = 0; i < HWR_NTGT; i++)
		{
			gs_tc_target* const t = &tgt0[i];
			memset(t, 0, sizeof(*t));
			t->m_unscaled_size.x = 1 + (int)rnd_n(1100);
			t->m_unscaled_size.y = 1 + (int)rnd_n(1100);
			rnd_bytes(&t->m_TEX0, sizeof(t->m_TEX0));
			t->m_TEX0.PSM = rnd_n(2) ? PSMCT32 : (rnd_n(2) ? PSMZ16 : rnd_n(64));
			t->m_base_block = rnd_n(0x4000);
			t->m_end_block = t->m_base_block + rnd_n(0x800);
			rnd_bytes(&t->m_valid, sizeof(t->m_valid));
			if (rnd_n(2))
			{
				int* const v = (int*)(void*)&t->m_valid;
				v[0] = (int)rnd_n(64);
				v[1] = (int)rnd_n(64);
				v[2] = v[0] + (int)rnd_n(3) - 1;
				/* (empty by its height alone, at times) */
				v[3] = v[1] + (rnd_n(3) ? (int)rnd_n(600) : (int)rnd_n(2));
			}
			rnd_bytes(&t->m_drawn_since_read, sizeof(t->m_drawn_since_read));
			if (rnd_n(2))
				memset(&t->m_drawn_since_read, 0, sizeof(t->m_drawn_since_read));
			t->m_dirty.count = rnd_n(3);
			t->m_valid_alpha_low = rnd_n(2) != 0;
			t->m_valid_alpha_high = rnd_n(2) != 0;
			texsize0[i].x = 1 + (int)rnd_n(2200);
			texsize0[i].y = 1 + (int)rnd_n(2200);
		}

		memset(&d0, 0, sizeof(d0));
		d0.draw_fm = rnd();
		d0.draw_zm = rnd();
		d0.draw_mem_clear = rnd_n(2) ? 0 : (int)rnd_n(4);
		d0.draw_preserve_depth = rnd_n(2) != 0;
		d0.draw_preserve_rt_alpha = rnd_n(2) != 0;
		d0.draw_preserve_rt_color = rnd_n(2) != 0;
		d0.draw_t_size.x = 1 + (int)rnd_n(1200);
		d0.draw_t_size.y = 1 + (int)rnd_n(1200);
		if (rnd_n(8) == 0)
			/* (halved to nothing by a texture shuffle) */
			d0.draw_t_size.y = 1;
		rnd_bytes(&d0.draw_FRAME_TEX0, sizeof(d0.draw_FRAME_TEX0));
		rnd_bytes(&d0.draw_ZBUF_TEX0, sizeof(d0.draw_ZBUF_TEX0));
		if (rnd_n(2))
			d0.draw_FRAME_TEX0.PSM = tgt0[0].m_TEX0.PSM;
		if (rnd_n(2))
			d0.draw_ZBUF_TEX0.PSM = tgt0[1].m_TEX0.PSM;
		if (rnd_n(2))
			d0.draw_FRAME_TEX0.TBW = tgt0[0].m_TEX0.TBW;
		if (rnd_n(2))
			cc0.FRAME.FBW = tgt0[0].m_TEX0.TBW;
		d0.draw_physical_zbuf_bp = rnd_n(0x4000);
		rnd_bytes(&src_valid0, sizeof(src_valid0));
		if (rnd_n(2))
		{
			int* const v = (int*)(void*)&src_valid0;
			v[2] = d0.draw_t_size.x - (int)rnd_n(3);
			v[3] = d0.draw_t_size.y - (int)rnd_n(3);
		}
		for (i = 0; i < 4; i++)
			maxp[i] = (float)rnd_n(1300);
		if (rnd_n(2))
			maxp[0] = (float)d0.draw_t_size.x;
		if (rnd_n(2))
			maxp[1] = (float)d0.draw_t_size.y;

		s_a.covers_ne = rnd_n(2) != 0;
		s_a.keeps_layout = rnd_n(2) != 0;
		s_a.opaque = rnd_n(2) != 0;
		s_a.shuffle_fbmsk = rnd();
		s_a.fb.x = m_r[2] - m_r[0] + (int)rnd_n(5) - 2;
		s_a.fb.y = m_r[3] - m_r[1] + (int)rnd_n(5) - 2;
		s_a.res.x = (int)rnd_n(800);
		s_a.res.y = rnd_n(2) ? m_r[3] / 2 + (int)rnd_n(3) - 1 : (int)rnd_n(800);
		s_a.overlap[0] = (int)rnd_n(4);
		s_a.overlap[1] = (int)rnd_n(4);
		s_a.end_step = rnd_n(2) ? 0 : 1u + rnd_n(64);

		for (k = 0; k < 2; k++)
		{
			hwr_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_hw_draw_start d = d0;

			for (i = 0; i < HWR_NTGT; i++)
			{
				*s->tgt[i] = tgt0[i];
				s->tgt[i]->m_texture = (GS_TC_TEX*)s->tex[i];
				s->tex[i]->m_size.x = texsize0[i].x;
				s->tex[i]->m_size.y = texsize0[i].y;
			}
			memset(s->src, 0, sizeof(*s->src));
			s->src->m_target = src_target;
			s->src->m_valid_rect = src_valid0;
			d.draw_src = has_src ? s->src : NULL;
			d.draw_rt = has_rt ? s->tgt[0] : NULL;
			d.draw_ds = has_ds ? s->tgt[1] : NULL;

			*s->ctx = ctx0;
			*s->prim = prim0;
			memcpy(s->vtx, vtx0, sizeof(vtx0));
			memset(&r->gs.m_mem, 0, sizeof(r->gs.m_mem));
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;
			s_tc.host.mem = &r->gs.m_mem.lm;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			r->gs.m_draw_env = s->env;
			memcpy(&r->gs.m_r, m_r, sizeof(m_r));
			memcpy(&r->gs.m_vt.m_max.p, maxp, sizeof(maxp));
			r->gs.m_vt.m_primclass = (GS_PRIM_CLASS)primclass;
			r->gs.m_vt.m_eq.value = eq;
			r->gs.m_primitive_covers_without_gaps = gaps;
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_vertex.buff = s->vtx;
			r->gs.m_vertex.head = 5;
			r->gs.m_vertex.tail = 6;
			r->gs.m_vertex.next = 7;
			r->gs.m_index.tail = itail;

			r->hw.m_cached_ctx = cc0;
			r->hw.m_texture_shuffle_info.type = ts_type;
			r->hw.m_split_texture_shuffle_pages = split_pages;

			g_gs_device_c = s->dev;
			s_cur = k;
			s_calls = 0;
			s_queries = 0;
			memset(&out[k], 0, sizeof(out[k]));
			if (k == 0)
				gs_hw_draw_resize(r, &d);
			else
				ref_draw_resize(r, &d);
			out[k].can_update_size = d.draw_can_update_size;
			out[k].preserve_rt_color = d.draw_preserve_rt_color;
			out[k].preserve_depth = d.draw_preserve_depth;
			out[k].old_rt = hwr_tgt_id(d.draw_old_rt);
			out[k].old_ds = hwr_tgt_id(d.draw_old_ds);
			out[k].resolution = d.draw_resolution;
			for (i = 0; i < HWR_NTGT; i++)
			{
				const gs_tc_target* const t = s->tgt[i];
				out[k].tex0[i] = t->m_TEX0;
				out[k].base[i] = t->m_base_block;
				out[k].end[i] = t->m_end_block;
				out[k].alpha_low[i] = t->m_valid_alpha_low;
				out[k].alpha_high[i] = t->m_valid_alpha_high;
				out[k].usize[i] = t->m_unscaled_size;
			}
			memcpy(out[k].vtx, s->vtx, sizeof(out[k].vtx));
			out[k].vhead = r->gs.m_vertex.head;
			out[k].vtail = r->gs.m_vertex.tail;
			out[k].vnext = r->gs.m_vertex.next;
			out[k].itail = r->gs.m_index.tail;
			out[k].eq = r->gs.m_vt.m_eq.value;
			out[k].calls = s_calls;
			out[k].queries = s_queries;
		}
		calls++;
		merged += out[0].itail == 2 && itail > 2;
		tex0_set += has_rt && memcmp(&out[0].tex0[0], &tgt0[0].m_TEX0, sizeof(GIFRegTEX0)) != 0;
		dated += cc0.TEST.DATE && cc0.TEST.DATM;
		resized += has_rt && !(cc0.TEST.DATE && cc0.TEST.DATM);
		old_copied += out[0].old_rt != 0 || out[0].old_ds != 0;
		if (memcmp(&out[0], &out[1], sizeof(out[0])) != 0 && fails++ < 12)
		{
			printf("FAIL seed %u\n", seed);
			if (getenv("HWR_DEBUG"))
			{
				const u8* a0 = (const u8*)&out[0];
				const u8* a1 = (const u8*)&out[1];
				size_t o;
				for (o = 0; o < sizeof(out[0]); o++)
					if (a0[o] != a1[o])
					{
						printf(" first differing byte at %u (vtx at %u, calls at %u)\n", (unsigned)o,
							(unsigned)offsetof(struct hwr_out, vtx), (unsigned)offsetof(struct hwr_out, calls));
						break;
					}
			}
		}
	}
	printf("%s: gshwdrawresize, %u draws (%u blits merged, %u colour TEX0 updated, %u dated, %u resized, %u old targets "
		   "copied in), %u differ\n",
		fails ? "FAIL" : "PASS", calls, merged, tex0_set, dated, resized, old_copied, fails);
	return fails != 0;
}
