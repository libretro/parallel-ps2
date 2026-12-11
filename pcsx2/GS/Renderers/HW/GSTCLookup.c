/* See GSTCLookup.h. C89. */
#include <math.h>
#include <string.h>

#include "GSTCLookup.h"
#include "GSTCDrop.h"
#include "GSTCRelayout.h"
#include "GSTCTargetOps.h"
#include "GSTCTargets.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSState.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))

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

static gs_texture* tex_of(const gs_tc_target* t)
{
	return (gs_texture*)t->m_texture;
}

static u64 tc_bytes(const gs_texture* t)
{
	return (u64)(u32)(t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4));
}

static gs_texture* new_surface(int type, int w, int h, bool clear)
{
	return type == GS_TC_RENDER_TARGET ? gs_device_create_render_target(g_gs_device_c, w, h, GS_TEX_COLOR, clear)
	                                   : gs_device_create_depth_stencil(g_gs_device_c, w, h, GS_TEX_DEPTH_STENCIL, clear);
}

static void stretch(gs_texture* s, gs_texture* d, const gs_rectf* dr, int shader)
{
	gs_rectf sr;
	sr.x = 0.0f;
	sr.y = 0.0f;
	sr.z = 1.0f;
	sr.w = 1.0f;
	g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, s, &sr, d, dr, shader, false);
}

/* The index after one erased, as a C++ loop over the list stepped past it
 * (the next taken once more, the head leading back to the first) */
static u16 step_past_erased(gs_fast_list* l, u16 i)
{
	const u16 next = gs_fast_list_next(l, i);
	gs_fast_list_erase(l, i);
	return gs_fast_list_next(l, next);
}

/* (its sources first) */
static void drop(gs_tc_target* t)
{
	gs_tc_invalidate_sources_from_target(t);
}

/* What rescaling tgt to the draw's scale takes: the size, scaled, and
 * where its picture lands */
typedef struct rescale
{
	bool clear;
	int new_size[2];
	int new_scaled[2];
	gs_rectf drect;
} rescale;

static void calc_rescale(rescale* r, const gs_tc_lookup_args* a, float scale, const gs_tc_target* t)
{
	r->clear = a->size[0] > t->m_unscaled_size.x || a->size[1] > t->m_unscaled_size.y;
	r->new_size[0] = a->size[0] > t->m_unscaled_size.x ? a->size[0] : t->m_unscaled_size.x;
	r->new_size[1] = a->size[1] > t->m_unscaled_size.y ? a->size[1] : t->m_unscaled_size.y;
	gs_tc_scale_size(r->new_scaled, r->new_size[0], r->new_size[1], scale);
	r->drect.x = (float)ceil((double)(0.0f * scale));
	r->drect.y = (float)ceil((double)(0.0f * scale));
	r->drect.z = (float)ceil((double)((float)t->m_unscaled_size.x * scale));
	r->drect.w = (float)ceil((double)((float)t->m_unscaled_size.y * scale));
}

