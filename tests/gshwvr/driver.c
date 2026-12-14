/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererHWVR.c against the C++ it replaces (reference.cpp): random
 * runs of frames, each a sequence of colour and depth draws to a few frame
 * and depth buffers, the pictures shown asked for their depth once a
 * vsync. Both sides make the same calls from the same state; after each,
 * the VR state (pairs, snapshot, frame buffers, ages, frame) and what
 * each answered must match, textures by which they are. The depth target
 * lookup and the device's snapshot answer both sides the same. */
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
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/Common/GSDeviceBase.h"

void ref_vr_color_drawn(gs_renderer_hw* r, u32 fbp);
u32 ref_vr_color_age(gs_renderer_hw* r, u32 fbp);
void ref_vr_depth_drawn(gs_renderer_hw* r, u32 fbp, u32 zbp, u32 zpsm);
bool ref_get_vr_depth(gs_renderer_hw* r, gs_texture* color, gs_texture** depth, bool* encoded, float* z_scale);

gs_lm_psm gs_lm_psm_table[64];
EmuGSOptions GSConfig;
static void RETRO_CALLCONV hwvr_log(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = hwvr_log;

#define TEX_BYTES 512
#define NTEX 6

static u64 s_rng;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }

/* Each side: the renderer, its device and textures, and depth targets */
typedef struct side
{
	gs_renderer_hw* r;
	gs_device dev;
	gs_texture* tex[NTEX]; /* 0-1 pictures, 2-4 depth buffers, 5 the snapshot */
	gs_tc_target ds[3];
} side;
static side s_side[2];
static int s_cur;

/* The texture cache: a depth target at zbp, or none, the case's answer */
static gs_tc s_tc;
gs_tc* g_tc = &s_tc;
static int s_ds_of[4]; /* by zbp & 3: which target, -1 none */
static u32 s_calls;
static void hwvr_hash(u32 v)
{
	s_calls = (s_calls ^ v) * 16777619u;
}
gs_tc_target* gs_tc_find_depth_target(gs_fast_list* dss, u32 BP)
{
	const int k = s_ds_of[BP & 3];
	hwvr_hash(3u);
	hwvr_hash(dss == s_tc.lists[1] ? 5u : 7u);
	hwvr_hash(BP);
	return k < 0 ? NULL : &s_side[s_cur].ds[k];
}
/* The device's snapshot of a depth buffer: taken, or not */
static int s_snap_ok;
gs_device* g_gs_device_c;
static u32 hwvr_tex_id(const void* t)
{
	int k, i;
	for (k = 0; k < 2; k++)
		for (i = 0; i < NTEX; i++)
			if (t == (const void*)s_side[k].tex[i])
				return 1u + (u32)i;
	return t ? 0xffffffffu : 0;
}
bool gs_device_vr_snapshot_depth(gs_device* dev, gs_texture* depth)
{
	hwvr_hash(11u);
	hwvr_hash(dev == g_gs_device_c ? 13u : 17u);
	hwvr_hash(hwvr_tex_id(depth));
	if (!(s_snap_ok & 1))
		return false;
	dev->m_vr_snapshot = s_side[s_cur].tex[5];
	return true;
}

static const u32 s_zpsms[] = { PSMZ32, PSMZ24, PSMZ16, PSMZ16S };

static void side_init(side* s)
{
	int i;
	s->r = (gs_renderer_hw*)memalign_alloc(64, sizeof(gs_renderer_hw));
	memset((void*)s->r, 0, sizeof(gs_renderer_hw));
	memset(&s->dev, 0, sizeof(s->dev));
	for (i = 0; i < NTEX; i++)
	{
		s->tex[i] = (gs_texture*)memalign_alloc(64, TEX_BYTES);
		memset(s->tex[i], 0, TEX_BYTES);
	}
	memset(s->ds, 0, sizeof(s->ds));
	for (i = 0; i < 3; i++)
		s->ds[i].m_texture = (GS_TC_TEX*)s->tex[2 + i];
}
static void side_free(side* s)
{
	int i;
	for (i = 0; i < NTEX; i++)
		memalign_free(s->tex[i]);
	memalign_free(s->r);
}

