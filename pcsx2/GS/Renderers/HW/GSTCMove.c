/* See GSTCMove.h. C89. */
#include <stdlib.h>
#include <string.h>

#include "GSTCMove.h"
#include "GSTCTargets.h"
#include "GSTCTargetOps.h"
#include "GSTCRelayout.h"
#include "GSTCTranslate.h"
#include "GSTCTargetFind.h"
#include "../../gs_vector.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSLocalMemory.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"

/* (GSRendererHW's) */
#define MOVE_MAX_FRAMEBUFFER_HEIGHT 1280

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))

void gs_tc_move_state_reset(gs_tc_move_state* s)
{
	s->expected_src_bp = -1;
	s->remembered_src_bp = -1;
	s->expected_dst_bp = -1;
	s->remembered_dst_bp = -1;
}

static void rect_set(int r[4], int x, int y, int z, int w)
{
	r[0] = x;
	r[1] = y;
	r[2] = z;
	r[3] = w;
}

/* r clamped into b, edge by edge (GSVector4i::rintersect) */
static void rect_isect(int out[4], const int r[4], const int b[4])
{
	int i;
	for (i = 0; i < 4; i++)
	{
		const int lo = b[i & 1], hi = b[2 + (i & 1)];
		const int v = r[i] > lo ? r[i] : lo;
		out[i] = v < hi ? v : hi;
	}
}

