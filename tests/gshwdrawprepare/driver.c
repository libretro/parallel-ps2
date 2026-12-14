/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWDrawPrepare.c against the C++ it replaces (reference.cpp). A
 * draw that has passed its start is prepared from registers, a trace, a
 * renderer state and the start's masks all random: the clears found
 * (each changing which buffers are written), the palette drawn on the
 * CPU, channel shuffles found, split clears carried on and finished, the
 * draw moved onto the target that owns its page (widened, depth along or
 * not), split texture shuffles over their pages, and the clears done in
 * local memory, over all of a target or part. What the draw asks of the
 * rest of the renderer and the texture cache are stand-ins that answer
 * the same for both sides, and change the registers and rects as the
 * real ones would. Both take the same call from the same state; whether
 * the draw goes on, what is handed on, the registers, the rects, the
 * scissor, the trace, the renderer's flags and every call made must
 * match. */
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
#include "GS/Renderers/HW/GSTCRelayout.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCTargets.h"

bool ref_draw_prepare(gs_renderer_hw* r, gs_hw_draw_start* d);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static gs_local_memory s_lm;
static void RETRO_CALLCONV hwp_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwp_log;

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

/* the page owner, the exact colour target, the exact depth target */
#define HWP_NTGT 3
typedef struct hwp_side
{
	gs_renderer_hw* r;
	gs_tc_target* tgt[HWP_NTGT];
	gs_drawing_context* ctx;
	GIFRegPRIM* prim;
	GSDrawingEnvironment* env;
} hwp_side;
static hwp_side s_side[2];
static int s_cur;

