/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWHle.c and GSRendererHWLife.c against the C++ they replace
 * (reference.cpp). HLE draws are begun onto a target or a depth buffer,
 * with a texture or not, at random scales and rects. They are changed as
 * the game's fixes change them (blending, depth writes, the texture the
 * target itself) and drawn, with every mix of device features, a copy
 * made or not. Between draws there are resets, state loads with targets
 * got back or not, settings changes, palette lookups and the cache
 * emptied or read back. Both sides take the same call from the same
 * state; the draw config each leaves and draws, its vertices and
 * indices, the renderer's settings and every call made into the texture
 * cache, the device and the state must match. */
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
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCPaletteSource.h"
#include "GS/Renderers/HW/GSTCReadback.h"
#include "GS/Renderers/HW/GSTCTargetLife.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureBase.h"
#include "GS/GSState.h"
#include "GS/Renderers/HW/GSObjectPool.h"

void ref_destroy(gs_renderer_hw* r);
void ref_purge_texture_cache(gs_renderer_hw* r, bool sources, bool targets, bool hash_cache);
void ref_readback_texture_cache(gs_renderer_hw* r);
void ref_reset(gs_renderer_hw* r, bool hardware_reset);
void ref_update_settings(gs_renderer_hw* r, const EmuGSOptions* old_config);
GS_TC_TEX* ref_lookup_palette_source(gs_renderer_hw* r, u32 CBP, u32 CPSM, u32 CBW, gs_point* offset, float* scale,
	float* sample, const gs_point* size);
gs_hw_draw_config* ref_begin_hle_draw(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, float rt_scale, GS_TC_TEX* tex,
	float tex_scale, const int unscaled_rect[4]);
void ref_end_hle_draw(gs_renderer_hw* r, bool force_copy_on_hazard);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
bool GSSnapshotSave;
bool GSSnapshotLoad;
u64 GSSnapshotKey;
static void RETRO_CALLCONV hwh_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwh_log;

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

#define HWH_NTEX 4
typedef struct hwh_side
{
	gs_renderer_hw* r;
	gs_device* dev;
	gs_texture* tex[HWH_NTEX]; /* rt, ds, a texture, the copy */
	gs_tc_target* pal;
} hwh_side;
static hwh_side s_side[2];
static int s_cur;

static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
gs_device* g_gs_device_c;
static const int s_life_tag = 1;

/* The case's answers, the same for both sides */
static bool s_restored, s_pal_found, s_copy_made;
static int s_pal_off[2];
static float s_pal_scale, s_pal_sample;

/* What each side drew */
typedef struct hwh_drawn
{
	bool drawn;
	gs_hw_draw_config conf;
	union gs_vertex v[4];
	u16 idx[6];
} hwh_drawn;
static hwh_drawn s_drawn[2];

static u32 s_calls;
static void hh(u32 v) { s_calls = (s_calls ^ v) * 16777619u; }
static u32 hwh_tex_id(const void* t)
{
	int i;
	for (i = 0; i < HWH_NTEX; i++)
		if (t == (const void*)s_side[s_cur].tex[i])
			return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}