static bool rect_eq(const int a[4], const int b[4])
{
	return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

/* a clamped into b is c (a.rintersect(b).eq(c)) */
static bool rect_isect_is(const int a[4], const int b[4], const int c[4])
{
	int i[4];
	rect_isect(i, a, b);
	return rect_eq(i, c);
}

static bool rect_empty(const int r[4])
{
	return !(r[0] < r[2] && r[1] < r[3]);
}

static bool page_aligned(u32 psm, const int r[4])
{
	return gs_lm_page_aligned_mask(psm, r) == 0xffff;
}

static gs_device* dev(void)
{
	return g_gs_device_c;
}

static void stretch(gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr, int shader)
{
	dev()->m_ops->stretch_rect(dev(), s, sr, d, dr, shader, false);
}

static void stretch_alpha(gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr)
{
	dev()->m_ops->stretch_rect_mask(dev(), s, sr, d, dr, false, false, false, true, GS_SHADER_CONVERT_COPY);
}

static void copy(gs_texture* s, gs_texture* d, int x, int y, int z, int w, u32 dx, u32 dy)
{
	gs_recti r;
	r.x = x;
	r.y = y;
	r.z = z;
	r.w = w;
	dev()->m_ops->copy_rect(dev(), s, d, &r, dx, dy);
}

static void rectf(gs_rectf* r, float x, float y, float z, float w)
{
	r->x = x;
	r->y = y;
	r->z = z;
	r->w = w;
}

/* r in texels of t, as the fractions of its size a stretch reads */
static void rectf_norm(gs_rectf* out, const gs_rectf* r, const gs_texture* t)
{
	const float w = (float)t->m_size.x, h = (float)t->m_size.y;
	rectf(out, r->x / w, r->y / h, r->z / w, r->w / h);
}

static void state_clear(gs_tc_move_state* s)
{
	gs_tc_move_state_reset(s);
}

bool gs_tc_move(const gs_tc_move_env* e, u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM,
	int dx, int dy, int w, int h)
{
	const gs_psm_attr* spsm_s;
	const gs_psm_attr* dpsm_s;
	gs_tc_move_state* const st = e->state;
	bool alpha_only;
	gs_tc_target* src;
	gs_tc_target* dst;
	gs_texture* stex;
	gs_texture* dtex;
	float scale;
	int scaled_sx, scaled_sy, scaled_dx, scaled_dy, scaled_w, scaled_h;
	int srect[4], drect[4], tmp[4];
	bool cover_whole_target;
	u32 chans;

	if (SBP == DBP && SPSM == DPSM && !gs_psm[SPSM].depth && gs_tc_shuffle_move(e, SBP, SBW, SPSM, sx, sy, dx, dy, w, h))
		return true;

	if (SPSM == DPSM && SBW == 1 && SBW == DBW && gs_tc_page_move(e, SBP, DBP, SBW, SPSM, sx, sy, dx, dy, w, h))
		return true;

	alpha_only = SPSM == PSMT8H && SPSM == DPSM;

	/* Channel swaps and palette formats are not done on the GPU. */
	spsm_s = &gs_psm[SPSM];
	dpsm_s = &gs_psm[DPSM];
	if (SPSM != DPSM || ((spsm_s->pal + dpsm_s->pal) != 0 && !alpha_only))
		return false;

	/* D3D copies no part of a depth texture. */
	if (e->no_partial_copy && (spsm_s->depth || dpsm_s->depth))
		return false;

	if (st->expected_src_bp == (int)SBP && st->expected_dst_bp == (int)DBP)
	{
		/* The next strip of a run: where it is from the first's targets. */
		int moved[4], off[4];
		rect_set(moved, sx, sy, sx + w, sy + h);
		gs_tc_translate_rect_by_page(off, (u32)st->remembered_src_bp, (u32)st->remembered_src_bp + 1, SBW, SPSM, SBP,
			SPSM, SBW, moved, false);
		off[0] -= sx;
		off[1] -= sy;
		sx += off[0];
		sy += off[1];
		dx += off[0];
		dy += off[1];

		SBP = (u32)st->remembered_src_bp;
		DBP = (u32)st->remembered_dst_bp;
		state_clear(st);
	}
	src = gs_tc_get_exact_target(e->lists[spsm_s->depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET], SBP, SBW, SBP);
	dst = gs_tc_get_exact_target(e->lists[dpsm_s->depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET], DBP, DBW, DBP);

	if (alpha_only && (!dst || gs_psm[dst->m_TEX0.PSM].bpp != 32))
		return false;

	/* A larger texture made of chunks moved together: a move to the start
	 * of a buffer, or one the height cache knows, makes its target
	 * (Xenosaga I's cutscene transitions, Gradius V). */
	if (src && !dst && ((dx == 0 && dy == 0 && (((u32)w + 63) / 64) <= DBW) || gs_tc_target_height_known(e->heights, DBP, DBW, DPSM, 10, true)))
	{
		GIFRegTEX0 TEX0;
		int size[2];
		memset(&TEX0, 0, sizeof(TEX0));
		TEX0.TBP0 = DBP;
		TEX0.TBW = DBW;
		TEX0.PSM = DPSM;
		gs_tc_target_size(e->heights, DBP, DBW, DPSM, (s32)((u32)(w + 63) & ~63u), h, true, size);
		dst = e->target_for(e->ctx, TEX0, size, src->m_scale, src->m_type, src);
		if (!dst)
			return false;
		rect_set(drect, dx, dy, dx + w, dy + h);
		gs_tc_target_update_validity(dst, drect, true);
		dst->m_half_pixel_shift = src->m_half_pixel_shift;
	}

	if (!src || !dst || src->m_scale != dst->m_scale)
		return false;

	scale = src->m_scale;
	scaled_sx = (int)((float)sx * scale);
	scaled_sy = (int)((float)sy * scale);
	scaled_dx = (int)((float)dx * scale);
	scaled_dy = (int)((float)dy * scale);
	scaled_w = (int)((float)w * scale);
	scaled_h = (int)((float)h * scale);
	stex = (gs_texture*)src->m_texture;

	/* Past the source's texture: it would expand it, wrongly. */
	if ((scaled_sx + scaled_w) > stex->m_size.x || (scaled_sy + scaled_h) > stex->m_size.y)
		return false;

	/* The writes over the source in, not what they replaced; all of the
	 * destination's, so that it can be read as a source. */
	rect_set(srect, sx, sy, sx + w, sy + h);
	e->update_if_dirty(e->ctx, src, srect);
	e->update(e->ctx, dst);

	/* The target expanded when its size was cautious. */
	dtex = (gs_texture*)dst->m_texture;
	if ((scaled_dx + scaled_w) <= dtex->m_size.x && scaled_dy + scaled_h > dtex->m_size.y)
	{
		int new_height = dy + h;
		int size[2];
		if (new_height > MOVE_MAX_FRAMEBUFFER_HEIGHT)
			return false;

		/* (by pages: few small resizes, Dark Cloud) */
		new_height = (int)(((u32)new_height + (u32)gs_psm[DPSM].bs.y - 1) & ~((u32)gs_psm[DPSM].bs.y - 1));

		/* The height cache keeps the new size, so the old texture is not
		 * made again and is not kept. */
		gs_tc_target_size(e->heights, DBP, DBW, DPSM, 0, new_height, true, size);

		/* Out of VRAM, maybe: to local memory, the height known next time. */
		if (!gs_tc_target_resize_texture_ex(dst, dst->m_unscaled_size.x, new_height, false))
			return false;
		/* (the source's too, when it is the destination) */
		stex = (gs_texture*)src->m_texture;
		dtex = (gs_texture*)dst->m_texture;
	}

	if ((scaled_dx + scaled_w) > dtex->m_size.x || (scaled_dy + scaled_h) > dtex->m_size.y)
		return false;

	rect_set(drect, dx, dy, dx + w, dy + h);
	if (dst->m_type == GS_TC_RENDER_TARGET)
	{
		int v[4];
		gs_v4i_storeu(v, dst->m_valid);
		cover_whole_target = rect_isect_is(drect, v, v);
	}
	else
		cover_whole_target = false;
	if (!cover_whole_target)
	{
		gs_tc_target_rt_alpha(src, false);
		gs_tc_target_rt_alpha(dst, false);
		/* (each on a texture of its own now) */
		stex = (gs_texture*)src->m_texture;
		dtex = (gs_texture*)dst->m_texture;
	}

	/* Overlapping copies, and D3D's within one texture, go through one of
	 * their own. */
	rect_isect(tmp, srect, drect);
	if (SBP == DBP && (!rect_empty(tmp) || e->no_partial_copy))
	{
		const bool depth = stex->m_type == GS_TEXTYPE_DEPTH_STENCIL;
		gs_texture* const t = depth ? gs_device_create_depth_stencil(dev(), stex->m_size.x, stex->m_size.y, stex->m_format, false)
		                            : gs_device_create_render_target(dev(), stex->m_size.x, stex->m_size.y, stex->m_format, false);
		if (!t)
			return false;

		if (t->m_type == GS_TEXTYPE_DEPTH_STENCIL || alpha_only)
		{
			gs_rectf sr, tr, dr;
			rectf(&sr, (float)scaled_sx, (float)scaled_sy, (float)(scaled_sx + scaled_w), (float)(scaled_sy + scaled_h));
			rectf_norm(&tr, &sr, t);
			rectf(&dr, (float)scaled_dx, (float)scaled_dy, (float)(scaled_dx + scaled_w), (float)(scaled_dy + scaled_h));
			if (t->m_type == GS_TEXTYPE_DEPTH_STENCIL)
			{
				stretch(stex, &tr, t, &sr, GS_SHADER_CONVERT_DEPTH_COPY);
				stretch(t, &tr, dtex, &dr, GS_SHADER_CONVERT_DEPTH_COPY);
			}
			else
			{
				stretch_alpha(stex, &tr, t, &sr);
				stretch_alpha(t, &tr, dtex, &dr);
			}
		}
		else
		{
			/* (a memcpy-like path for colour) */
			copy(stex, t, scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h, (u32)scaled_sx, (u32)scaled_sy);
			copy(t, dtex, scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h, (u32)scaled_dx, (u32)scaled_dy);
		}
		gs_device_recycle(dev(), t);
	}
	else if (alpha_only)
	{
		gs_rectf sr, nr, dr;
		rectf(&sr, (float)scaled_sx, (float)scaled_sy, (float)(scaled_sx + scaled_w), (float)(scaled_sy + scaled_h));
		rectf_norm(&nr, &sr, stex);
		rectf(&dr, (float)scaled_dx, (float)scaled_dy, (float)(scaled_dx + scaled_w), (float)(scaled_dy + scaled_h));
		stretch_alpha(stex, &nr, dtex, &dr);
	}
	else
		copy(stex, dtex, scaled_sx, scaled_sy, scaled_sx + scaled_w, scaled_sy + scaled_h, (u32)scaled_dx, (u32)scaled_dy);

	/* The source's channels add to the destination's, not replace them:
	 * what it copies may have been uploaded over (Cross Channel - To All
	 * People), and only the channels the format moves count. */
	chans = gs_util_channel_mask(DPSM);
	if (chans & 0x7)
		dst->m_valid_rgb |= src->m_valid_rgb;
	if (chans & 0x8)
	{
		if (DPSM != PSMT4HH)
			dst->m_valid_alpha_low |= src->m_valid_alpha_low;
		if (DPSM != PSMT4HL)
			dst->m_valid_alpha_high |= src->m_valid_alpha_high;
		dst->m_alpha_max = src->m_alpha_max;
		dst->m_alpha_min = src->m_alpha_min;
		dst->m_alpha_range |= src->m_alpha_range;
	}

	{
		const gs_psm_attr* const p = &gs_psm[src->m_TEX0.PSM];
		if (page_aligned(src->m_TEX0.PSM, srect) && (w == p->pgs.x || h == p->pgs.y))
		{
			/* A strip of pages: the next one of a run is expected. */
			if (w == p->pgs.x)
			{
				st->expected_src_bp = (int)gs_psm_start_block(src->m_base_block, src->m_TEX0.TBW, src->m_TEX0.PSM, sx + w, 0);
				st->expected_dst_bp = (int)gs_psm_start_block(dst->m_base_block, dst->m_TEX0.TBW, dst->m_TEX0.PSM, dx + w, 0);
			}
			else
			{
				st->expected_src_bp = (int)gs_psm_start_block(src->m_base_block, src->m_TEX0.TBW, src->m_TEX0.PSM, 0, sy + h);
				st->expected_dst_bp = (int)gs_psm_start_block(dst->m_base_block, dst->m_TEX0.TBW, dst->m_TEX0.PSM, 0, dy + h);
			}

			if ((u32)st->expected_src_bp < gs_tc_surface_unwrapped_end((const gs_tc_surface*)src) && (u32)st->expected_src_bp >= src->m_base_block)
			{
				st->remembered_src_bp = (int)src->m_base_block;
				st->remembered_dst_bp = (int)dst->m_base_block;
			}
			else /* (not in the source: none) */
				state_clear(st);
		}
	}
	gs_tc_target_update_validity(dst, drect, true);
	gs_tc_target_update_drawn(dst, drect, true);

	if (cover_whole_target)
		dst->m_rt_alpha_scale = src->m_rt_alpha_scale;

	/* Sources over the destination are stale now. */
	e->invalidate(e->ctx, DBP, DBW, DPSM, drect);
	return true;
}

/* The word target at tex0 (TBP0, TBW, PSM) in a list */
static gs_tc_target* word_target(gs_fast_list* l, const u32 tex0[3])
{
	u16 i;
	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		if (t->m_base_block == tex0[0] && t->m_TEX0.TBW == tex0[1] && t->m_TEX0.PSM == tex0[2] && gs_tc_move_word_target(t))
			return t;
	}
	return NULL;
}

