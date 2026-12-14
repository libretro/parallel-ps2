/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWOutput.c against the C++ it replaces (reference.cpp): random
 * vsyncs, read circuit outputs and feedback outputs, from random display
 * registers, draw transfers, Ridge Racer V settings, memory sizes and
 * texture cache answers. Both sides make the same call from the same
 * state; after each, the state each left (the displays, the transfers
 * kept, the skips, the VR outputs, the preloading setting), what each
 * answered and every call each made into the cache, the device and the
 * state must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memalign.h>
#include <libretro.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCCreate.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCLookup.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSPresent.h"

void ref_vsync(gs_renderer_hw* r, u32 field, bool registers_written, bool idle_frame);
GS_TC_TEX* ref_get_output(gs_renderer_hw* r, int i, float* scale, int* y_offset);
GS_TC_TEX* ref_get_feedback_output(gs_renderer_hw* r, float* scale);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
int gs_state_n;
int gs_state_last_transfer_draw_n;
static void RETRO_CALLCONV hwo_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwo_log;

#define HWO_TEX_BYTES 512
#define HWO_NTEX 4
#define HWO_NT 4

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }

/* Each side: the renderer, its registers, textures, targets and device */
typedef struct hwo_side
{
	gs_renderer_hw* r;
	GSPrivRegSet* regs;
	gs_texture* tex[HWO_NTEX];
	gs_tc_target t[HWO_NT];
	gs_device dev;
} hwo_side;
static hwo_side s_side[2];
static int s_cur;

static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
gs_device* g_gs_device_c;
static gs_local_memory* s_mem;
static const int s_create_env_tag = 1, s_lookup_env_tag = 2;

/* The case's answers, the same for both sides */
static int s_pick_find, s_pick_new, s_pick_display;
static u32 s_sub_mask;
static float s_scale_factor;
static gs_point s_fb_size[3]; /* by display + 1 */
static int s_rm_fbp, s_rm_x;

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static void hhf(float f)
{
	u32 u;
	memcpy(&u, &f, 4);
	hh(u);
}
static u32 hwo_target_id(const gs_tc_target* t)
{
	int i;
	for (i = 0; i < HWO_NT; i++)
		if (t == &s_side[s_cur].t[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
static u32 hwo_tex_id(const void* p)
{
	int k, i;
	for (k = 0; k < 2; k++)
		for (i = 0; i < HWO_NTEX; i++)
			if (p == (const void*)s_side[k].tex[i])
				return 1u + (u32)i;
	return p ? 0xffffffffu : 0;
}
static gs_tc_target* hwo_pick(int k) { return k < 0 ? NULL : &s_side[s_cur].t[k]; }
static void hh_tex0(GIFRegTEX0 T)
{
	hh((u32)T.TBP0);
	hh((u32)T.TBW);
	hh((u32)T.PSM);
	hh((u32)(T.U64 >> 32));
	hh((u32)T.U64);
}
static void hh_rect(const int r[4])
{
	hh((u32)r[0]);
	hh((u32)r[1]);
	hh((u32)r[2]);
	hh((u32)r[3]);
}

/* --- the cache, the device, the state: stand-ins ------------------------ */
const gs_tc_create_env* gs_tc_create_env_of(gs_tc* tc)
{
	hh(tc == &s_tc ? 101u : 103u);
	return (const gs_tc_create_env*)(const void*)&s_create_env_tag;
}
const gs_tc_lookup_env* gs_tc_lookup_env_of(gs_tc* tc)
{
	hh(tc == &s_tc ? 107u : 109u);
	return (const gs_tc_lookup_env*)(const void*)&s_lookup_env_tag;
}
gs_tc_target* gs_tc_find_target(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a)
{
	hh(1u);
	hh((const void*)e == (const void*)&s_lookup_env_tag);
	hh_tex0(a->TEX0);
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
	hh_rect(a->draw_rect);
	hh(a->is_shuffle);
	hh(a->possible_clear);
	hh(a->preserve_scale);
	hh(hwo_target_id(a->keep));
	hh(hwo_target_id(a->in_use));
	return hwo_pick(s_pick_find);
}
static void hh_new(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2], float scale,
	int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src)
{
	hh((const void*)e == (const void*)&s_create_env_tag);
	hh_tex0(TEX0);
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
	hh_rect(draw_rect);
	hh(src ? 7u : 0u);
}
gs_tc_target* gs_tc_new_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src)
{
	hh(2u);
	hh_new(e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target, draw_rect, src);
	return hwo_pick(s_pick_new);
}
gs_tc_target* gs_tc_new_target_at(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src, u32 bp, u32 bytes)
{
	hh(3u);
	hh_new(e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target, draw_rect, src);
	hh(bp);
	hh(bytes);
	return hwo_pick(s_pick_new);
}
gs_tc_target* gs_tc_lookup_display_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], float scale,
	bool is_feedback, bool preload)
{
	hh(4u);
	hh((const void*)e == (const void*)&s_create_env_tag);
	hh_tex0(TEX0);
	hh((u32)size[0]);
	hh((u32)size[1]);
	hhf(scale);
	hh(is_feedback);
	hh(preload);
	return hwo_pick(s_pick_display);
}
void gs_tc_target_update(gs_tc_target* t, bool cannot_scale)
{
	hh(5u);
	hh(hwo_target_id(t));
	hh(cannot_scale);
}
void gs_tc_sync_sub_targets(gs_fast_list* rts, gs_tc_target* rt, gs_tc_update_fn update, void* ctx)
{
	int i;
	hh(6u);
	hh(rts == &s_tc.dst[GS_TC_RENDER_TARGET] ? 11u : 13u);
	hh(hwo_target_id(rt));
	hh(ctx == (void*)&s_tc ? 17u : 19u);
	for (i = 0; i < HWO_NT; i++)
		if (s_sub_mask & (1u << i))
			update(ctx, &s_side[s_cur].t[i]);
}
void gs_tc_inc_age(gs_tc* tc)
{
	hh(7u);
	hh(tc == &s_tc);
}
void gs_tc_remove_all(gs_tc* tc, bool sources, bool targets, bool hash_cache)
{
	hh(8u);
	hh(tc == &s_tc);
	hh(sources);
	hh(targets);
	hh(hash_cache);
}
void gs_device_purge_pool(gs_device* dev)
{
	hh(9u);
	hh(dev == &s_side[s_cur].dev);
}
void gs_present_vsync(gs_present* p, u32 field, bool registers_written, bool idle_frame)
{
	hh(10u);
	hh(p == &s_side[s_cur].r->gs.m_present);
	hh(field);
	hh(registers_written);
	hh(idle_frame);
}
float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r)
{
	hh(12u);
	hh(r == s_side[s_cur].r);
	return s_scale_factor;
}
gs_point gs_pcrtc_framebuffer_size(const gs_pcrtc* p, int display)
{
	hh(13u);
	hh(p == &s_side[s_cur].r->gs.PCRTCDisplays);
	hh((u32)display);
	return s_fb_size[display + 1];
}
void gs_pcrtc_remove_framebuffer_offset(gs_pcrtc* p, int display)
{
	gs_pcrtc_display* const d = &p->PCRTCDisplays[display < 0 ? 1 : display];
	hh(14u);
	hh(p == &s_side[s_cur].r->gs.PCRTCDisplays);
	hh((u32)display);
	/* (the offset taken out moves the base and the rect: what follows
	 * reads them after) */
	d->FBP = d->FBP + s_rm_fbp < 0 ? 0 : d->FBP + s_rm_fbp; /* (a base is never below 0) */
	d->framebufferRect.x += s_rm_x;
	d->framebufferRect.z += s_rm_x;
}

