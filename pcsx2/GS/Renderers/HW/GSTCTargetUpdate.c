/* See GSTCTargetUpdate.h. C89. */
#include "GSTCTargetUpdate.h"
#include "GSTCTargetOps.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSHWDrawConfig.h"
#include "../Common/GSScratch.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSAlphaRange.h"
#include "../../GSPsm.h"
#include "../../gs_vector.h"

static struct gs_scratch s_rects;

void gs_tc_target_update_init(void)
{
	gs_scratch_get(&s_rects, sizeof(gs_multi_stretch_rect) * GS_DIRTY_MAX);
}

void gs_tc_target_update_free(void)
{
	gs_scratch_free(&s_rects);
}

static void tc_get(int out[4], gs_vec4i v) { gs_v4i_storeu(out, v); }
static bool tc_rempty(const int r[4]) { return !(r[0] < r[2] && r[1] < r[3]); }
static int tc_min(int a, int b) { return a < b ? a : b; }
static int tc_max(int a, int b) { return a > b ? a : b; }

/* A dirty rect in the target's format, within clamp; aligned to its
 * blocks or not */
static void tc_dirty_at(int out[4], const gs_tc_target* t, size_t i, gs_vec4i clamp, int align)
{
	tc_get(out, gs_dirty_rect_clamped(&t->m_dirty.items[i], t->m_TEX0.PSM, clamp, align));
}

/* GSDevice::DrawMultiStretchRects: the batch at once when the device can,
 * one by one otherwise (masked by the first rect's mask through the plain
 * copy, as that does) */
static void tc_draw(const gs_multi_stretch_rect* rects, u32 n, gs_texture* dst, int shader)
{
	gs_device* const d = g_gs_device_c;
	u32 i;
	if (d->m_ops->draw_multi_stretch_rects)
	{
		d->m_ops->draw_multi_stretch_rects(d, rects, n, dst, shader);
		return;
	}
	for (i = 0; i < n; i++)
	{
		if (rects[0].wmask.wrgba != 0xf)
			d->m_ops->stretch_rect_mask(d, rects[i].src, &rects[i].src_rect, dst, &rects[i].dst_rect, rects[0].wmask.wr,
				rects[0].wmask.wg, rects[0].wmask.wb, rects[0].wmask.wa, GS_SHADER_CONVERT_COPY);
		else
			d->m_ops->stretch_rect(d, rects[i].src, &rects[i].src_rect, dst, &rects[i].dst_rect, shader, rects[i].linear);
	}
}

static void tc_alpha_of(GSAlphaMinMax* acc, GSAlphaMinMax a)
{
	acc->min = (u8)tc_min(acc->min, a.min);
	acc->max = (u8)tc_max(acc->max, a.max);
}

static int tc_pitch(int w) { return (int)(((u32)w * 4u + 31u) & ~31u); }