/* The VR state of a side, textures by which they are */
typedef struct hwvr_state
{
	gs_hw_vr_pair pairs[GS_HW_VR_DEPTH_PAIRS];
	gs_hw_vr_pair snapshot;
	gs_hw_vr_frame_buffer fbs[GS_HW_VR_FRAME_BUFFERS];
	float snapshot_scale;
	u32 age, frame, dev_snapshot, ds_state[3];
} hwvr_state;
static void hwvr_state_of(const side* s, hwvr_state* o)
{
	int i;
	memset(o, 0, sizeof(*o));
	memcpy(o->pairs, s->r->hw.m_vr_pairs, sizeof(o->pairs));
	o->snapshot = s->r->hw.m_vr_snapshot;
	memcpy(o->fbs, s->r->hw.m_vr_frame_buffers, sizeof(o->fbs));
	o->snapshot_scale = s->r->hw.m_vr_snapshot_scale;
	o->age            = s->r->hw.m_vr_age;
	o->frame          = s->r->hw.m_vr_frame;
	o->dev_snapshot   = hwvr_tex_id(s->dev.m_vr_snapshot);
	for (i = 0; i < 3; i++)
		o->ds_state[i] = s->tex[2 + i]->m_state;
}
/* (pairs compared field by field: the struct has padding) */
static int hwvr_pair_same(const gs_hw_vr_pair* a, const gs_hw_vr_pair* b)
{
	return a->fbp == b->fbp && a->zbp == b->zbp && a->zpsm == b->zpsm && a->age == b->age && a->frame == b->frame
		&& a->valid == b->valid;
}
static int hwvr_state_same(const hwvr_state* a, const hwvr_state* b)
{
	int i;
	for (i = 0; i < GS_HW_VR_DEPTH_PAIRS; i++)
		if (!hwvr_pair_same(&a->pairs[i], &b->pairs[i]))
			return 0;
	if (!hwvr_pair_same(&a->snapshot, &b->snapshot))
		return 0;
	return memcmp(a->fbs, b->fbs, sizeof(a->fbs)) == 0 && a->snapshot_scale == b->snapshot_scale && a->age == b->age
		&& a->frame == b->frame && a->dev_snapshot == b->dev_snapshot && memcmp(a->ds_state, b->ds_state, sizeof(a->ds_state)) == 0;
}