/* --- sides --------------------------------------------------------------- */
static void side_init(hwo_side* s)
{
	int i;
	s->r = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	s->regs = (GSPrivRegSet*)memalign_alloc(64, sizeof(GSPrivRegSet));
	memset(s->regs, 0, sizeof(GSPrivRegSet));
	s->r->gs.m_regs = s->regs;
	gs_array_init(&s->r->gs.m_draw_transfers, sizeof(gs_upload_queue));
	gs_array_reserve(&s->r->gs.m_draw_transfers, 16);
	for (i = 0; i < HWO_NTEX; i++)
	{
		s->tex[i] = (gs_texture*)memalign_alloc(64, HWO_TEX_BYTES);
		memset(s->tex[i], 0, HWO_TEX_BYTES);
	}
	memset(s->t, 0, sizeof(s->t));
	memset(&s->dev, 0, sizeof(s->dev));
}
static void side_free(hwo_side* s)
{
	int i;
	gs_array_free(&s->r->gs.m_draw_transfers);
	for (i = 0; i < HWO_NTEX; i++)
		memalign_free(s->tex[i]);
	memalign_free(s->regs);
	memalign_free(s->r);
}

/* What a side left */
typedef struct hwo_out
{
	gs_pcrtc pcrtc;
	u32 transfers;
	int draws[16];
	int skip, skip_offset;
	bool after_load;
	u32 vr_tex[2], vr_bp[2];
	float vr_scale[2];
	int preloading;
	u32 ret;
	float scale;
	int y_offset;
	u32 calls;
} hwo_out;
static void hwo_out_of(const hwo_side* s, hwo_out* o)
{
	const gs_hw_state* const h = &s->r->hw;
	u32 i;
	o->pcrtc     = s->r->gs.PCRTCDisplays;
	o->transfers = (u32)s->r->gs.m_draw_transfers.count;
	memset(o->draws, 0, sizeof(o->draws));
	for (i = 0; i < o->transfers && i < 16; i++)
		o->draws[i] = GS_ARRAY_AT(&s->r->gs.m_draw_transfers, gs_upload_queue, i).draw;
	o->skip        = h->m_skip;
	o->skip_offset = h->m_skip_offset;
	o->after_load  = h->m_display_after_load;
	for (i = 0; i < 2; i++)
	{
		o->vr_tex[i]   = hwo_tex_id(h->m_vr_output_tex[i]);
		o->vr_bp[i]    = h->m_vr_output_bp[i];
		o->vr_scale[i] = h->m_vr_output_scale[i];
	}
	o->preloading = (int)GSConfig.TexturePreloading;
}
static int hwo_same(const hwo_out* a, const hwo_out* b)
{
	return memcmp(&a->pcrtc, &b->pcrtc, sizeof(a->pcrtc)) == 0 && a->transfers == b->transfers
		&& memcmp(a->draws, b->draws, sizeof(a->draws)) == 0 && a->skip == b->skip && a->skip_offset == b->skip_offset
		&& a->after_load == b->after_load && memcmp(a->vr_tex, b->vr_tex, sizeof(a->vr_tex)) == 0
		&& memcmp(a->vr_bp, b->vr_bp, sizeof(a->vr_bp)) == 0 && a->vr_scale[0] == b->vr_scale[0]
		&& a->vr_scale[1] == b->vr_scale[1] && a->preloading == b->preloading && a->ret == b->ret && a->scale == b->scale
		&& a->y_offset == b->y_offset && a->calls == b->calls;
}