/* A remap made for a source of the same scale as d, depth first for a
 * depth format */
static gs_tc_move_remap* remap_pair(const gs_tc_move_env* e, const u32 move[12], int first, gs_tc_target* d,
	gs_tc_target** src)
{
	int k;
	for (k = 0; k < 2; k++)
	{
		gs_fast_list* const l = e->lists[k ? (1 - first) : first];
		u16 i;
		for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
		{
			gs_tc_target* const t = TC_ITEM(l, i);
			gs_tc_move_remap* r;
			if (!gs_tc_move_word_target(t) || t->m_scale != d->m_scale)
				continue;
			r = gs_tc_move_remap_build(e->remaps, move, t, d);
			if (r)
			{
				*src = t;
				return r;
			}
		}
	}
	return NULL;
}

static int imax(int a, int b)
{
	return a > b ? a : b;
}

static u32 pair(int x, int y)
{
	return (u32)x | ((u32)y << 16);
}

bool gs_tc_move_in_targets(const gs_tc_move_env* e, u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW,
	u32 DPSM, int dx, int dy, int w, int h)
{
	const unsigned s_nibbles = gs_tc_move_nibbles(SPSM), d_nibbles = gs_tc_move_nibbles(DPSM);
	gs_tc_move_remaps* const m = e->remaps;
	gs_tc_move_remap* remap = NULL;
	gs_tc_target* src = NULL;
	gs_tc_target* dst = NULL;
	u32 move[12];
	size_t n;
	int scale, drect[4], srect[4], d_scaled[4], s_scaled[4];
	int old_h, src_h, remap_w, stage_w, stage_h;
	gs_texture* stage;
	gs_texture* dtex;
	gs_texture* stex;
	MoveTexelsConstants cb;

	if (w <= 0 || h <= 0 || sx < 0 || sy < 0 || dx < 0 || dy < 0 || !s_nibbles || !d_nibbles || d_nibbles > s_nibbles)
		return false;

	move[0] = SBP;
	move[1] = SBW;
	move[2] = SPSM;
	move[3] = (u32)sx;
	move[4] = (u32)sy;
	move[5] = DBP;
	move[6] = DBW;
	move[7] = DPSM;
	move[8] = (u32)dx;
	move[9] = (u32)dy;
	move[10] = (u32)w;
	move[11] = (u32)h;
	m->clock++;

	for (n = 0; n < m->count; n++)
	{
		gs_tc_move_remap* const r = &m->items[n];
		if (memcmp(r->move, move, sizeof(move)) != 0)
			continue;
		src = word_target(e->lists[r->src_type], r->src_tex0);
		dst = word_target(e->lists[GS_TC_RENDER_TARGET], r->dst_tex0);
		if (src && dst)
		{
			int sv[4], dv[4];
			gs_v4i_storeu(sv, src->m_valid);
			gs_v4i_storeu(dv, dst->m_valid);
			if (rect_isect_is(sv, r->src_rect, r->src_rect) && (!r->has_old || rect_isect_is(dv, r->dst_rect, r->dst_rect)) &&
				r->dst_rect[2] <= dst->m_unscaled_size.x && r->dst_rect[3] <= dst->m_unscaled_size.y)
			{
				remap = r;
				break;
			}
		}
		src = dst = NULL;
	}

	if (!remap)
	{
		/* The source a word target holding every element read, depth first
		 * for a depth format; the destination a colour one. */
		const int first = gs_psm[SPSM].depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
		gs_fast_list* const rts = e->lists[GS_TC_RENDER_TARGET];
		u16 i;
		for (i = gs_fast_list_first(rts); i && !remap; i = gs_fast_list_next(rts, i))
		{
			gs_tc_target* const d = TC_ITEM(rts, i);
			if (gs_tc_move_word_target(d) && d->m_TEX0.PSM == PSMCT32)
			{
				remap = remap_pair(e, move, first, d, &src);
				if (remap)
					dst = d;
			}
		}

		/* A move to the start of a buffer no target holds makes one, as
		 * gs_tc_move does for a copy between targets. */
		if (!remap && DPSM == PSMCT32 && dx == 0 && dy == 0 && (((u32)w + 63) / 64) <= DBW)
		{
			gs_tc_target* any_src = NULL;
			int type, r[4];
			rect_set(r, sx, sy, sx + w, sy + h);
			for (type = 0; type < 2 && !any_src; type++)
			{
				gs_fast_list* const l = e->lists[type];
				for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
				{
					gs_tc_target* const t = TC_ITEM(l, i);
					if (gs_tc_move_word_target(t) && gs_tc_surface_overlaps((const gs_tc_surface*)t, SBP, SBW, SPSM, r))
					{
						any_src = t;
						break;
					}
				}
			}
			if (any_src)
			{
				GIFRegTEX0 TEX0;
				int size[2];
				gs_tc_target* d;
				memset(&TEX0, 0, sizeof(TEX0));
				TEX0.TBP0 = DBP;
				TEX0.TBW = DBW;
				TEX0.PSM = DPSM;
				gs_tc_target_size(e->heights, DBP, DBW, DPSM, (s32)((u32)(w + 63) & ~63u), h, true, size);
				d = e->target_for(e->ctx, TEX0, size, any_src->m_scale, GS_TC_RENDER_TARGET, NULL);
				if (d && gs_tc_move_word_target(d) && d->m_TEX0.PSM == PSMCT32)
				{
					remap = remap_pair(e, move, first, d, &src);
					if (remap)
						dst = d;
				}
			}
		}
		if (!remap)
			return false;
	}
	remap->last_use = m->clock;

	scale = (int)dst->m_scale;
	memcpy(drect, remap->dst_rect, sizeof(drect));
	memcpy(srect, remap->src_rect, sizeof(srect));
	rect_set(d_scaled, drect[0] * scale, drect[1] * scale, drect[2] * scale, drect[3] * scale);
	rect_set(s_scaled, srect[0] * scale, srect[1] * scale, srect[2] * scale, srect[3] * scale);
	old_h = remap->has_old ? (drect[3] - drect[1]) * scale : 0;
	src_h = (srect[3] - srect[1]) * scale;
	remap_w = (drect[2] - drect[0]) * (int)remap->entries;
	stage_w = imax(imax((drect[2] - drect[0]) * scale, (srect[2] - srect[0]) * scale), remap_w);
	stage_h = old_h + src_h + (drect[3] - drect[1]);
	if (stage_w > 16384 || stage_h > 16384)
		return false;

	/* What the EE left in local memory goes in first, and alpha is read
	 * as it is stored. */
	e->update_if_dirty(e->ctx, src, srect);
	e->update(e->ctx, dst);
	if (src->m_type == GS_TC_RENDER_TARGET)
		gs_tc_target_rt_alpha(src, false);
	gs_tc_target_rt_alpha(dst, false);

	stage = gs_device_create_render_target(dev(), stage_w, stage_h, GS_TEX_COLOR, false);
	if (!stage)
		return false;
	dtex = (gs_texture*)dst->m_texture;
	stex = (gs_texture*)src->m_texture;
	if (remap->has_old)
		copy(dtex, stage, d_scaled[0], d_scaled[1], d_scaled[2], d_scaled[3], 0, 0);
	if (src->m_type == GS_TC_DEPTH_STENCIL)
	{
		gs_rectf s, sr, dr;
		rectf(&s, (float)s_scaled[0], (float)s_scaled[1], (float)s_scaled[2], (float)s_scaled[3]);
		rectf_norm(&sr, &s, stex);
		rectf(&dr, 0.0f, (float)old_h, (float)(s_scaled[2] - s_scaled[0]), (float)(old_h + src_h));
		stretch(stex, &sr, stage, &dr, GS_SHADER_CONVERT_FLOAT32_TO_RGBA8);
	}
	else
		copy(stex, stage, s_scaled[0], s_scaled[1], s_scaled[2], s_scaled[3], 0, (u32)old_h);
	copy((gs_texture*)remap->texture, stage, 0, 0, remap_w, drect[3] - drect[1], 0, (u32)(old_h + src_h));

	memset(&cb, 0, sizeof(cb));
	cb.dst_origin = pair(drect[0], drect[1]);
	cb.old_base = pair(0, 0);
	cb.src_base = pair(0, old_h);
	cb.remap_base = pair(0, old_h + src_h);
	cb.flags = (u32)scale | ((u32)remap->nibbles << 8) | ((u32)remap->entries << 16) | (remap->has_old ? (1u << 24) : 0u);
	if (!dev()->m_ops->move_texels)
	{
		gs_device_recycle(dev(), stage);
		return false;
	}
	{
		gs_rectf dr;
		rectf(&dr, (float)d_scaled[0], (float)d_scaled[1], (float)d_scaled[2], (float)d_scaled[3]);
		dev()->m_ops->move_texels(dev(), stage, dtex, &dr, &cb);
	}
	gs_device_recycle(dev(), stage);

	gs_tc_target_update_validity(dst, drect, true);
	gs_tc_target_update_drawn(dst, drect, true);
	dst->m_valid_rgb |= remap->writes_rgb;
	dst->m_valid_alpha_low |= remap->writes_alpha;
	dst->m_valid_alpha_high |= remap->writes_alpha;
	/* What a move puts in the alpha byte can be anything. */
	if (remap->writes_alpha)
	{
		dst->m_alpha_min = 0;
		dst->m_alpha_max = 255;
		dst->m_alpha_range = true;
	}

	/* Sources made from the destination's memory are stale now. */
	{
		int r[4];
		rect_set(r, dx, dy, dx + w, dy + h);
		e->invalidate(e->ctx, DBP, DBW, DPSM, r);
	}
	return true;
}