/* A target at the draw's base pointer, in its list (not a frame's) */
static gs_tc_target* find_at_bp(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a)
{
	const gs_tc_drop_env* const de = e->create->life->drop_env;
	gs_fast_list* const l = de->lists[a->type];
	const gs_psm_attr* const psm_s = &gs_psm[a->TEX0.PSM];
	const GIFRegTEX0 TEX0 = a->TEX0;
	u16 i = gs_fast_list_first(l);

	while (i)
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		bool can_use = true;

		if (a->base_block != t->m_base_block)
		{
			i = gs_fast_list_next(l, i);
			continue;
		}
		/* An old target written all over goes. Dragon Quest 8 uses a
		 * render-target sized buffer as a page, unclear but dirty over the
		 * 64x64 page: not at a width of 1 in general, which breaks other
		 * games, but when the new area is all dirty. */
		if (!a->preserve_rgb && !a->preserve_alpha && TEX0.TBW != t->m_TEX0.TBW)
		{
			/* (old, or shrunk with the draw past a page's height) */
			if (TEX0.TBW > 1 && (t->m_age >= 1 || (a->type == GS_TC_RENDER_TARGET && a->draw_rect[3] > gs_psm[t->m_TEX0.PSM].pgs.y &&
				TEX0.TBW < t->m_TEX0.TBW)))
				can_use = false;
			else if (t->m_dirty.count != 0)
			{
				int size_rect[4], total[4];
				rect_set(size_rect, 0, 0, a->size[0], a->size[1]);
				gs_v4i_storeu(total, gs_dirty_total_rect(t->m_dirty.items, t->m_dirty.count, TEX0.PSM, a->size[0], a->size[1]));
				can_use = !rect_isect_is(total, size_rect, size_rect);
			}
		}

		/* (a nicer answer: the target rearranged to the new layout) */
		if (can_use && !a->is_shuffle && ((a->preserve_alpha && a->preserve_rgb) ||
			(a->draw_rect[3] > gs_psm[t->m_TEX0.PSM].pgs.y && !a->possible_clear)) && TEX0.TBW != t->m_TEX0.TBW && t->m_dirty.count >= 1)
			can_use = false;

		if (can_use)
		{
			if (a->used)
				gs_fast_list_move_front(l, i);

			t->m_32_bits_fmt |= (psm_s->bpp != 16);
			/* Drawn at another width: the pages to that width's places
			 * first, before the draw's size is fitted (to the old layout,
			 * the texture would be wider than a page column of the new).
			 * Moving them drops the target's sources, so the target the
			 * draw's texture comes from (in_use) keeps its layout. */
			if (t != a->in_use && !a->is_shuffle && !a->is_frame && TEX0.TBW != t->m_TEX0.TBW && TEX0.PSM == t->m_TEX0.PSM &&
				t->m_TEX0.TBW > 0 && TEX0.TBW > 0)
				gs_tc_relayout_target(t, TEX0.TBW, !a->preserve_rgb && !a->preserve_alpha, a->draw_rect);
			/* A 16-bit shuffle on a 32-bit target at another width writes
			 * where that width puts its pages, so they move first too; not
			 * when every page it draws (one page row, within the narrower
			 * width) sits alike at both, when it comes at twice the width
			 * within the target's height (the shuffle conversion maps it
			 * onto the layout there is), or at a width of 1, a single page
			 * column split shuffles pass through. */
			else if (a->is_shuffle && t != a->in_use && !a->is_frame && a->type == GS_TC_RENDER_TARGET && psm_s->bpp == 16 &&
				gs_psm[t->m_TEX0.PSM].bpp == 32 && TEX0.TBW > 1 && t->m_TEX0.TBW > 0 && TEX0.TBW != t->m_TEX0.TBW)
			{
				const u32 nw = TEX0.TBW < t->m_TEX0.TBW ? TEX0.TBW : t->m_TEX0.TBW;
				const int narrow = (int)(nw * 64u);
				const bool same_pages = a->draw_rect[3] <= psm_s->pgs.y && a->draw_rect[2] <= narrow;
				const bool double_width = TEX0.TBW == t->m_TEX0.TBW * 2u && a->draw_rect[3] <= t->m_unscaled_size.y;
				if (!same_pages && !double_width)
					gs_tc_relayout_target(t, TEX0.TBW, false, a->draw_rect);
			}
			return t;
		}
		if (t != a->keep)
		{
			drop(t);
			i = step_past_erased(l, i);
			de->destroy(de->ctx, t);
			continue;
		}
		i = gs_fast_list_next(l, i);
	}
	return NULL;
}

/* A frame drawn at another width, old and dirty: changed by the EE, it
 * goes */
static bool stale_frame(const GIFRegTEX0 TEX0, const gs_tc_target* t)
{
	return TEX0.TBW != t->m_TEX0.TBW && t->m_TEX0.TBW > 1 && t->m_age > 0 && t->m_dirty.count != 0;
}

/* The frame's target: one at its base pointer holding valid data, else
 * one it is inside (the most recently drawn), else one at its base
 * pointer of its width */