int main(int argc, char** argv)
{
	const u32 n = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 20000;
	u32 seed, step, i, fails = 0, calls = 0, live = 0, snap = 0;

	gs_psm_init();
	for (i = 0; i < 64; i++)
		memcpy(&gs_lm_psm_table[i].attr, &gs_psm[i], sizeof(gs_psm[i]));
	s_tc.lists[1] = &s_tc.dst[1];
	side_init(&s_side[0]);
	side_init(&s_side[1]);

	for (seed = 1; seed <= n; seed++)
	{
		int k;
		s_rng = 0x9e3779b97f4a7c15ull ^ ((u64)seed * 0x2545F4914F6CDD1Dull);
		/* a fresh renderer, both sides; frame and depth buffers of a few */
		for (k = 0; k < 2; k++)
		{
			memset((void*)&s_side[k].r->hw, 0, sizeof(s_side[k].r->hw));
			s_side[k].dev.m_vr_snapshot = NULL;
		}
		for (step = 0; step < 60; step++)
		{
			const u32 op   = rnd_n(8);
			const u32 fbp  = 0x100u * rnd_n(4);
			const u32 zbp  = rnd_n(5) ? 0x2000u + rnd_n(4) : 0; /* (0: where an unused pair is) */
			const u32 zpsm = s_zpsms[rnd_n(4)];
			const int pic  = (int)rnd_n(3); /* a picture shown, or another texture */
			const int other_tex = (int)rnd_n(2); /* (which other: a depth buffer, or none) */
			gs_texture* depth[2];
			bool enc[2], ok[2];
			float zs[2];
			u32 ca, cb, age[2];
			hwvr_state sa, sb;

			for (i = 0; i < 4; i++)
				s_ds_of[i] = (rnd_n(4) == 0) ? -1 : (int)rnd_n(3);
			s_snap_ok = (int)rnd();
			/* what was shown, and the depth targets' scale and state */
			{
				const float scale = (rnd() & 1) ? 1.0f : 2.0f;
				const u32 bp = 0x100u * rnd_n(4);
				const int which = (int)rnd_n(2);
				const u32 st = rnd_n(3);
				u32 ds_st[3];
				float ds_scale[3];
				bool set_output, both_eyes, drop_snap;
				for (i = 0; i < 3; i++)
				{
					ds_st[i]    = rnd_n(3);
					ds_scale[i] = (rnd() & 1) ? 1.0f : 2.0f;
				}
				set_output = (rnd() & 3) == 0;
				both_eyes  = rnd_n(8) == 0; /* both eyes one picture */
				drop_snap  = rnd_n(16) == 0; /* the device let its snapshot go */
				for (k = 0; k < 2; k++)
				{
					gs_hw_state* h = &s_side[k].r->hw;
					if (set_output)
					{
						h->m_vr_output_tex[which]   = (GS_TC_TEX*)s_side[k].tex[both_eyes ? 0 : which];
						h->m_vr_output_bp[which]    = bp;
						h->m_vr_output_scale[which] = scale;
					}
					if (drop_snap)
						s_side[k].dev.m_vr_snapshot = NULL;
					for (i = 0; i < 3; i++)
					{
						s_side[k].ds[i].m_scale     = ds_scale[i];
						s_side[k].tex[2 + i]->m_state = (u8)ds_st[i];
					}
					s_side[k].tex[5]->m_state = (u8)st;
				}
			}

			ca = cb = 0;
			ok[0] = ok[1] = false;
			depth[0] = depth[1] = NULL;
			enc[0] = enc[1] = false;
			zs[0] = zs[1] = 0.0f;
			age[0] = age[1] = 0;
			for (k = 0; k < 2; k++)
			{
				gs_renderer_hw* r = s_side[k].r;
				s_cur = k;
				g_gs_device_c = &s_side[k].dev;
				s_calls = 0;
				switch (op)
				{
					case 0: case 1: case 2:
						if (k == 0)
							gs_hw_vr_depth_drawn(r, fbp, zbp, zpsm);
						else
							ref_vr_depth_drawn(r, fbp, zbp, zpsm);
						break;
					case 3: case 4:
						if (k == 0)
							gs_hw_vr_color_drawn(r, fbp);
						else
							ref_vr_color_drawn(r, fbp);
						break;
					case 5:
						age[k] = k == 0 ? gs_hw_vr_color_age(r, fbp) : ref_vr_color_age(r, fbp);
						break;
					default:
					{
						gs_texture* color = pic < 2 ? s_side[k].tex[pic] : (other_tex ? s_side[k].tex[2] : NULL);
						ok[k] = k == 0 ? gs_hw_get_vr_depth(r, color, &depth[k], &enc[k], &zs[k])
							: ref_get_vr_depth(r, color, &depth[k], &enc[k], &zs[k]);
						break;
					}
				}
				if (k == 0)
					ca = s_calls;
				else
					cb = s_calls;
			}
			calls++;
			live += ok[0] && !enc[0];
			snap += ok[0] && enc[0];
			hwvr_state_of(&s_side[0], &sa);
			hwvr_state_of(&s_side[1], &sb);
			if ((!hwvr_state_same(&sa, &sb) || ca != cb || age[0] != age[1] || ok[0] != ok[1]
				|| hwvr_tex_id(depth[0]) != hwvr_tex_id(depth[1]) || enc[0] != enc[1] || zs[0] != zs[1]) && fails++ < 12)
				printf("FAIL seed %u step %u op %u\n", seed, step, op);
		}
	}
	side_free(&s_side[0]);
	side_free(&s_side[1]);
	printf("%s: gshwvr, %u calls (%u live depths, %u snapshots handed out), %u differ\n", fails ? "FAIL" : "PASS", calls, live,
		snap, fails);
	return fails != 0;
}