/* (GSRendererHWSetup.c's) */
void gs_hw_reset_states(gs_renderer_hw* r)
{
	hh(1u);
	memset(&r->hw.m_conf, 0, offsetof(gs_hw_draw_config, cb_vs));
}
void gs_tc_remove_all(gs_tc* tc, bool sources, bool targets, bool hash_cache)
{
	hh(2u);
	hh(tc == &s_tc);
	hh(sources);
	hh(targets);
	hh(hash_cache);
}
void gs_tc_readback_all(gs_tc* tc)
{
	hh(3u);
	hh(tc == &s_tc);
}
const gs_tc_life_env* gs_tc_life_env_of(gs_tc* tc)
{
	hh(tc == &s_tc ? 4u : 5u);
	return (const gs_tc_life_env*)(const void*)&s_life_tag;
}
bool gs_tc_snapshot_restore(const gs_tc_life_env* e, u64 key)
{
	hh(6u);
	hh((const void*)e == (const void*)&s_life_tag);
	hh((u32)key);
	hh((u32)(key >> 32));
	return s_restored;
}
void gs_tc_pages_restored_targets(gs_tc_readback* rb, gs_fast_list* const lists[2])
{
	hh(7u);
	hh(rb == &s_tc.rb);
	hh(lists == s_tc.lists);
}
gs_tc_target* gs_tc_lookup_palette_target(gs_fast_list* rts, u32 CBP, u32 CPSM, u32 CBW, const int size[2],
	int half_pixel_offset, int offset[2], float* scale, float* sample)
{
	hh(8u);
	hh(rts == &s_tc.dst[GS_TC_RENDER_TARGET]);
	hh(CBP);
	hh(CPSM);
	hh(CBW);
	hh((u32)size[0]);
	hh((u32)size[1]);
	hh((u32)half_pixel_offset);
	if (!s_pal_found)
		return NULL;
	offset[0] = s_pal_off[0];
	offset[1] = s_pal_off[1];
	*scale = s_pal_scale;
	*sample = s_pal_sample;
	return s_side[s_cur].pal;
}
void gs_state_reset_base(struct gs_state* s, bool hardware_reset)
{
	hh(9u);
	hh(s == &s_side[s_cur].r->gs);
	hh(hardware_reset);
}
void gs_state_update_settings_base(struct gs_state* s, const EmuGSOptions* old_config)
{
	hh(10u);
	hh(s == &s_side[s_cur].r->gs);
	hh(old_config->UpscaleMultiplier == 2.0f);
}
gs_texture* gs_device_create_texture(gs_device* dev, int w, int h, int mipmap_levels, unsigned format, bool prefer_reuse)
{
	hh(11u);
	hh(dev == s_side[s_cur].dev);
	hh((u32)w);
	hh((u32)h);
	hh((u32)mipmap_levels);
	hh(format);
	hh(prefer_reuse);
	return s_copy_made ? s_side[s_cur].tex[3] : NULL;
}
void gs_device_recycle(gs_device* dev, gs_texture* t)
{
	hh(12u);
	hh(dev == s_side[s_cur].dev);
	hh(hwh_tex_id(t));
}
static void hwh_copy_rect(gs_device* dev, gs_texture* sTex, gs_texture* dTex, const gs_recti* r, u32 destX, u32 destY)
{
	hh(13u);
	hh(dev == s_side[s_cur].dev);
	hh(hwh_tex_id(sTex));
	hh(hwh_tex_id(dTex));
	hh((u32)r->x);
	hh((u32)r->y);
	hh((u32)r->z);
	hh((u32)r->w);
	hh(destX);
	hh(destY);
}
static void hwh_render_hw(gs_device* dev, struct GSHWDrawConfig* config)
{
	const gs_hw_draw_config* const c = (const gs_hw_draw_config*)(const void*)config;
	hwh_drawn* const d = &s_drawn[s_cur];
	hh(14u);
	hh(dev == s_side[s_cur].dev);
	hh(c == &s_side[s_cur].r->hw.m_conf);
	d->drawn = true;
	memcpy(&d->conf, c, sizeof(d->conf));
	memcpy(d->v, c->verts, sizeof(d->v));
	memcpy(d->idx, c->indices, sizeof(d->idx));
}

/* A draw config, its pointers as which they are */
static void hwh_conf_of(gs_hw_draw_config* out, const gs_hw_draw_config* c)
{
	memcpy(out, c, sizeof(*out));
	out->rt = (gs_texture*)(size_t)hwh_tex_id(c->rt);
	out->ds = (gs_texture*)(size_t)hwh_tex_id(c->ds);
	out->tex = (gs_texture*)(size_t)hwh_tex_id(c->tex);
	out->pal = (gs_texture*)(size_t)hwh_tex_id(c->pal);
	out->verts = (const union gs_vertex*)(size_t)(c->verts != NULL);
	out->indices = (const u16*)(size_t)(c->indices != NULL);
	out->drawlist = (const u32*)(size_t)(c->drawlist != NULL);
}

static struct gs_device_ops s_ops;