void gs_tc_target_update_dirty(gs_tc_target* t, bool cannot_scale, const gs_tc_update_env* env)
{
	const gs_psm_attr* const psm = &gs_psm[t->m_TEX0.PSM];
	const u32 bpp = psm->bpp;
	const bool upscaled = t->m_scale != 1.0f;
	const bool alpha_fmt = (t->m_TEX0.PSM & 0xf) != PSMCT24 && bpp >= 16;
	gs_multi_stretch_rect* drects;
	gs_texture* tex;
	gs_texture_map m;
	gs_offset off;
	GIFRegTEXA TEXA;
	GSAlphaMinMax alpha;
	gs_vec4i total;
	int tr[4], w, h;
	u64 dirty_bytes = 0;
	u32 ndrects = 0;
	bool per_rect, mapped, transferring_alpha = false;
	size_t i;

	t->m_age = 0;
	if (t->m_dirty.count == 0)
		return;
	/* no handling: what a direct write most likely does, clear it */
	if (t->m_type == GS_TC_DEPTH_STENCIL && env->no_depth)
	{
		t->m_dirty.count = 0;
		return;
	}
	total = gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, t->m_TEX0.PSM, t->m_unscaled_size.x,
		t->m_unscaled_size.y);
	tc_get(tr, total);
	if (tc_rempty(tr))
	{
		t->m_dirty.count = 0;
		return;
	}

	/* The dirty area loads from local memory: parked targets' pixels
	 * there go to it first. */
	gs_tc_flush_parked(t->m_base_block, gs_tc_surface_unwrapped_end((const gs_tc_surface*)t));

	w = tr[2] - tr[0];
	h = tr[3] - tr[1];
	/* (one each, drawn at once when all are read: a target has at most
	 * GS_DIRTY_MAX) */
	drects = (gs_multi_stretch_rect*)gs_scratch_at(&s_rects, sizeof(gs_multi_stretch_rect) * GS_DIRTY_MAX);
	if (!drects)
		return;
	/* (pixels not read stay undefined, where nothing is drawn from) */
	tex = gs_device_create_texture(g_gs_device_c, w, h, 1, GS_TEX_COLOR, false);
	if (!tex)
		return;

	/* Rects apart from one another go up one by one when that is fewer
	 * bytes than the rect around them all. */
	for (i = 0; i < t->m_dirty.count; i++)
	{
		int r[4];
		tc_dirty_at(r, t, i, total, 0);
		if (tc_rempty(r))
			continue;
		tc_dirty_at(r, t, i, total, 1);
		dirty_bytes += (u64)(r[2] - r[0]) * (u64)(r[3] - r[1]);
	}
	per_rect = env->partial && dirty_bytes < (u64)w * (u64)h;
	mapped = !per_rect && tex->m_ops->map(tex, &m, NULL, 0) != 0;

	TEXA.U64 = 0;
	TEXA.TA1 = 0x80;
	off = gs_offset_make(&psm->info, t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM);
	alpha.min = 255;
	alpha.max = 0;

	for (i = 0; i < t->m_dirty.count; i++)
	{
		/* What is written to the target is not block aligned: a write in
		 * the target's format needs none, and a move done on the GPU
		 * leaves local memory stale around it (Onimusha 2). The read
		 * is, as the read works in blocks. */
		const bool rect_alpha = t->m_dirty.items[i].rgba.c.a != 0;
		int ur[4], rr[4], lr[4];
		gs_texture_rect lrect;
		gs_texture_map rm;
		bool rect_mapped;

		tc_dirty_at(ur, t, i, total, 0);
		if (tc_rempty(ur))
			continue;
		transferring_alpha |= rect_alpha;
		tc_dirty_at(rr, t, i, total, 1);
		lr[0] = rr[0] - tr[0];
		lr[1] = rr[1] - tr[1];
		lr[2] = rr[2] - tr[0];
		lr[3] = rr[3] - tr[1];
		lrect.left = lr[0];
		lrect.top = lr[1];
		lrect.right = lr[2];
		lrect.bottom = lr[3];
		rect_mapped = per_rect && tex->m_ops->map(tex, &rm, &lrect, 0) != 0;
		if (rect_mapped || mapped)
		{
			if (alpha_fmt && rect_alpha)
			{
				/* The alpha range from local memory, so the rect is
				 * expanded once, into the mapped texture. */
				GSAlphaMinMax a;
				int al[4];
				tc_get(al, gs_v4i_ralign_outside(gs_v4i_set4(rr[0], rr[1], rr[2], rr[3]), &psm->bs));
				if (!(env->partial && al[0] == rr[0] && al[1] == rr[1] && al[2] == rr[2] && al[3] == rr[3]
						&& gs_lm_alpha_minmax(env->mem, &off, rr, t->m_TEX0.PSM, &TEXA, &a.min, &a.max)))
				{
					const int pitch = tc_pitch(rr[2] - rr[0]);
					gs_local_memory_read_texture(env->mem, &off, rr, env->scratch, pitch, &TEXA);
					a = gs_rgba8_alpha_minmax(env->scratch, (u32)(rr[2] - rr[0]), (u32)(rr[3] - rr[1]), (u32)pitch);
				}
				tc_alpha_of(&alpha, a);
			}
			if (rect_mapped)
			{
				gs_local_memory_read_texture(env->mem, &off, rr, rm.bits, rm.pitch, &TEXA);
				tex->m_ops->unmap(tex);
			}
			else
				gs_local_memory_read_texture(env->mem, &off, rr,
					m.bits + (u32)lr[1] * (u32)m.pitch + (u32)lr[0] * 4u, m.pitch, &TEXA);
		}
		else
		{
			const int pitch = tc_pitch(rr[2] - rr[0]);
			gs_local_memory_read_texture(env->mem, &off, rr, env->scratch, pitch, &TEXA);
			if (alpha_fmt && rect_alpha)
				tc_alpha_of(&alpha, gs_rgba8_alpha_minmax(env->scratch, (u32)(rr[2] - rr[0]), (u32)(rr[3] - rr[1]), (u32)pitch));
			tex->m_ops->update(tex, &lrect, env->scratch, pitch, 0);
		}
		ndrects++;
	}
	if (mapped)
		tex->m_ops->unmap(tex);

	if (ndrects > 0)
	{
		int shader;
		if (t->m_type == GS_TC_RENDER_TARGET && transferring_alpha && bpp >= 16)
		{
			int v[4];
			tc_get(v, t->m_valid);
			if (alpha.max > 128 || (t->m_TEX0.PSM & 0xf) == PSMCT24)
				gs_tc_target_rt_alpha(t, false);
			else if (!cannot_scale && tr[0] == v[0] && tr[1] == v[1] && tr[2] == v[2] && tr[3] == v[3])
				t->m_rt_alpha_scale = true;
		}
		if (t->m_type == GS_TC_RENDER_TARGET)
			shader = t->m_rt_alpha_scale ? GS_SHADER_CONVERT_RTA_CORRECTION : GS_SHADER_CONVERT_COPY;
		else if (psm->trbpp == 24)
			shader = upscaled ? GS_SHADER_CONVERT_RGBA8_TO_FLOAT24_BILN : GS_SHADER_CONVERT_RGBA8_TO_FLOAT24;
		else if (psm->trbpp == 16)
			shader = upscaled ? GS_SHADER_CONVERT_RGB5A1_TO_FLOAT16_BILN : GS_SHADER_CONVERT_RGB5A1_TO_FLOAT16;
		else
			shader = upscaled ? GS_SHADER_CONVERT_RGBA8_TO_FLOAT32_BILN : GS_SHADER_CONVERT_RGBA8_TO_FLOAT32;

		/* (all one texture: no sorting) */
		ndrects = 0;
		for (i = 0; i < t->m_dirty.count; i++)
		{
			gs_multi_stretch_rect* rc;
			int ur[4];
			tc_dirty_at(ur, t, i, total, 0);
			if (tc_rempty(ur))
				continue;
			rc = &drects[ndrects++];
			rc->src = tex;
			rc->src_rect.x = (float)(ur[0] - tr[0]) / (float)w;
			rc->src_rect.y = (float)(ur[1] - tr[1]) / (float)h;
			rc->src_rect.z = (float)(ur[2] - tr[0]) / (float)w;
			rc->src_rect.w = (float)(ur[3] - tr[1]) / (float)h;
			rc->dst_rect.x = (float)ur[0] * t->m_scale;
			rc->dst_rect.y = (float)ur[1] * t->m_scale;
			rc->dst_rect.z = (float)ur[2] * t->m_scale;
			rc->dst_rect.w = (float)ur[3] * t->m_scale;
			/* Local memory's pixel, a block of the scale's fragments: what
			 * the GS has, for a palette or anything read pixel for pixel. */
			rc->linear = false;
			rc->wmask.key = 0;
			rc->wmask.wrgba = t->m_type == GS_TC_RENDER_TARGET ? (u8)(t->m_dirty.items[i].rgba._u32 & 0xfu) : 0xfu;
		}
		if (ndrects)
			tc_draw(drects, ndrects, (gs_texture*)t->m_texture, shader);
	}

	if (transferring_alpha && bpp >= 16)
	{
		int v[4];
		tc_get(v, t->m_valid);
		if (t->m_dirty.count != 1 || !(tr[0] == v[0] && tr[1] == v[1] && tr[2] == v[2] && tr[3] == v[3]))
		{
			t->m_alpha_min = tc_min((int)alpha.min, t->m_alpha_min);
			t->m_alpha_max = tc_max((int)alpha.max, t->m_alpha_max);
		}
		else
		{
			t->m_alpha_min = alpha.min;
			t->m_alpha_max = alpha.max;
		}
		t->m_alpha_range |= alpha.min != alpha.max;
	}
	gs_device_recycle(g_gs_device_c, tex);
	t->m_dirty.count = 0;
}

void gs_tc_target_update_if_dirty_intersects(gs_tc_target* t, const int rc[4], const gs_tc_update_env* env)
{
	size_t i;
	t->m_age = 0;
	for (i = 0; i < t->m_dirty.count; i++)
	{
		int d[4];
		tc_get(d, gs_dirty_rect_get(&t->m_dirty.items[i], t->m_TEX0.PSM, 0));
		/* (rintersect clamps; empty either way) */
		if (!(tc_max(d[0], rc[0]) < tc_min(d[2], rc[2]) && tc_max(d[1], rc[1]) < tc_min(d[3], rc[3])))
			continue;
		/* (only the area outside the move needs it; all of it is simpler) */
		gs_tc_target_update_dirty(t, false, env);
		break;
	}
}