static gs_tc_target* find_frame(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a)
{
	const gs_tc_drop_env* const de = e->create->life->drop_env;
	gs_fast_list* const l = de->lists[a->type];
	const GIFRegTEX0 TEX0 = a->TEX0;
	const u32 bp = a->base_block;
	gs_tc_target* dst = NULL;
	u16 i;

	/* (only where it starts; not its size) */
	i = gs_fast_list_first(l);
	while (i)
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		if (!(bp == t->m_base_block && t->m_end_block >= bp))
		{
			i = gs_fast_list_next(l, i);
			continue;
		}
		if (stale_frame(TEX0, t))
		{
			drop(t);
			i = step_past_erased(l, i);
			de->destroy(de->ctx, t);
			continue;
		}
		dst = t;
		if (a->size[0] > 0 || a->size[1] > 0)
			gs_tc_scale_target_for_display(dst, a->base_block, TEX0.TBW, a->size[0], a->size[1], de->memory, e->heights);
		return dst;
	}

	/* Inside one, from bp to bp + size */
	i = gs_fast_list_first(l);
	while (i)
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		int r[4];
		rect_set(r, 0, 0, a->size[0], a->size[1]);
		if (!(t->m_base_block <= bp && bp <= t->m_end_block && gs_tc_surface_inside((const gs_tc_surface*)t, bp, TEX0.TBW, TEX0.PSM, r)))
		{
			i = gs_fast_list_next(l, i);
			continue;
		}
		if (dst && (gs_state_n - dst->m_last_draw) < (gs_state_n - t->m_last_draw))
		{
			i = gs_fast_list_next(l, i);
			continue;
		}
		if (stale_frame(TEX0, t))
		{
			drop(t);
			i = step_past_erased(l, i);
			de->destroy(de->ctx, t);
			continue;
		}
		dst = t;
		if (a->size[0] > 0 || a->size[1] > 0)
			gs_tc_scale_target_for_display(dst, a->base_block, TEX0.TBW, a->size[0], a->size[1], de->memory, e->heights);
		i = gs_fast_list_next(l, i);
	}
	if (dst)
		return dst;

	/* One with no valid data (maybe not needed) */
	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		if (bp == t->m_base_block && TEX0.TBW == t->m_TEX0.TBW)
			return t;
	}
	return NULL;
}

/* dst, found, made fit for the draw: rescaled, 32-bit depth read as 24,
 * RGB pulled from depth, dirty rects dropped under a draw over it all.
 * NULL when no texture could be had. */