static void* hwh_alloc(size_t n)
{
	void* p = memalign_alloc(64, n);
	memset(p, 0, n);
	return p;
}

/* GSRendererHWLife.c also builds the renderer and fills its call table
 * (since 794a4eb8e): what those reach is not under test, and aborts if
 * a call ever gets there. */
static void hle_unreached(const char* who)
{
	fprintf(stderr, "gshwhle: %s reached\n", who);
	abort();
}
bool gs_hw_can_draw_runs(gs_renderer_hw* r) { (void)r; hle_unreached("gs_hw_can_draw_runs"); return false; }
bool gs_hw_can_upscale(void) { hle_unreached("gs_hw_can_upscale"); return false; }
void gs_hw_draw(gs_renderer_hw* r) { (void)r; hle_unreached("gs_hw_draw"); }
bool gs_hw_edges_create(gs_renderer_hw* r) { (void)r; return true; }
void gs_hw_edges_destroy(gs_renderer_hw* r) { (void)r; }
GS_TC_TEX* gs_hw_get_feedback_output(gs_renderer_hw* r, float* scale) { (void)r; (void)scale; hle_unreached("gs_hw_get_feedback_output"); return NULL; }
GS_TC_TEX* gs_hw_get_output(gs_renderer_hw* r, int i, float* scale, int* y_offset) { (void)r; (void)i; (void)scale; (void)y_offset; hle_unreached("gs_hw_get_output"); return NULL; }
bool gs_hw_get_vr_depth(gs_renderer_hw* r, gs_texture* color, gs_texture** depth, bool* encoded, float* z_scale)
{ (void)r; (void)color; (void)depth; (void)encoded; (void)z_scale; hle_unreached("gs_hw_get_vr_depth"); return false; }
void gs_hw_invalidate_local_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* b, const int rc[4], bool clut) { (void)r; (void)b; (void)rc; (void)clut; hle_unreached("gs_hw_invalidate_local_mem"); }
void gs_hw_invalidate_video_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* b, const int rc[4]) { (void)r; (void)b; (void)rc; hle_unreached("gs_hw_invalidate_video_mem"); }
void gs_hw_move(gs_renderer_hw* r) { (void)r; hle_unreached("gs_hw_move"); }
void gs_hw_vsync(gs_renderer_hw* r, u32 field, bool registers_written, bool idle_frame) { (void)r; (void)field; (void)registers_written; (void)idle_frame; hle_unreached("gs_hw_vsync"); }
void gs_node_pools_release(void) { hle_unreached("gs_node_pools_release"); }
void gs_renderer_hw_cpu_init(gs_renderer_hw* r) { (void)r; hle_unreached("gs_renderer_hw_cpu_init"); }
void gs_renderer_hw_sw_release(gs_renderer_hw* r) { (void)r; hle_unreached("gs_renderer_hw_sw_release"); }
float gs_renderer_hw_texture_scale_factor(gs_renderer_hw* r) { (void)r; hle_unreached("gs_renderer_hw_texture_scale_factor"); return 1.0f; }
void gs_renderer_hw_update_render_fixes(gs_renderer_hw* r) { (void)r; hle_unreached("gs_renderer_hw_update_render_fixes"); }
void gs_state_deinit(struct gs_state* st) { (void)st; hle_unreached("gs_state_deinit"); }
void gs_state_init(struct gs_state* st) { (void)st; hle_unreached("gs_state_init"); }
void gs_state_mem_deinit(struct gs_state* st) { (void)st; hle_unreached("gs_state_mem_deinit"); }
void gs_state_mem_init(struct gs_state* st) { (void)st; hle_unreached("gs_state_mem_init"); }
struct gs_tc* gs_tc_create(gs_renderer_hw* r) { (void)r; hle_unreached("gs_tc_create"); return NULL; }
void gs_tc_destroy(struct gs_tc* tc) { (void)tc; hle_unreached("gs_tc_destroy"); }
void gs_tc_pages_restored(gs_tc_readback* rb, const u32* changed) { (void)rb; (void)changed; hle_unreached("gs_tc_pages_restored"); }
void gs_tc_release_device(gs_tc* tc) { (void)tc; hle_unreached("gs_tc_release_device"); }
void gs_tc_snapshot_take(const gs_tc_life_env* e, u64 key) { (void)e; (void)key; hle_unreached("gs_tc_snapshot_take"); }

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 100000;
	static gs_hw_draw_config conf0;
	u32 seed, i, fails = 0, calls = 0, begun = 0, drawn = 0, copied = 0, fb = 0, loads = 0;
	int k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[0] = &s_tc.dst[0];
	s_tc.lists[1] = &s_tc.dst[1];
	s_ops.copy_rect = hwh_copy_rect;
	s_ops.render_hw = hwh_render_hw;
	for (k = 0; k < 2; k++)
	{
		hwh_side* const s = &s_side[k];
		s->r = (gs_renderer_hw*)hwh_alloc(sizeof(gs_renderer_hw));
		s->dev = (gs_device*)hwh_alloc(sizeof(gs_device));
		s->dev->m_ops = &s_ops;
		for (i = 0; i < HWH_NTEX; i++)
			s->tex[i] = (gs_texture*)hwh_alloc(sizeof(gs_texture));
		s->pal = (gs_tc_target*)hwh_alloc(sizeof(gs_tc_target));
		s->pal->m_texture = (GS_TC_TEX*)s->tex[2];
	}

	for (seed = 1; seed <= n; seed++)
	{
		const u32 op = rnd_n(8);
		gs_device_features feat;
		gs_int2 sizes[3];
		u8 formats[3];
		int urect[4];
		float rt_scale, tex_scale;
		int rt_kind, tex_kind;
		bool force_copy, hard, state_loading, mipmap, feedback;
		u32 edits;
		EmuGSOptions old;
		gs_point pal_size;
		struct
		{
			u32 ret;
			gs_hw_draw_config conf;
			union gs_vertex v[4];
			u16 idx[6];
			hwh_drawn drawn;
			gs_point off;
			float scale, sample;
			float tcx, tcy;
			bool tco, after_load, mip, fbok;
			u64 rr5;
			u32 calls;
		} out[2];

		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);

		/* the device, the textures, the settings */
		memset(&feat, 0, sizeof(feat));
		feat.texture_barrier = rnd_n(2);
		feat.framebuffer_fetch = rnd_n(2);
		feat.test_and_sample_depth = rnd_n(2);
		for (i = 0; i < 3; i++)
		{
			sizes[i].x = 1 + (int)rnd_n(2048);
			sizes[i].y = 1 + (int)rnd_n(2048);
			formats[i] = (u8)rnd_n(8);
		}
		urect[0] = (int)rnd_n(2048) - 64;
		urect[1] = (int)rnd_n(2048) - 64;
		urect[2] = urect[0] + (int)rnd_n(2048);
		urect[3] = urect[1] + (int)rnd_n(2048);
		rt_scale = rnd_n(2) ? 1.0f : rnd_f(0.5f, 8.0f);
		tex_scale = rnd_n(2) ? 1.0f : rnd_f(0.5f, 8.0f);
		rt_kind = (int)rnd_n(3);  /* rt and ds, rt only, ds only */
		tex_kind = (int)rnd_n(4); /* none, its own, the rt, the ds */
		force_copy = rnd_n(3) == 0;
		edits = rnd();
		hard = rnd_n(2) != 0;
		state_loading = rnd_n(2) != 0;
		GSSnapshotLoad = rnd_n(2) != 0;
		GSSnapshotKey = ((u64)rnd() << 32) | rnd();
		s_restored = rnd_n(2) != 0;
		s_pal_found = rnd_n(3) != 0;
		s_pal_off[0] = (int)rnd_n(64);
		s_pal_off[1] = (int)rnd_n(64);
		s_pal_scale = rnd_f(1.0f, 4.0f);
		s_pal_sample = rnd_f(0.0f, 1.0f);
		s_copy_made = rnd_n(4) != 0;
		pal_size.x = (int)rnd_n(256);
		pal_size.y = (int)rnd_n(256);
		GSConfig.UserHacks_TCOffsetX = (int)rnd_n(4000) - 1000;
		GSConfig.UserHacks_TCOffsetY = rnd_n(2) ? 0 : (int)rnd_n(4000) - 1000;
		GSConfig.HWMipmapMode = (int)rnd_n(4);
		GSConfig.AccurateBlendingUnit = (int)rnd_n(5);
		GSConfig.UserHacks_HalfPixelOffset = (int)rnd_n(6);
		memset(&old, 0, sizeof(old));
		old.UpscaleMultiplier = rnd_n(2) ? 2.0f : 1.0f;
		mipmap = rnd_n(2) != 0;
		feedback = rnd_n(2) != 0;
		memset(&conf0, 0, sizeof(conf0));
		for (i = 0; i < sizeof(conf0); i += 3)
			((u8*)&conf0)[i] = (u8)rnd();
		conf0.rt = conf0.ds = conf0.tex = conf0.pal = NULL;
		conf0.verts = NULL;
		conf0.indices = NULL;
		conf0.drawlist = NULL;

		for (k = 0; k < 2; k++)
		{
			hwh_side* const s = &s_side[k];
			gs_renderer_hw* const r = s->r;
			gs_texture* const rt = rt_kind == 2 ? NULL : s->tex[0];
			gs_texture* const ds = rt_kind == 1 ? NULL : s->tex[1];
			gs_texture* const tex = tex_kind == 0 ? NULL : tex_kind == 1 ? s->tex[2] : tex_kind == 2 ? s->tex[0] : s->tex[1];
			s->dev->m_features = feat;
			g_gs_device_c = (op == 4 && ((edits >> 30) & 1)) ? NULL : s->dev; /* (settings before a device) */
			for (i = 0; i < 3; i++)
			{
				s->tex[i]->m_size = sizes[i];
				s->tex[i]->m_format = formats[i];
			}
			memcpy(&r->hw.m_conf, &conf0, sizeof(conf0));
			r->hw.m_rr5_native_depth_draw = 5;
			r->hw.m_display_after_load = true;
			r->hw.m_userhacks_tcoffset = false;
			r->hw.m_userhacks_tcoffset_x = r->hw.m_userhacks_tcoffset_y = 3.0f;
			r->gs.m_state_loading = state_loading;
			r->gs.m_mipmap = mipmap;
			r->gs.m_pixel_feedback_ok = feedback;
			memset(&s_drawn[k], 0, sizeof(s_drawn[k]));

			s_cur = k;
			s_calls = 0;
			memset(&out[k], 0, sizeof(out[k]));
			switch (op)
			{
				case 0:
				case 1:
				case 2:
				{
					/* begun; changed as a fix changes it; drawn */
					gs_hw_draw_config* const c = k == 0 ? gs_renderer_hw_begin_hle_draw(r, (GS_TC_TEX*)rt, (GS_TC_TEX*)ds, rt_scale, (GS_TC_TEX*)tex, tex_scale, urect)
						: ref_begin_hle_draw(r, (GS_TC_TEX*)rt, (GS_TC_TEX*)ds, rt_scale, (GS_TC_TEX*)tex, tex_scale, urect);
					out[k].ret = c == &r->hw.m_conf;
					if (op > 0)
					{
						c->blend.enable = edits & 1;
						c->blend.src_factor = (edits >> 1) & 15;
						c->blend.dst_factor = (edits >> 5) & 15;
						c->depth.zwe = (edits >> 9) & 1;
						c->drawarea.x = (int)((edits >> 10) & 63) - 8;
						c->drawarea.z = c->drawarea.x + (int)((edits >> 16) & 4095);
						c->drawarea.y = (int)((edits >> 28) & 7) - 2;
						c->drawarea.w = c->drawarea.y + (int)(((edits >> 4) ^ (edits >> 20)) & 4095);
						if (k == 0)
							gs_renderer_hw_end_hle_draw(r, force_copy);
						else
							ref_end_hle_draw(r, force_copy);
					}
					break;
				}
				case 3:
					if (k == 0)
						gs_hw_reset(r, hard);
					else
						ref_reset(r, hard);
					break;
				case 4:
					if (k == 0)
						gs_hw_update_settings(r, &old);
					else
						ref_update_settings(r, &old);
					break;
				case 5:
					out[k].off.x = out[k].off.y = -3;
					out[k].ret = hwh_tex_id(k == 0
							? gs_hw_lookup_palette_source(r, 0x1000 + (edits & 0xff), PSMCT32, 1, &out[k].off, &out[k].scale, &out[k].sample, &pal_size)
							: ref_lookup_palette_source(r, 0x1000 + (edits & 0xff), PSMCT32, 1, &out[k].off, &out[k].scale, &out[k].sample, &pal_size));
					break;
				case 6:
					if (k == 0)
						gs_hw_purge_texture_cache(r, edits & 1, (edits >> 1) & 1, (edits >> 2) & 1);
					else
						ref_purge_texture_cache(r, edits & 1, (edits >> 1) & 1, (edits >> 2) & 1);
					break;
				default:
					if (edits & 1)
					{
						if (k == 0)
							gs_hw_destroy(r);
						else
							ref_destroy(r);
					}
					else if (k == 0)
						gs_hw_readback_texture_cache(r);
					else
						ref_readback_texture_cache(r);
					break;
			}
			hwh_conf_of(&out[k].conf, &r->hw.m_conf);
			if (r->hw.m_conf.verts)
				memcpy(out[k].v, r->hw.m_conf.verts, sizeof(out[k].v));
			if (r->hw.m_conf.indices)
				memcpy(out[k].idx, r->hw.m_conf.indices, sizeof(out[k].idx));
			out[k].drawn = s_drawn[k];
			if (s_drawn[k].drawn)
				hwh_conf_of(&out[k].drawn.conf, &s_drawn[k].conf);
			out[k].tcx = r->hw.m_userhacks_tcoffset_x;
			out[k].tcy = r->hw.m_userhacks_tcoffset_y;
			out[k].tco = r->hw.m_userhacks_tcoffset;
			out[k].after_load = r->hw.m_display_after_load;
			out[k].rr5 = r->hw.m_rr5_native_depth_draw;
			out[k].mip = r->gs.m_mipmap;
			out[k].fbok = r->gs.m_pixel_feedback_ok;
			out[k].calls = s_calls;
		}
		calls++;
		begun += op <= 2;
		drawn += out[0].drawn.drawn;
		copied += out[0].drawn.drawn && (out[0].drawn.conf.tex == (gs_texture*)(size_t)4);
		fb += out[0].drawn.drawn && out[0].drawn.conf.ps.tex_is_fb;
		loads += op == 3 && state_loading;
		if ((out[0].ret != out[1].ret || memcmp(&out[0].conf, &out[1].conf, sizeof(out[0].conf)) != 0
				|| memcmp(out[0].v, out[1].v, sizeof(out[0].v)) != 0 || memcmp(out[0].idx, out[1].idx, sizeof(out[0].idx)) != 0
				|| memcmp(&out[0].drawn, &out[1].drawn, sizeof(out[0].drawn)) != 0 || out[0].off.x != out[1].off.x
				|| out[0].off.y != out[1].off.y || out[0].scale != out[1].scale || out[0].sample != out[1].sample
				|| out[0].tcx != out[1].tcx || out[0].tcy != out[1].tcy || out[0].tco != out[1].tco
				|| out[0].after_load != out[1].after_load || out[0].rr5 != out[1].rr5 || out[0].mip != out[1].mip
				|| out[0].fbok != out[1].fbok || out[0].calls != out[1].calls)
			&& fails++ < 12)
			printf("FAIL seed %u op %u\n", seed, op);
	}
	printf("%s: gshwhle, %u calls (%u HLE draws begun, %u drawn, %u through a copy, %u reading the target in place, %u state "
		   "loads), %u differ\n",
		fails ? "FAIL" : "PASS", calls, begun, drawn, copied, fb, loads, fails);
	return fails != 0;
}