/* The case's answers, the same for both sides */
static struct
{
	int mem_clear;
	bool striped, half, redundant, flip_rt, flip_ds;
	int gaps;
	bool depth_into_colour, depth_flip_ds, discarded, discard_rgb, discard_alpha;
	int clut;
	bool cpu_done, possible, identity, page_copy, split_active, split_continue;
	bool within_page, owner, has_target;
	int owner_x, owner_y;
	int split_rect[4];
	bool next_matches, starting_split, resolved;
	int resolved_fbw;
	u32 clear_color, clear_depth;
	bool exact_rt, exact_ds, mem_cleared;
	int valid_size[2];
} s_a;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static u32 hwp_tgt_id(const void* t)
{
	int i;
	for (i = 0; i < HWP_NTGT; i++)
		if (t == (const void*)s_side[s_cur].tgt[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static gs_renderer_hw* hwp_r(void) { return s_side[s_cur].r; }
static void hh_r(const gs_renderer_hw* r) { hh(r == hwp_r()); }

/* --- the stand-ins ------------------------------------------------------- */
int gs_hw_constant_direct_write_mem_clear(gs_renderer_hw* r)
{
	hh(1u);
	hh_r(r);
	return s_a.mem_clear;
}
static bool hwp_detect(u32 kind, gs_renderer_hw* r, bool* no_rt, bool* no_ds, bool found)
{
	hh(kind);
	hh_r(r);
	hh(*no_rt);
	hh(*no_ds);
	if (found)
	{
		*no_rt = *no_rt != s_a.flip_rt;
		*no_ds = *no_ds != s_a.flip_ds;
	}
	return found;
}
bool gs_hw_detect_striped_double_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds)
{
	return hwp_detect(2u, r, no_rt, no_ds, s_a.striped);
}
bool gs_hw_detect_double_half_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds)
{
	return hwp_detect(3u, r, no_rt, no_ds, s_a.half);
}
bool gs_hw_detect_redundant_buffer_clear(gs_renderer_hw* r, bool* no_rt, bool* no_ds, u32 fm_mask)
{
	hh(fm_mask);
	return hwp_detect(4u, r, no_rt, no_ds, s_a.redundant);
}
int gs_draw_covers_without_gaps(const gs_draw_query* q)
{
	hh(5u);
	hh(q->prim == s_side[s_cur].prim);
	return s_a.gaps;
}
bool gs_hw_write_depth_into_colour_memory(gs_renderer_hw* r, bool no_rt, bool* no_ds)
{
	hh(6u);
	hh_r(r);
	hh(no_rt);
	hh(*no_ds);
	if (s_a.depth_into_colour)
		*no_ds = *no_ds != s_a.depth_flip_ds;
	return s_a.depth_into_colour;
}
bool gs_hw_are_any_pixels_discarded(const gs_renderer_hw* r)
{
	hh(7u);
	hh_r(r);
	return s_a.discarded;
}
bool gs_hw_is_discarding_dst_rgb(gs_renderer_hw* r)
{
	hh(8u);
	hh_r(r);
	return s_a.discard_rgb;
}
bool gs_hw_is_discarding_dst_alpha(const gs_renderer_hw* r)
{
	hh(9u);
	hh_r(r);
	return s_a.discard_alpha;
}
int gs_hw_possible_clut_draw(gs_renderer_hw* r)
{
	hh(10u);
	hh_r(r);
	return s_a.clut;
}
int gs_hw_possible_clut_draw_aggressive(gs_renderer_hw* r)
{
	hh(11u);
	hh_r(r);
	return s_a.clut;
}
static bool hwp_sw_prim_render(struct gs_renderer_hw* r, bool invalidate_tc, bool add_ee_transfer)
{
	hh(12u);
	hh_r(r);
	hh(invalidate_tc);
	hh(add_ee_transfer);
	return s_a.cpu_done;
}
bool gs_hw_is_possible_channel_shuffle(const gs_renderer_hw* r)
{
	hh(13u);
	hh_r(r);
	return s_a.possible;
}
bool gs_hw_is_channel_shuffle_identity(const gs_renderer_hw* r, bool position)
{
	hh(14u);
	hh_r(r);
	hh(position);
	return s_a.identity;
}
bool gs_hw_is_page_copy(const gs_renderer_hw* r)
{
	hh(15u);
	hh_r(r);
	return s_a.page_copy;
}
bool gs_hw_is_split_clear_active(const gs_renderer_hw* r)
{
	hh(16u);
	hh_r(r);
	return s_a.split_active;
}
bool gs_hw_continue_split_clear(gs_renderer_hw* r)
{
	hh(17u);
	hh_r(r);
	return s_a.split_continue;
}
void gs_hw_finish_split_clear(gs_renderer_hw* r)
{
	hh(18u);
	hh_r(r);
}
bool gs_hw_draw_within_page(const gs_renderer_hw* r, u32 psm)
{
	hh(19u);
	hh_r(r);
	hh(psm);
	return s_a.within_page;
}
gs_tc_target* gs_tc_page_owner(gs_tc* tc, u32 BP, u32 BW, u32 PSM, int* x, int* y, int page_in_draw)
{
	hh(20u);
	hh(tc == &s_tc);
	hh(BP);
	hh(BW);
	hh(PSM);
	hh((u32)*x);
	hh((u32)*y);
	hh((u32)page_in_draw);
	if (!s_a.owner)
		return NULL;
	*x = s_a.owner_x;
	*y = s_a.owner_y;
	return s_side[s_cur].tgt[0];
}
bool gs_tc_widen_target(gs_tc_target* t, int new_width)
{
	hh(21u);
	hh(hwp_tgt_id(t));
	hh((u32)new_width);
	return true;
}
bool gs_tc_has_target_at(gs_fast_list* const lists[2], u32 BP, u32 BW)
{
	hh(22u);
	hh(lists == s_tc.lists);
	hh(BP);
	hh(BW);
	return s_a.has_target;
}
void gs_hw_offset_draw(gs_renderer_hw* r, s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset)
{
	hh(23u);
	hh_r(r);
	hh((u32)fbp_offset);
	hh((u32)zbp_offset);
	hh((u32)xoffset);
	hh((u32)yoffset);
}
void gs_hw_set_new_frame(gs_renderer_hw* r, u32 bp, u32 bw, u32 psm)
{
	hh(24u);
	hh_r(r);
	hh(bp);
	hh(bw);
	hh(psm);
	r->hw.m_cached_ctx.FRAME.FBP = bp >> 5;
	r->hw.m_cached_ctx.FRAME.FBW = bw;
	r->hw.m_cached_ctx.FRAME.PSM = psm;
}
void gs_hw_set_new_zbuf(gs_renderer_hw* r, u32 bp, u32 psm)
{
	hh(25u);
	hh_r(r);
	hh(bp);
	hh(psm);
	r->hw.m_cached_ctx.ZBUF.ZBP = bp >> 5;
	r->hw.m_cached_ctx.ZBUF.PSM = psm;
}
void gs_hw_split_texture_shuffle_draw_rect(const gs_renderer_hw* r, int out[4])
{
	hh(26u);
	hh_r(r);
	memcpy(out, s_a.split_rect, sizeof(s_a.split_rect));
}
bool gs_hw_next_draw_matches_shuffle(const gs_renderer_hw* r)
{
	hh(27u);
	hh_r(r);
	return s_a.next_matches;
}
bool gs_hw_is_starting_split_clear(gs_renderer_hw* r)
{
	hh(28u);
	hh_r(r);
	return s_a.starting_split;
}
void gs_hw_cleanup_draw(gs_renderer_hw* r, bool invalidate_temp_src)
{
	hh(29u);
	hh_r(r);
	hh(invalidate_temp_src);
}
bool gs_hw_try_to_resolve_single_page_framebuffer(gs_renderer_hw* r, GIFRegFRAME* FRAME, bool only_next_draw)
{
	hh(30u);
	hh_r(r);
	hh(FRAME == &r->hw.m_cached_ctx.FRAME);
	hh(only_next_draw);
	if (s_a.resolved)
		FRAME->FBW = (u32)s_a.resolved_fbw;
	return s_a.resolved;
}
void gs_hw_draw_rect_for_pages(u32 bw, u32 psm, u32 num_pages, int out[4])
{
	hh(31u);
	hh(bw);
	hh(psm);
	hh(num_pages);
	out[0] = 0;
	out[1] = 0;
	out[2] = (int)(bw * 64u);
	out[3] = (int)(num_pages * 32u);
}
void gs_hw_replace_vertices_with_sprite(gs_renderer_hw* r, const gs_recti* rect, const gs_point* size)
{
	hh(32u);
	hh_r(r);
	hh((u32)rect->x);
	hh((u32)rect->y);
	hh((u32)rect->z);
	hh((u32)rect->w);
	hh((u32)size->x);
	hh((u32)size->y);
	/* (the draw's rect becomes the sprite's) */
	memcpy(&r->gs.m_r, rect, sizeof(*rect));
}
u32 gs_hw_constant_clear_color(const gs_renderer_hw* r)
{
	hh(33u);
	hh_r(r);
	return s_a.clear_color;
}
u32 gs_hw_constant_clear_depth(const gs_renderer_hw* r)
{
	hh(34u);
	hh_r(r);
	return s_a.clear_depth;
}
gs_tc_target* gs_tc_get_exact_target(gs_fast_list* l, u32 BP, u32 BW, u32 end_bp)
{
	const bool rt = l == &s_tc.dst[GS_TC_RENDER_TARGET];
	hh(35u);
	hh(rt);
	hh(l == &s_tc.dst[GS_TC_DEPTH_STENCIL]);
	hh(BP);
	hh(BW);
	hh(end_bp);
	if (rt)
		return s_a.exact_rt ? s_side[s_cur].tgt[1] : NULL;
	return s_a.exact_ds ? s_side[s_cur].tgt[2] : NULL;
}
bool gs_hw_try_gs_mem_clear(gs_renderer_hw* r, bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp, bool no_ds,
	bool preserve_z, bool invalidate_z, u32 ds_end_bp)
{
	hh(36u);
	hh_r(r);
	hh(no_rt);
	hh(preserve_rt);
	hh(invalidate_rt);
	hh(rt_end_bp);
	hh(no_ds);
	hh(preserve_z);
	hh(invalidate_z);
	hh(ds_end_bp);
	return s_a.mem_cleared;
}
void gs_hw_get_valid_size(gs_renderer_hw* r, const gs_tc_source* tex, int size[2])
{
	hh(37u);
	hh_r(r);
	hh(tex != NULL);
	size[0] = s_a.valid_size[0];
	size[1] = s_a.valid_size[1];
}
static void hwp_target_size(u32 kind, gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand,
	int out[2])
{
	hh(kind);
	hh(heights == &s_tc.heights);
	hh(bp);
	hh(fbw);
	hh(psm);
	hh((u32)min_w);
	hh((u32)min_h);
	hh(can_expand);
	out[0] = 7;
	out[1] = 9;
}
void gs_tc_target_size(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2])
{
	hwp_target_size(38u, heights, bp, fbw, psm, min_w, min_h, can_expand, out);
}
void gs_tc_target_size_at(gs_fast_list* heights, u32 bp, u32 fbw, u32 psm, s32 min_w, s32 min_h, bool can_expand, int out[2])
{
	hwp_target_size(39u, heights, bp, fbw, psm, min_w, min_h, can_expand, out);
}