static gs_tc_target* fit_found(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a, gs_tc_target* dst, float* scale)
{
	const gs_tc_drop_env* const de = e->create->life->drop_env;
	const GIFRegTEX0 TEX0 = a->TEX0;
	const int type = a->type;
	bool preserve_target;
	int valid[4];
	rescale rs;

	if (dst->m_scale != *scale && (!a->preserve_scale || a->is_shuffle || (dst->m_downscaled && dst->m_scale >= *scale) || TEX0.TBW != dst->m_TEX0.TBW))
	{
		gs_texture* tex;
		gs_texture* old;
		calc_rescale(&rs, a, *scale, dst);
		tex = new_surface(type, rs.new_scaled[0], rs.new_scaled[1], rs.clear);
		if (!tex)
			return NULL;

		/* Rescaled, a target keeps its pixels, each a block at the new
		 * scale as at native: a bilinear upscale blends the rows past what
		 * was drawn into the last of them (Tomb Raider Legend's underwater
		 * blur dragged them in as coloured noise). */
		old = tex_of(dst);
		stretch(old, tex, &rs.drect, type == GS_TC_RENDER_TARGET ? GS_SHADER_CONVERT_COPY : GS_SHADER_CONVERT_DEPTH_COPY);
		*de->memory = (*de->memory - tc_bytes(old)) + tc_bytes(tex);

		/* A change of scale: the old texture would not be used again. */
		if ((!e->native_palette_draw && !dst->m_downscaled) || (dst->m_scale != 1.0f && *scale != 1.0f))
			old->m_ops->free(old);
		else
			gs_device_recycle(g_gs_device_c, old);

		dst->m_texture = (GS_TC_TEX*)tex;
		dst->m_scale = *scale;
		dst->m_unscaled_size.x = rs.new_size[0];
		dst->m_unscaled_size.y = rs.new_size[1];
		dst->m_downscaled = *scale == 1.0f && e->create->life->upscale > 1.0f;
	}
	else if (dst->m_scale != *scale)
		*scale = dst->m_scale;

	/* 32-bit depth read as 24: the top bits are not valid any more. */
	if (type == GS_TC_DEPTH_STENCIL && dst->m_type == GS_TC_DEPTH_STENCIL && gs_psm[dst->m_TEX0.PSM].trbpp == 32 &&
		gs_psm[TEX0.PSM].trbpp == 24 && dst->m_alpha_max > 0)
	{
		gs_texture* tex;
		calc_rescale(&rs, a, *scale, dst);
		tex = gs_device_create_depth_stencil(g_gs_device_c, rs.new_scaled[0], rs.new_scaled[1], GS_TEX_DEPTH_STENCIL, false);
		/* (none: the target is no good to the draw, and keeps its own) */
		if (!tex)
			return NULL;
		stretch(tex_of(dst), tex, &rs.drect, GS_SHADER_CONVERT_FLOAT32_TO_FLOAT24);
		gs_device_recycle(g_gs_device_c, tex_of(dst));
		dst->m_texture = (GS_TC_TEX*)tex;
		dst->m_alpha_min = 0;
		dst->m_alpha_max = 0;
	}

	/* RGB invalidated: pulled from depth. Terminator 3 reuses a matched
	 * target with RGB masked, then all of ARGB. */
	preserve_target = a->preserve_rgb || a->preserve_alpha;
	gs_v4i_storeu(valid, dst->m_valid);
	if (type == GS_TC_RENDER_TARGET && (preserve_target || !rect_isect_is(valid, a->draw_rect, valid)) && !dst->m_valid_rgb &&
		!gs_tc_full_rect_dirty_mask(dst, 0x7) && (gs_psm[TEX0.PSM].trbpp < 24 || ((a->fbmask & 0x00FFFFFFu) != 0x00FFFFFFu)))
	{
		/* (Neo Contra clears 0x1400 as Z16S, then uploads C32 frames there) */
		if (!a->is_frame)
		{
			gs_fast_list* const ds = de->lists[GS_TC_DEPTH_STENCIL];
			u16 i;
			for (i = gs_fast_list_first(ds); i; i = gs_fast_list_next(ds, i))
			{
				gs_tc_target* const m = TC_ITEM(ds, i);
				int mv[4];
				if (m->m_base_block != a->base_block || !m->m_valid_rgb)
					continue;
				dst->m_was_dst_matched = true;
				dst->m_TEX0.TBW = m->m_TEX0.TBW;
				/* (the valid area its size, should it have shrunk) */
				dst->m_valid = m->m_valid;
				gs_v4i_storeu(mv, m->m_valid);
				gs_tc_target_update_validity(dst, mv, true);
				if (!gs_tc_copy_rgb_from_depth(dst, m, e->update_target, de->memory, e->heights))
					return NULL; /* (no texture for it) */
				break;
			}
		}

		if (!dst->m_valid_rgb)
		{
			/* None from depth: a new texture, cleared and preloaded, the
			 * alpha (which cannot be cleared apart) copied in. */
			const gs_texture* const cur = tex_of(dst);
			gs_texture* tex = new_surface(type, cur->m_size.x, cur->m_size.y, true);
			gs_texture* was;
			int size[2], vs[2];
			gs_rectf sr, dr;
			if (!tex)
				return NULL;
			was = tex_of(dst);
			dst->m_texture = (GS_TC_TEX*)tex;
			size[0] = a->size[0];
			size[1] = a->size[1];
			gs_v4i_storeu(valid, dst->m_valid);
			vs[0] = valid[2];
			vs[1] = valid[3];
			gs_tc_preload_target(e->create, TEX0, size, vs, a->is_frame, a->preload, preserve_target, a->draw_rect, dst, NULL);
			sr.x = 0.0f;
			sr.y = 0.0f;
			sr.z = 1.0f;
			sr.w = 1.0f;
			dr.x = 0.0f;
			dr.y = 0.0f;
			dr.z = (float)tex_of(dst)->m_size.x;
			dr.w = (float)tex_of(dst)->m_size.y;
			g_gs_device_c->m_ops->stretch_rect_mask(g_gs_device_c, was, &sr, tex_of(dst), &dr, false, false, false, true,
				GS_SHADER_CONVERT_COPY);
			gs_device_recycle(g_gs_device_c, was);
			dst->m_valid_rgb = true;
		}
	}

	/* A draw over all of it: its dirty rects go. */
	gs_v4i_storeu(valid, dst->m_valid);
	if (!preserve_target && rect_isect_is(a->draw_rect, valid, valid))
	{
		/* (a 32-bit target drawn as 24-bit keeps its alpha) */
		const bool dont_invalidate_alpha = (dst->m_valid_alpha_low | dst->m_valid_alpha_high) &&
			(gs_psm[TEX0.PSM].fmt == GS_PSM_FMT_24 || (a->fbmask & 0xFF000000u) != 0);
		if (dont_invalidate_alpha)
		{
			/* (the RGB uploads saved) */
			s32 i;
			for (i = (s32)dst->m_dirty.count - 1; i >= 0; i--)
				if (!dst->m_dirty.items[i].rgba.c.a)
					gs_dirty_rect_list_erase(&dst->m_dirty, (size_t)i);
		}
		else
		{
			gs_texture* const t = tex_of(dst);
			dst->m_dirty.count = 0;
			/* Drawn over, what it holds does not matter; upscaled, the
			 * top and left rows are often not drawn (the vertex offset),
			 * so it is cleared instead. */
			if (*scale > 1.0f && !e->hpo_native)
			{
				t->m_state = GS_TEXSTATE_CLEARED;
				if (dst->m_type == GS_TC_RENDER_TARGET)
					t->m_clear_value.color = 0;
				else
					t->m_clear_value.depth = 0.0f;
			}
			else
				t->m_state = GS_TEXSTATE_INVALIDATED;
		}
	}
	return dst;
}