bool gs_tc_shuffle_move(const gs_tc_move_env* e, u32 BP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h)
{
	/* Final Fantasy XII copies red-green to blue-alpha with PSMCT16 moves
	 * 8 pixels apart over what it drew in PSMCT32, a block pointer for
	 * each: the move is found in the target, and drawn. */
	gs_fast_list* const rts = e->lists[GS_TC_RENDER_TARGET];
	gs_tc_target* tgt = NULL;
	int diff_x, bbox[4];
	bool read_ba, write_rg;
	u16 i;

	if (PSM != PSMCT16)
		return false;

	for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
	{
		gs_tc_target* const t = TC_ITEM(rts, i);
		if (t->m_TEX0.PSM == PSMCT32 && BP >= t->m_base_block && BP <= t->m_end_block)
		{
			int r[4];
			gs_tc_surface_offset so;
			rect_set(r, sx, sy, sx + w, sy + h);
			so = gs_tc_surface_offset_in_target(e->offsets, BP, BW, PSM, r, t);
			if (so.is_valid)
			{
				tgt = t;
				sx += so.b2a[0];
				sy += so.b2a[1];
				dx += so.b2a[0];
				dy += so.b2a[1];
				break;
			}
		}
	}
	if (!tgt)
		return false;

	/* 32 to 16 bits only: 8 pixels apart on the same rows. */
	diff_x = dx - sx;
	if (abs(diff_x) != 8 || sy != dy)
		return false;

	read_ba = diff_x < 0;
	write_rg = diff_x < 0;
	if (write_rg)
		rect_set(bbox, dx, dy, dx + w, dy + h);
	else
		rect_set(bbox, sx, sy, sx + w, sy + h);

	if (read_ba || !write_rg)
		gs_tc_target_rt_alpha(tgt, false);

	e->shuffle_draw(e->ctx, tgt, bbox, read_ba, write_rg);

	/* The new alpha came from green: anything. */
	if (!write_rg)
	{
		tgt->m_alpha_min = 0;
		tgt->m_alpha_max = 255;
		tgt->m_alpha_range = true;
	}
	return true;
}