static const int s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMT8};

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 20000;
	u32 seed, step, i, fails = 0, calls = 0, shown = 0, offsets = 0, made = 0, upper = 0;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_mem = (gs_local_memory*)memalign_alloc(64, sizeof(gs_local_memory));
	memset(s_mem, 0, sizeof(gs_local_memory));
	s_tc.host.mem = s_mem;
	side_init(&s_side[0]);
	side_init(&s_side[1]);

	for (seed = 1; seed <= n; seed++)
	{
		int k;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		for (k = 0; k < 2; k++)
		{
			gs_hw_state* const h = &s_side[k].r->hw;
			memset(h->m_vr_output_tex, 0, sizeof(h->m_vr_output_tex));
			memset(h->m_vr_output_bp, 0, sizeof(h->m_vr_output_bp));
			memset(h->m_vr_output_scale, 0, sizeof(h->m_vr_output_scale));
		}
		for (step = 0; step < 40; step++)
		{
			const u32 op = rnd_n(4);
			const int disp = (int)rnd_n(3) - 1;
			const u32 field = rnd_n(2);
			const bool regs_written = rnd_n(2) != 0;
			const bool idle = rnd_n(4) == 0;
			const int preload0 = (int)rnd_n(3);
			gs_pcrtc pc;
			gs_upload_queue q[8];
			u32 nq, ext;
			bool after_load, skip_set;
			hwo_out oa, ob;

			/* the displays, the feedback write, the settings */
			memset(&pc, 0, sizeof(pc));
			for (i = 0; i < 2; i++)
			{
				gs_pcrtc_display* d = &pc.PCRTCDisplays[i];
				d->FBP = (int)rnd_n(0x200);
				d->FBW = rnd_n(6) ? (int)rnd_n(11) : 0;
				d->PSM = s_psms[rnd_n(6)];
				d->framebufferRect.x = (int)rnd_n(64);
				d->framebufferRect.y = (int)rnd_n(64);
				d->framebufferRect.z = rnd_n(6) ? d->framebufferRect.x + 1 + (int)rnd_n(640) : d->framebufferRect.x;
				d->framebufferRect.w = rnd_n(6) ? d->framebufferRect.y + 1 + (int)rnd_n(480) : (int)rnd_n(64);
			}
			for (i = 0; i < 3; i++)
			{
				s_fb_size[i].x = rnd_n(8) ? (int)rnd_n(1024) : -1 - (int)rnd_n(4);
				s_fb_size[i].y = rnd_n(8) ? (int)rnd_n(1024) : -1 - (int)rnd_n(4);
			}
			ext = rnd();
			s_rm_fbp = rnd_n(3) ? 0 : (int)rnd_n(9) - 4;
			s_rm_x   = rnd_n(3) ? 0 : (int)rnd_n(9) - 4;
			GSConfig.RR5DisplayWidth = rnd_n(3) ? 0 : (rnd_n(2) ? 640 : 512);
			GSConfig.PreloadFrameWithGSData = rnd_n(2) != 0;
			/* Ridge Racer V's own buffers (PSMCT32, 10 pages wide, at page 0
			 * or 70), which its patch moves to the upper bank */
			if (GSConfig.RR5DisplayWidth && rnd_n(2))
			{
				for (i = 0; i < 2; i++)
				{
					pc.PCRTCDisplays[i].FBP = rnd_n(2) ? 70 : 0;
					pc.PCRTCDisplays[i].FBW = 10;
					pc.PCRTCDisplays[i].PSM = PSMCT32;
				}
				ext = (ext & ~0xfffffu) | (rnd_n(2) ? 2240u : 0u) | (10u << 14);
			}
			s_mem->m_vm_bytes = rnd_n(2) ? VM_SIZE : 2u * VM_SIZE;
			s_tc.hash.memory_usage = rnd_n(6) ? (u64)rnd_n(1u << 30) : (u64)(1u << 30) + rnd_n(3);
			s_scale_factor = (float)(1 + rnd_n(4)) * 0.5f;
			s_pick_find    = (int)rnd_n(HWO_NT + 1) - 1;
			s_pick_new     = (int)rnd_n(HWO_NT + 1) - 1;
			s_pick_display = (int)rnd_n(HWO_NT + 1) - 1;
			s_sub_mask     = rnd_n(16);
			gs_state_n                    = 100 + (int)rnd_n(100);
			gs_state_last_transfer_draw_n = gs_state_n - (int)rnd_n(10);
			nq = rnd_n(9);
			memset(q, 0, sizeof(q));
			for (i = 0; i < nq; i++)
				q[i].draw = gs_state_n - (int)rnd_n(120);
			after_load = rnd_n(3) == 0;
			skip_set = rnd_n(2) != 0;

			for (k = 0; k < 2; k++)
			{
				hwo_side* const s = &s_side[k];
				gs_hw_state* const h = &s->r->hw;
				int t;
				s->r->gs.PCRTCDisplays = pc;
				memcpy(&s->regs->EXTBUF, &ext, sizeof(ext));
				s->r->gs.m_draw_transfers.count = 0;
				for (i = 0; i < nq; i++)
					*(gs_upload_queue*)gs_array_push(&s->r->gs.m_draw_transfers) = q[i];
				h->m_display_after_load = after_load;
				h->m_skip        = skip_set ? 3 : 0;
				h->m_skip_offset = skip_set ? 1 : 0;
				for (t = 0; t < HWO_NT; t++)
				{
					s->t[t].m_texture    = (GS_TC_TEX*)s->tex[t];
					s->t[t].m_base_block = (u32)(((seed * 7u + step * 13u + (u32)t * 29u) % 0x400u));
					s->t[t].m_scale      = (float)(1 + ((seed + (u32)t) & 3));
				}
			}

			for (k = 0; k < 2; k++)
			{
				gs_renderer_hw* const r = s_side[k].r;
				float scale = -1.0f;
				int y_offset = -7;
				GS_TC_TEX* ret = NULL;
				s_cur = k;
				g_gs_device_c = &s_side[k].dev;
				GSConfig.TexturePreloading = preload0;
				s_calls = 0;
				switch (op)
				{
					case 0:
						if (k == 0)
							gs_hw_vsync(r, field, regs_written, idle);
						else
							ref_vsync(r, field, regs_written, idle);
						break;
					case 1: case 2:
						ret = k == 0 ? gs_hw_get_output(r, disp, &scale, &y_offset) : ref_get_output(r, disp, &scale, &y_offset);
						break;
					default:
						ret = k == 0 ? gs_hw_get_feedback_output(r, &scale) : ref_get_feedback_output(r, &scale);
						break;
				}
				hwo_out_of(&s_side[k], k == 0 ? &oa : &ob);
				(k == 0 ? &oa : &ob)->ret      = hwo_tex_id(ret);
				(k == 0 ? &oa : &ob)->scale    = scale;
				(k == 0 ? &oa : &ob)->y_offset = y_offset;
				(k == 0 ? &oa : &ob)->calls    = s_calls;
			}
			calls++;
			shown   += oa.ret != 0;
			offsets += oa.y_offset != -7;
			made    += op == 3 && oa.ret != 0 && s_pick_find < 0 && GSConfig.RR5DisplayWidth;
			upper   += oa.ret != 0 && oa.vr_bp[0] + oa.vr_bp[1] != 0 && GSConfig.RR5DisplayWidth == 640;
			if (!hwo_same(&oa, &ob) && fails++ < 12)
				printf("FAIL seed %u step %u op %u\n", seed, step, op);
		}
	}
	side_free(&s_side[0]);
	side_free(&s_side[1]);
	memalign_free(s_mem);
	printf("%s: gshwoutput, %u calls (%u pictures, %u moved down, %u made for feedback, %u Ridge Racer V), %u differ\n",
		fails ? "FAIL" : "PASS", calls, shown, offsets, made, upper, fails);
	return fails != 0;
}