/* A target at the base pointer of the other kind, recent, made into one
 * of this kind; NULL for none or no texture */
static gs_tc_target* from_other_kind(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a, float scale)
{
	const gs_tc_drop_env* const de = e->create->life->drop_env;
	const GIFRegTEX0 TEX0 = a->TEX0;
	const int type = a->type;
	const gs_psm_attr* const psm_s = &gs_psm[TEX0.PSM];
	gs_fast_list* const rev = de->lists[type == GS_TC_DEPTH_STENCIL ? GS_TC_RENDER_TARGET : GS_TC_DEPTH_STENCIL];
	gs_tc_target* m = NULL;
	gs_tc_target* dst;
	bool has_alpha, preserve_target, half_width = false, relayout, relaid = false, fmt_16_bits;
	int shader, relayout_height, mv[4];
	GIFRegTEX0 new_TEX0;
	rescale rs;
	u16 i;

	/* Recent ones only, older ones hold the wrong data. */
	i = gs_fast_list_first(rev);
	while (i)
	{
		gs_tc_target* const t = TC_ITEM(rev, i);
		const gs_psm_attr* const t_psm_s = &gs_psm[t->m_TEX0.PSM];
		/* Not without valid low 24 bits, nor (FIXME: the size difference
		 * is fine, but the renderer does not rearrange a reinterpreted
		 * target) narrower and possibly cleared: Burnout uploads more,
		 * Transformers shows rubbish. */
		if (a->base_block != t->m_base_block || !t->m_valid_rgb || (!a->is_shuffle && t->m_TEX0.TBW < TEX0.TBW && a->possible_clear))
		{
			i = gs_fast_list_next(rev, i);
			continue;
		}

		if (t_psm_s->bpp != psm_s->bpp)
		{
			bool remove_target = a->possible_clear || (a->used && !a->is_shuffle);
			/* A width change not a shuffle's (a factor of 2) is a jigsaw of
			 * pages, no data: Tokimeki Memorial 3 reuses a width-17 buffer
			 * at 10, kept, twice the size. Drawn over all of it, to be safe. */
			const u32 shuffle_bw = (psm_s->bpp > t_psm_s->bpp) ? (TEX0.TBW / 2u) : (TEX0.TBW * 2u);
			if (t->m_TEX0.TBW != TEX0.TBW && t->m_TEX0.TBW != shuffle_bw)
			{
				const u32 end_block = gs_psm_end_block_unwrapped_for_memory(a->base_block, TEX0.TBW, TEX0.PSM, a->draw_rect[2], a->draw_rect[3], a->vm_bytes);
				if (end_block >= gs_tc_surface_unwrapped_end((const gs_tc_surface*)t))
					remove_target = true;
			}
			/* An old target, likely: it goes, but the caller's (a frame
			 * at the depth buffer's block). */
			if (remove_target && t != a->keep)
			{
				const u16 next = gs_fast_list_next(rev, i);
				drop(t);
				gs_fast_list_erase(rev, i);
				de->destroy(de->ctx, t);
				i = next;
				continue;
			}
		}

		if (t->m_age == 0)
		{
			m = t;
			break;
		}
		else if (t->m_age == 1 && (a->preserve_rgb || (a->preserve_alpha && (t->m_valid_alpha_low || t->m_valid_alpha_high))))
			m = t;
		i = gs_fast_list_next(rev, i);
	}
	/* (only one the draw uses) */
	if (!m)
		return NULL;

	calc_rescale(&rs, a, scale, m);

	/* Without alpha the draw needs and the match has, not converted */
	has_alpha = m->m_valid_alpha_low || m->m_valid_alpha_high;
	gs_v4i_storeu(mv, m->m_valid);
	preserve_target = (a->preserve_rgb || (a->preserve_alpha && has_alpha)) || !rect_isect_is(a->draw_rect, mv, mv);

	if (psm_s->bpp == 32 && gs_psm[m->m_TEX0.PSM].bpp == 16)
		if (mv[2] == (int)((TEX0.TBW * 64) * 2))
			half_width = true;

	/* Cleared, not invalidated, with anything left untouched */
	rs.clear |= (!preserve_target && a->fbmask != 0);
	memset(&new_TEX0, 0, sizeof(new_TEX0));
	new_TEX0.TBP0 = TEX0.TBP0;
	new_TEX0.TBW = !half_width ? m->m_TEX0.TBW : TEX0.TBW;
	new_TEX0.PSM = a->is_shuffle ? m->m_TEX0.PSM : TEX0.PSM;

	dst = gs_tc_target_create_at(e->create->life, new_TEX0, rs.new_size[0], rs.new_size[1], scale, type, rs.clear, a->base_block, a->vm_bytes);
	if (!dst)
		return NULL;

	dst->m_32_bits_fmt = m->m_32_bits_fmt;
	dst->m_half_pixel_shift = m->m_half_pixel_shift;
	dst->m_end_block = m->m_end_block; /* (the size copied, the end with it) */
	dst->m_valid = m->m_valid;
	dst->m_valid_alpha_low = m->m_valid_alpha_low;
	dst->m_valid_alpha_high = m->m_valid_alpha_high;
	dst->m_valid_rgb = m->m_valid_rgb;
	dst->m_was_dst_matched = true;

	if (gs_psm[dst->m_TEX0.PSM].bpp == 16 && gs_psm[m->m_TEX0.PSM].bpp > 16)
		dst->m_TEX0.TBW = m->m_TEX0.TBW; /* (depth shuffled as C16 at a width of 16: Mercenaries) */
	else if (gs_psm[dst->m_TEX0.PSM].bpp == 32 && gs_psm[m->m_TEX0.PSM].bpp == 16)
	{
		/* From 16 bits to 32, a dimension is smaller. */
		int dv[4];
		gs_v4i_storeu(dv, dst->m_valid);
		if (half_width)
			dv[2] /= 2;
		else
			dv[3] /= 2;
		dst->m_valid = gs_v4i_loadu(dv);
		gs_tc_target_update_validity(dst, dv, true);
	}

	/* (32 bits set for a shuffle, or a format not of 16) */
	fmt_16_bits = psm_s->bpp == 16 && gs_psm[m->m_TEX0.PSM].bpp == 16 && !dst->m_32_bits_fmt;
	if (type == GS_TC_DEPTH_STENCIL)
		shader = fmt_16_bits ? GS_SHADER_CONVERT_RGB5A1_TO_FLOAT16 : GS_SHADER_CONVERT_RGBA8_TO_FLOAT32 + psm_s->fmt;
	else
		shader = fmt_16_bits ? GS_SHADER_CONVERT_FLOAT16_TO_RGB5A1 : GS_SHADER_CONVERT_FLOAT32_TO_RGBA8;

	/* Drawn at another width than the buffer it came from: laid out at the
	 * draw's, page for page, before the draw; converted, each page straight
	 * into its place rather than the whole at its own width and the pages
	 * copied after. */
	relayout = type == GS_TC_RENDER_TARGET && !a->is_shuffle && !half_width && dst->m_TEX0.TBW != TEX0.TBW;
	relayout_height = rs.new_size[1] > a->draw_rect[3] ? rs.new_size[1] : a->draw_rect[3];

	if (preserve_target)
	{
		int unscaled[4], d0[4];
		/* The old target goes (until frame and depth at one block are
		 * handled): its dirty rects move across, brought up first in
		 * another format. */
		if (dst->m_TEX0.PSM != m->m_TEX0.PSM)
			e->create->update(e->create->ctx, m);

		gs_dirty_rect_list_take(&dst->m_dirty, &m->m_dirty);
		dst->m_alpha_max = m->m_alpha_max;
		dst->m_alpha_min = m->m_alpha_min;

		/* Not copied in when all of it is dirty */
		rect_set(unscaled, 0, 0, dst->m_unscaled_size.x, dst->m_unscaled_size.y);
		if (dst->m_dirty.count != 0)
			gs_v4i_storeu(d0, gs_dirty_rect_clamped(&dst->m_dirty.items[0], TEX0.PSM, gs_v4i_loadu(unscaled), 0));
		if (dst->m_dirty.count == 0 || (~gs_dirty_channels(dst->m_dirty.items, dst->m_dirty.count) & gs_util_channel_mask(TEX0.PSM)) != 0 ||
			!rect_eq(d0, unscaled))
		{
			gs_texture* const mt = tex_of(m);
			/* A cleared one: the clear goes through. */
			if (mt->m_state == GS_TEXSTATE_CLEARED)
			{
				gs_texture* const dt = tex_of(dst);
				dt->m_state = GS_TEXSTATE_CLEARED;
				if (type == GS_TC_DEPTH_STENCIL)
					dt->m_clear_value.depth = gs_tc_colour_to_depth(mt->m_clear_value.color, shader, e->clip_control);
				else
					dt->m_clear_value.color = gs_tc_depth_to_colour(mt->m_clear_value.depth,
						shader == GS_SHADER_CONVERT_FLOAT16_TO_RGB5A1, e->clip_control);
			}
			else if (mt->m_state == GS_TEXSTATE_DIRTY)
			{
				gs_tc_target_rt_alpha(m, false);
				if (relayout && dst->m_dirty.count == 0 && m->m_scale == dst->m_scale)
					relaid = gs_tc_relayout_target_width(dst, TEX0.TBW, relayout_height, m->m_texture, shader);
				if (!relaid)
					stretch(tex_of(m), tex_of(dst), &rs.drect, shader);
			}
		}

		/* The dirty areas in, in the new format */
		e->create->update(e->create->ctx, dst);
	}

	if (relayout && !relaid)
		gs_tc_relayout_target_width(dst, TEX0.TBW, relayout_height, NULL, GS_SHADER_CONVERT_COPY);
	return dst;
}

gs_tc_target* gs_tc_find_target(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a)
{
	float scale = a->scale;
	gs_tc_target* dst;

	if (!gs_tc_surface_address_valid(&a->TEX0, a->base_block, a->vm_bytes))
		return NULL;

	/* (frames their own way) */
	dst = a->is_frame ? find_frame(e, a) : find_at_bp(e, a);
	if (dst)
	{
		dst = fit_found(e, a, dst, &scale);
		if (!dst)
			return NULL;
	}
	else if (!a->is_frame && !e->create->no_depth)
		dst = from_other_kind(e, a, scale);

	if (dst)
	{
		dst->m_used |= a->used;
		dst->readbacks_since_draw = 0;
	}
	return dst;
}