bool gs_tc_page_move(const gs_tc_move_env* e, u32 SBP, u32 DBP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy,
	int w, int h)
{
	const gs_psm_attr* const p = &gs_psm[PSM];
	gs_tc_target* stgt = NULL;
	gs_tc_target* dtgt = NULL;
	u32 num_pages, src_page_offset, src_block_end, dst_page_offset, dst_block_end;
	int src[4], drc[4], type;

	rect_set(src, sx, sy, sx + w, sy + h);
	rect_set(drc, dx, dy, dx + w, dy + h);
	if (!page_aligned(PSM, src) || !page_aligned(PSM, drc))
		return false;

	num_pages = (u32)(h / p->pgs.y) * BW;
	src_page_offset = (u32)(sy / p->pgs.y) * BW + (u32)(sx / p->pgs.x);
	src_block_end = SBP + (((src_page_offset + num_pages) * GS_BLOCKS_PER_PAGE) - 1);
	dst_page_offset = (u32)(dy / p->pgs.y) * BW + (u32)(dx / p->pgs.x);
	dst_block_end = DBP + (((dst_page_offset + num_pages) * GS_BLOCKS_PER_PAGE) - 1);

	/* The targets, in the format, holding the whole range: past their end,
	 * local memory does it. */
	for (type = 0; type < 2 && !(stgt && dtgt); type++)
	{
		gs_fast_list* const l = e->lists[type];
		u16 i;
		for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
		{
			gs_tc_target* const t = TC_ITEM(l, i);
			u32 end;
			if (t->m_TEX0.PSM != PSM)
				continue;
			end = gs_tc_surface_unwrapped_end((const gs_tc_surface*)t);
			if (t->m_base_block <= SBP && src_block_end <= end)
				stgt = t;
			if (t->m_base_block <= DBP && dst_block_end <= end)
				dtgt = t;
			if (stgt && dtgt)
				break;
		}
	}
	if (!stgt || !dtgt)
		return false;

	/* Not to a target's pages off their boundaries. */
	if (((SBP - stgt->m_base_block) % GS_BLOCKS_PER_PAGE) != 0 || ((DBP - dtgt->m_base_block) % GS_BLOCKS_PER_PAGE) != 0)
		return false;

	/* (from the targets' own base pointers) */
	gs_tc_copy_pages(stgt, stgt->m_TEX0.TBW, ((SBP - stgt->m_base_block) / GS_BLOCKS_PER_PAGE) + src_page_offset,
		dtgt, dtgt->m_TEX0.TBW, ((DBP - dtgt->m_base_block) / GS_BLOCKS_PER_PAGE) + dst_page_offset, num_pages,
		GS_SHADER_CONVERT_COPY);
	return true;
}