static void* hwp_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

/* A rect, valid or empty or reaching past the frame */
static void hwp_rect(int r[4], int lo, int span)
{
	r[0] = lo + (int)rnd_n(64);
	r[1] = lo + (int)rnd_n(64);
	r[2] = r[0] + (int)rnd_n((u32)span);
	r[3] = r[1] + (int)rnd_n((u32)span);
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static GSDrawingEnvironment env0;
	static gs_drawing_context ctx0;
	static GIFRegPRIM prim0;
	static gs_hw_cached_ctx cc0;
	u32 seed, i, fails = 0, calls = 0, gone_on = 0, moved = 0, split = 0, cleared = 0, shuffles = 0, cpu = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];
	s_tc.host.mem = &s_lm;
	for (k = 0; k < 2; k++)
	{
		hwp_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwp_alloc(sizeof(gs_renderer_hw));
		for (i = 0; i < HWP_NTGT; i++)
			s->tgt[i] = (gs_tc_target*)hwp_alloc(sizeof(gs_tc_target));
		s->ctx = (gs_drawing_context*)hwp_alloc(sizeof(gs_drawing_context));
		s->prim = (GIFRegPRIM*)hwp_alloc(sizeof(GIFRegPRIM));
		s->env = (GSDrawingEnvironment*)hwp_alloc(sizeof(GSDrawingEnvironment));
	}

	for (seed = 1; seed <= n; seed++)
	{
		gs_hw_draw_start d0;
		int m_r[4], sc[4], valid[HWP_NTGT][4];
		gs_point usize;
		u32 base_block, owner_tbw, vm_bytes;
		float pmin[4], tmin[4], pmax[4], tmax[4];
		bool channel_shuffle, partial, page_copy, process_texture0;
		u32 split_pages, split_high, split_fbp, split_tbp, split_fbw, last_fbmsk, clut_dirty;
		struct
		{
			bool ret;
			gs_hw_draw_start d;
			gs_hw_cached_ctx cc;
			int m_r[4], m_r_ns[4], sc[4];
			float p[8], t[8];
			bool process_texture, shuffle, partial, page_copy;
			int gaps, ts_type;
			u32 last_fbmsk, scissor_moved, clut_dirty;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the settings, the registers */
		GSConfig.UserHacks_DisableSafeFeatures = rnd_n(6) == 0;
		GSConfig.UserHacks_CPUCLUTRender = (int)rnd_n(3);
		GSConfig.PreloadFrameWithGSData = rnd_n(2);
		vm_bytes = rnd_n(3) == 0 ? 2u * VM_SIZE : VM_SIZE;
		rnd_bytes(&env0, sizeof(env0));
		rnd_bytes(&ctx0, offsetof(gs_drawing_context, scissor));
		rnd_bytes(&prim0, sizeof(prim0));
		rnd_bytes(&cc0, sizeof(cc0));
		cc0.FRAME.PSM = rnd_n(3) ? (rnd_n(2) ? PSMCT32 : PSMCT16) : rnd_n(64);
		cc0.TEX0.PSM = rnd_n(2) ? PSMCT32 : rnd_n(64);
		cc0.FRAME.FBW = rnd_n(4) == 0 ? rnd_n(2) : 1 + rnd_n(16);
		cc0.FRAME.FBP = rnd_n(0x200);
		cc0.ZBUF.ZBP = rnd_n(0x200);
		if (rnd_n(3) == 0)
			cc0.TEX0.TBP0 = cc0.FRAME.FBP << 5;
		else if (rnd_n(2))
			cc0.TEX0.TBP0 = (cc0.FRAME.FBP << 5) + rnd_n(0x800);
		cc0.TEX0.TBW = rnd_n(3) == 0 ? 1 : rnd_n(64);
		cc0.TEST.ATE = rnd_n(2);
		cc0.TEST.ATST = rnd_n(8);
		ctx0.FRAME.FBW = rnd_n(3) == 0 ? 1 : rnd_n(64);
		/* (near the origin, pages away, or before it) */
		hwp_rect(m_r, rnd_n(3) == 0 ? -200 : rnd_n(2) ? -8 : (int)rnd_n(600), 1200);
		if (rnd_n(3) == 0)
			m_r[3] = 1024 + (int)rnd_n(64) - 2;
		hwp_rect(sc, 0, 1200);
		for (i = 0; i < 4; i++)
		{
			pmin[i] = rnd_n(4) == 0 ? -0.0f : rnd_f(-16.0f, 1024.0f);
			pmax[i] = rnd_n(4) == 0 ? -0.0f : rnd_f(-16.0f, 1024.0f);
			tmin[i] = rnd_f(-16.0f, 1024.0f);
			tmax[i] = rnd_f(-16.0f, 1024.0f);
		}
		for (i = 0; i < HWP_NTGT; i++)
		{
			if (rnd_n(2))
				memcpy(valid[i], m_r, sizeof(m_r));
			else
				hwp_rect(valid[i], -8, 1200);
			if (rnd_n(4) == 0)
				valid[i][rnd_n(4)] += rnd_n(2) ? 1 : -1;
		}
		if (rnd_n(8) == 0)
		{
			/* a draw a page left of the origin and a page down, at index
			 * 0 of a one-page-wide frame */
			cc0.FRAME.PSM = PSMCT32;
			cc0.FRAME.FBW = 1;
			m_r[0] = -64 - (int)rnd_n(60);
			m_r[1] = 32 + (int)rnd_n(30);
			m_r[2] = m_r[0] + (int)rnd_n(400);
			m_r[3] = m_r[1] + (int)rnd_n(400);
		}
		usize.x = 1 + (int)rnd_n(1100);
		usize.y = 1 + (int)rnd_n(1100);
		base_block = rnd_n(2) ? (u32)(cc0.FRAME.FBP << 5) : rnd_n(0x4000);
		if (rnd_n(4) == 0)
		{
			/* the depth at exactly the owner's offset back */
			const u32 fb = gs_frame_block_for_memory(&cc0.FRAME, vm_bytes);
			const u32 zb = gs_zbuf_block_for_memory(&cc0.ZBUF, vm_bytes);
			base_block = fb - zb + rnd_n(2);
		}
		owner_tbw = rnd_n(2) ? cc0.FRAME.FBW : rnd_n(16);
		channel_shuffle = rnd_n(3) == 0;
		partial = rnd_n(2) != 0;
		page_copy = rnd_n(2) != 0;
		process_texture0 = rnd_n(2) != 0;
		split_pages = rnd_n(2) ? 0 : rnd_n(5);
		split_high = rnd_n(40);
		split_fbp = rnd_n(0x200);
		split_tbp = rnd_n(0x4000);
		split_fbw = rnd_n(3) == 0 ? 1 : 1 + rnd_n(16);
		if (rnd_n(2))
			ctx0.FRAME.FBW = rnd_n(2) ? 1 : split_fbw;
		last_fbmsk = rnd();
		clut_dirty = rnd_n(4);

		/* the start's */
		memset(&d0, 0, sizeof(d0));
		d0.draw_fm = rnd();
		d0.draw_zm = rnd_n(2) ? 0 : 0xffffffffu;
		d0.draw_fm_mask = rnd_n(2) ? 0xffffffffu : 0x00ffffffu;
		d0.draw_no_rt = rnd_n(4) == 0;
		d0.draw_no_ds = rnd_n(2) != 0;
		d0.draw_all_depth_tests_pass = rnd_n(2) != 0;
		d0.draw_sprite_tex = rnd_n(2) != 0;

		/* the answers */
		s_a.mem_clear = rnd_n(2) ? 0 : 1 + (int)rnd_n(3);
		s_a.striped = rnd_n(4) == 0;
		s_a.half = rnd_n(4) == 0;
		s_a.redundant = rnd_n(4) == 0;
		s_a.flip_rt = rnd_n(2) != 0;
		s_a.flip_ds = rnd_n(2) != 0;
		s_a.gaps = rnd_n(2) ? GS_GAPS_FULL_COVER : (int)rnd_n(4);
		s_a.depth_into_colour = rnd_n(6) == 0;
		s_a.depth_flip_ds = rnd_n(2) != 0;
		s_a.discarded = rnd_n(3) == 0;
		s_a.discard_rgb = rnd_n(2) != 0;
		s_a.discard_alpha = rnd_n(2) != 0;
		s_a.clut = (int)rnd_n(3);
		s_a.cpu_done = rnd_n(2) != 0;
		s_a.possible = rnd_n(2) != 0;
		s_a.identity = rnd_n(2) != 0;
		s_a.page_copy = rnd_n(2) != 0;
		s_a.split_active = rnd_n(6) == 0;
		s_a.split_continue = rnd_n(2) != 0;
		s_a.within_page = rnd_n(2) != 0;
		s_a.owner = rnd_n(2) != 0;
		s_a.has_target = rnd_n(2) != 0;
		s_a.owner_x = rnd_n(3) == 0 ? 0 : (int)rnd_n(512);
		s_a.owner_y = rnd_n(3) == 0 ? 0 : (int)rnd_n(512);
		hwp_rect(s_a.split_rect, 0, 1200);
		if (rnd_n(3) == 0)
		{
			/* the owner exactly as tall as the draw reaches */
			const int py = gs_psm[cc0.FRAME.PSM].pgs.y;
			usize.y = s_a.owner_y + m_r[3] - (rnd_n(2) && py ? (m_r[1] / py) * py : 0);
		}
		s_a.next_matches = rnd_n(3) == 0;
		s_a.starting_split = rnd_n(8) == 0;
		s_a.resolved = rnd_n(2) != 0;
		s_a.resolved_fbw = (int)rnd_n(4);
		s_a.clear_color = rnd_n(2) ? 0 : rnd();
		s_a.clear_depth = rnd_n(2) ? 0 : rnd();
		s_a.exact_rt = rnd_n(2) != 0;
		s_a.exact_ds = rnd_n(2) != 0;
		s_a.mem_cleared = rnd_n(2) != 0;
		s_a.valid_size[0] = (int)rnd_n(1024);
		s_a.valid_size[1] = (int)rnd_n(1024);

		for (k = 0; k < 2; k++)
		{
			hwp_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_hw_draw_start d = d0;

			s_lm.m_vm_bytes = vm_bytes;
			for (i = 0; i < HWP_NTGT; i++)
			{
				memset(s->tgt[i], 0, sizeof(*s->tgt[i]));
				memcpy(&s->tgt[i]->m_valid, valid[i], sizeof(valid[i]));
			}
			s->tgt[0]->m_unscaled_size = usize;
			s->tgt[0]->m_base_block = base_block;
			s->tgt[0]->m_TEX0.TBW = owner_tbw;

			*s->env = env0;
			*s->ctx = ctx0;
			memcpy(&s->ctx->scissor.in, sc, sizeof(sc));
			*s->prim = prim0;
			memset(&r->gs.m_mem, 0, sizeof(r->gs.m_mem));
			r->gs.m_mem.lm.m_vm_bytes = vm_bytes;
			GS_STATE_CLUT(&r->gs)->write.dirty = (u8)clut_dirty;
			r->gs.m_draw_env = s->env;
			r->gs.m_context = s->ctx;
			r->gs.PRIM = s->prim;
			memcpy(&r->gs.m_r, m_r, sizeof(m_r));
			memcpy(&r->gs.m_r_no_scissor, m_r, sizeof(m_r));
			memcpy(&r->gs.m_vt.m_min.p, pmin, sizeof(pmin));
			memcpy(&r->gs.m_vt.m_max.p, pmax, sizeof(pmax));
			memcpy(&r->gs.m_vt.m_min.t, tmin, sizeof(tmin));
			memcpy(&r->gs.m_vt.m_max.t, tmax, sizeof(tmax));
			r->gs.m_channel_shuffle = channel_shuffle;
			r->gs.m_process_texture = process_texture0;
			r->gs.m_primitive_covers_without_gaps = 9;

			r->hw.m_cached_ctx = cc0;
			r->hw.m_channel_shuffle_partial = partial;
			r->hw.m_channel_shuffle_page_copy = page_copy;
			r->hw.m_last_channel_shuffle_fbmsk = last_fbmsk;
			r->hw.m_scissor_moved = NULL;
			r->hw.m_texture_shuffle_info.type = 3;
			r->hw.m_split_texture_shuffle_pages = split_pages;
			r->hw.m_split_texture_shuffle_pages_high = split_high;
			r->hw.m_split_texture_shuffle_start_FBP = split_fbp;
			r->hw.m_split_texture_shuffle_start_TBP = split_tbp;
			r->hw.m_split_texture_shuffle_fbw = split_fbw;
			r->hw.SwPrimRender = hwp_sw_prim_render;

			s_cur = k;
			s_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			out[k].ret = k == 0 ? gs_hw_draw_prepare(r, &d) : ref_draw_prepare(r, &d);
			if (out[k].ret)
				out[k].d = d;
			out[k].cc = r->hw.m_cached_ctx;
			memcpy(out[k].m_r, &r->gs.m_r, sizeof(out[k].m_r));
			memcpy(out[k].m_r_ns, &r->gs.m_r_no_scissor, sizeof(out[k].m_r_ns));
			memcpy(out[k].sc, &s->ctx->scissor.in, sizeof(out[k].sc));
			memcpy(out[k].p, &r->gs.m_vt.m_min.p, 16);
			memcpy(out[k].p + 4, &r->gs.m_vt.m_max.p, 16);
			memcpy(out[k].t, &r->gs.m_vt.m_min.t, 16);
			memcpy(out[k].t + 4, &r->gs.m_vt.m_max.t, 16);
			out[k].process_texture = r->gs.m_process_texture;
			out[k].shuffle = r->gs.m_channel_shuffle;
			out[k].partial = r->hw.m_channel_shuffle_partial;
			out[k].page_copy = r->hw.m_channel_shuffle_page_copy;
			out[k].gaps = r->gs.m_primitive_covers_without_gaps;
			out[k].ts_type = r->hw.m_texture_shuffle_info.type;
			out[k].last_fbmsk = r->hw.m_last_channel_shuffle_fbmsk;
			out[k].scissor_moved = r->hw.m_scissor_moved == s->ctx;
			out[k].clut_dirty = GS_STATE_CLUT(&r->gs)->write.dirty;
			out[k].calls = s_calls;
		}
		calls++;
		gone_on += out[0].ret;
		moved += out[0].scissor_moved;
		split += split_pages > 0 && out[0].ret;
		cleared += s_a.mem_cleared && !out[0].ret && s_a.mem_clear;
		shuffles += !channel_shuffle && out[0].shuffle;
		cpu += s_a.clut == GS_HW_CLUT_DRAW_CPU && !out[0].ret;
		if (memcmp(&out[0], &out[1], sizeof(out[0])) != 0 && fails++ < 12)
			printf("FAIL seed %u\n", seed);
	}
	printf("%s: gshwdrawprepare, %u draws (%u go on, %u moved onto a page owner, %u split texture shuffles, %u channel shuffles "
		   "found, %u cleared in memory or ended by a clear, %u palettes tried on the CPU), %u differ\n",
		fails ? "FAIL" : "PASS", calls, gone_on, moved, split, shuffles, cleared, cpu, fails);
	return fails != 0;
}
