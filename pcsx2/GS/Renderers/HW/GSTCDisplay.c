/* See GSTCDisplay.h. C89. */
#include <math.h>
#include <string.h>

#include "GSTCDisplay.h"
#include "GSTCTargets.h"
#include "GSTCRelayout.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSState.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

/* (GSRendererHW's) */
#define DISPLAY_MAX_FRAMEBUFFER_HEIGHT 1280

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))

static int imin(int a, int b)
{
	return a < b ? a : b;
}

static int imax(int a, int b)
{
	return a > b ? a : b;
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

static bool rect_empty(const int r[4])
{
	return !(r[0] < r[2] && r[1] < r[3]);
}

static gs_texture* tex_of(const gs_tc_target* t)
{
	return (gs_texture*)t->m_texture;
}

static void stretch(gs_texture* s, float sx, float sy, float sz, float sw, gs_texture* d, float dx, float dy, float dz,
	float dw)
{
	gs_rectf sr, dr;
	sr.x = sx;
	sr.y = sy;
	sr.z = sz;
	sr.w = sw;
	dr.x = dx;
	dr.y = dy;
	dr.z = dz;
	dr.w = dw;
	g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, s, &sr, d, &dr, GS_SHADER_CONVERT_COPY, false);
}

/* (a GSVector4i of floats: each truncated) */
static void copy_scaled(gs_texture* s, gs_texture* d, const int r[4], float scale, u32 x, u32 y)
{
	gs_recti rc;
	rc.x = (int)((float)r[0] * scale);
	rc.y = (int)((float)r[1] * scale);
	rc.z = (int)((float)r[2] * scale);
	rc.w = (int)((float)r[3] * scale);
	g_gs_device_c->m_ops->copy_rect(g_gs_device_c, s, d, &rc, x, y);
}

/* The page rows from a's base to b's, -1 when b is not at the start of
 * a row of a's (the same layout) */
static int row_offset(const gs_tc_target* a, const gs_tc_target* b)
{
	const u32 bw = a->m_TEX0.TBW ? a->m_TEX0.TBW : 1u;
	const u32 page_offset = (b->m_base_block - a->m_base_block) >> 5;
	if (page_offset % bw)
		return -1;
	return (int)(page_offset / bw) * gs_psm[a->m_TEX0.PSM].pgs.y;
}

/* One region of memory a large frame and stacked buffers of their own
 * base pointers, written through one and read through the other (FFX-2's
 * FMVs upload through the whole frame, FBP 0, and composite and scan out
 * the lower half, FBP 0x8c0): local memory has it for free, targets each
 * of their own texture do not, so the aliased rows go across. */
void gs_tc_seed_sub_target(gs_fast_list* rts, gs_tc_target* rt, gs_tc_update_fn update, void* ctx)
{
	u16 i;

	if (!rt || rt->m_TEX0.TBW == 0)
		return;

	for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
	{
		gs_tc_target* const t = TC_ITEM(rts, i);
		int y_offset, a[4], b[4], src_area[4];

		if (t == rt)
			continue;
		/* Enclosing: before rt and over its base, in the same layout, so
		 * rows translate one to one. */
		if (t->m_base_block >= rt->m_base_block || rt->m_base_block > gs_tc_surface_unwrapped_end((const gs_tc_surface*)t))
			continue;
		if (t->m_TEX0.TBW != rt->m_TEX0.TBW || t->m_TEX0.PSM != rt->m_TEX0.PSM)
			continue;
		/* Only drawn more recently: its rows are what the draw composites
		 * onto; a stale one must not overwrite newer content. */
		if (t->m_last_draw <= rt->m_last_draw)
			continue;

		y_offset = row_offset(t, rt);
		if (y_offset < 0)
			continue;

		a[0] = 0;
		a[1] = y_offset;
		a[2] = rt->m_unscaled_size.x;
		a[3] = y_offset + rt->m_unscaled_size.y;
		b[0] = b[1] = 0;
		b[2] = t->m_unscaled_size.x;
		b[3] = t->m_unscaled_size.y;
		rect_isect(src_area, a, b);
		if (rect_empty(src_area))
			continue;

		update(ctx, t);
		update(ctx, rt);

		if (t->m_scale == rt->m_scale)
			copy_scaled(tex_of(t), tex_of(rt), src_area, t->m_scale, 0, 0);
		else
		{
			const gs_texture* const s = tex_of(t);
			const float w = (float)s->m_size.x, h = (float)s->m_size.y;
			stretch(tex_of(t), (float)src_area[0] * t->m_scale / w, (float)src_area[1] * t->m_scale / h,
				(float)src_area[2] * t->m_scale / w, (float)src_area[3] * t->m_scale / h, tex_of(rt), 0.0f * rt->m_scale,
				0.0f * rt->m_scale, (float)rt->m_unscaled_size.x * rt->m_scale,
				(float)(src_area[3] - src_area[1]) * rt->m_scale);
		}
		rt->m_last_draw = t->m_last_draw;
		return;
	}
}

void gs_tc_sync_sub_targets(gs_fast_list* rts, gs_tc_target* rt, gs_tc_update_fn update, void* ctx)
{
	u16 i;

	if (!rt || rt->m_TEX0.TBW == 0)
		return;

	for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
	{
		gs_tc_target* const t = TC_ITEM(rts, i);
		int y_offset, v[4], b[4], copy_rect[4];

		if (t == rt)
			continue;
		if (t->m_base_block <= rt->m_base_block || t->m_base_block > gs_tc_surface_unwrapped_end((const gs_tc_surface*)rt))
			continue;
		if (t->m_TEX0.TBW != rt->m_TEX0.TBW || t->m_TEX0.PSM != rt->m_TEX0.PSM)
			continue;
		/* Only newer than the enclosing target: stale ones must not
		 * overwrite fresh draws. */
		if (t->m_last_draw <= rt->m_last_draw)
			continue;

		y_offset = row_offset(rt, t);
		if (y_offset < 0)
			continue;

		gs_v4i_storeu(v, t->m_valid);
		b[0] = b[1] = 0;
		b[2] = rt->m_unscaled_size.x;
		b[3] = rt->m_unscaled_size.y - y_offset;
		rect_isect(copy_rect, v, b);
		if (rect_empty(copy_rect))
			continue;

		update(ctx, t);

		if (t->m_scale == rt->m_scale)
			copy_scaled(tex_of(t), tex_of(rt), copy_rect, t->m_scale, (u32)((float)copy_rect[0] * rt->m_scale),
				(u32)((float)(copy_rect[1] + y_offset) * rt->m_scale));
		else
		{
			const gs_texture* const s = tex_of(t);
			const float w = (float)s->m_size.x, h = (float)s->m_size.y, yo = (float)y_offset;
			stretch(tex_of(t), (float)copy_rect[0] * t->m_scale / w, (float)copy_rect[1] * t->m_scale / h,
				(float)copy_rect[2] * t->m_scale / w, (float)copy_rect[3] * t->m_scale / h, tex_of(rt),
				((float)copy_rect[0] + 0.0f) * rt->m_scale, ((float)copy_rect[1] + yo) * rt->m_scale,
				((float)copy_rect[2] + 0.0f) * rt->m_scale, ((float)copy_rect[3] + yo) * rt->m_scale);
		}
	}
}

bool gs_tc_display_uploaded(gs_array_t* transfers, GIFRegTEX0 TEX0, int w, int h)
{
	gs_upload_queue* const q = GS_ARRAY_ITEMS(transfers, gs_upload_queue);
	const u32 rect_end = gs_psm_end_block_unwrapped(TEX0.TBP0, TEX0.TBW, TEX0.PSM, w, h);
	int last_draw;
	u32 n;

	if (!transfers->count)
		return false;
	last_draw = q[transfers->count - 1].draw;

	/* Newest first; the frame uploaded, in a format that shares its bits.
	 * (a transfer some 200 draws back is what B-Boy shows) */
	for (n = (u32)transfers->count; n-- > 0;)
	{
		const gs_upload_queue* const t = &q[n];
		int r[4];
		u32 transfer_end;

		if (last_draw - t->draw > 500)
			break;

		gs_v4i_storeu(r, t->rect);
		transfer_end = gs_psm_end_block_unwrapped(t->blit.DBP, t->blit.DBW, t->blit.DPSM, r[2], r[3]);
		if (transfer_end >= TEX0.TBP0 && t->blit.DBP <= rect_end && gs_util_has_compatible_bits(t->blit.DPSM, TEX0.PSM))
		{
			/* (a clear this draw is no picture) */
			if (t->zero_clear && t->draw == last_draw)
				return false;
			if (t->blit.DBP == TEX0.TBP0 && transfer_end == rect_end)
				gs_array_erase(transfers, n);
			/* Something to show, even if not the whole of it. */
			return true;
		}
	}
	return false;
}

static u64 tc_bytes(const gs_texture* t)
{
	return (u64)(u32)(t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4));
}

static void dirty(gs_tc_target* t, int x, int y, int z, int w, RGBAMask rgba)
{
	int r[4];
	r[0] = x;
	r[1] = y;
	r[2] = z;
	r[3] = w;
	gs_tc_target_add_dirty(t, r, t->m_TEX0.PSM, t->m_TEX0.TBW, rgba);
}

void gs_tc_scale_target_for_display(gs_tc_target* t, u32 disp_tbp0, u32 disp_tbw, int real_w, int real_h, u64* memory,
	gs_fast_list* heights)
{
	/* Two images stacked (FMVs, mostly), the target of the top one
	 * shorter than both: the display of the lower one matches it in part
	 * and reads past it (Neo Contra's intro FMVs flicker). The target is
	 * grown to what is read of it. */
	const int delta = (int)(disp_tbp0 - t->m_base_block);
	gs_texture* const old_texture = tex_of(t);
	const float scale = t->m_scale;
	const int old_width = t->m_unscaled_size.x;
	const int old_height = t->m_unscaled_size.y;
	const int preload_width = (int)(t->m_TEX0.TBW * 64);
	int y_offset = 0, needed_height, needed_width, new_height, new_width;
	gs_texture* new_texture;
	RGBAMask rgba;
	int size[2];

	if (delta > 0 && t->m_TEX0.TBW != 0)
		y_offset = (int)((u32)(delta >> 5) / t->m_TEX0.TBW) * gs_psm[t->m_TEX0.PSM].pgs.y;

	needed_height = imin(real_h + y_offset, DISPLAY_MAX_FRAMEBUFFER_HEIGHT);
	needed_width = imin(real_w, (int)(disp_tbw * 64));
	if (needed_height <= old_height && needed_width <= old_width)
		return;
	new_height = imax(old_height, needed_height);
	new_width = imax(old_width, needed_width);
	new_texture = gs_device_create_render_target(g_gs_device_c, (int)ceil((double)((float)new_width * scale)),
		(int)ceil((double)((float)new_height * scale)), GS_TEX_COLOR, false);
	/* (out of memory: as it was) */
	if (!new_texture)
		return;

	/* The old picture in the new texture, and the old one gone. */
	stretch(old_texture, 0.0f, 0.0f, 1.0f, 1.0f, new_texture, 0.0f, 0.0f, (float)old_texture->m_size.x,
		(float)old_texture->m_size.y);
	*memory = (*memory - tc_bytes(old_texture)) + tc_bytes(new_texture);
	gs_device_recycle(g_gs_device_c, old_texture);
	t->m_texture = (GS_TC_TEX*)new_texture;
	t->m_unscaled_size.x = new_width;
	t->m_unscaled_size.y = new_height;

	/* The new area loaded now: a frame of black when it grows, otherwise. */
	rgba._u32 = gs_util_channel_mask(t->m_TEX0.PSM);
	if (old_width < preload_width && old_height < needed_height)
	{
		dirty(t, old_width, 0, preload_width, needed_height, rgba);
		dirty(t, 0, old_height, old_width, needed_height, rgba);
	}
	else
		dirty(t, old_height < new_height ? 0 : old_width, old_width < preload_width ? 0 : old_height, preload_width,
			needed_height, rgba);

	/* The size, for the targets made here next. */
	if (t->m_block_shift == 15)
		gs_tc_target_size_at(heights, t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM, 0, needed_height, true, size);
	else
		gs_tc_target_size(heights, t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM, 0, needed_height, true, size);
}

/* The first target of the other kind at t's base, in its bits a pixel,
 * is no longer a copy of it */
static void unmatch(gs_fast_list* rev, const gs_tc_target* t)
{
	u16 j;
	for (j = gs_fast_list_first(rev); j; j = gs_fast_list_next(rev, j))
	{
		gs_tc_target* const r = TC_ITEM(rev, j);
		if (r->m_base_block == t->m_base_block && gs_psm[r->m_TEX0.PSM].bpp == gs_psm[t->m_TEX0.PSM].bpp)
		{
			r->m_was_dst_matched = false;
			return;
		}
	}
}

void gs_tc_invalidate_contained_targets(const gs_tc_drop_env* e, u32 start_bp, u32 end_bp, u32 write_psm)
{
	const bool preserve_alpha = gs_psm[write_psm].trbpp == 24;
	int type;
	for (type = 0; type < 2; type++)
	{
		gs_fast_list* const l = e->lists[type];
		u16 i = gs_fast_list_first(l);
		while (i)
		{
			gs_tc_target* const t = TC_ITEM(l, i);
			const u16 next = gs_fast_list_next(l, i);
			if (start_bp != t->m_base_block && (t->m_base_block < start_bp || gs_tc_surface_unwrapped_end((const gs_tc_surface*)t) > end_bp))
			{
				i = next;
				continue;
			}

			gs_tc_invalidate_sources_from_target(t);

			t->m_valid_alpha_low &= preserve_alpha;
			t->m_valid_alpha_high &= preserve_alpha;
			t->m_valid_rgb = false;

			/* No partial depth buffers kept. */
			if ((!t->m_valid_alpha_low && !t->m_valid_alpha_high && !t->m_valid_rgb) || type == GS_TC_DEPTH_STENCIL)
			{
				unmatch(e->lists[1 - type], t);
				gs_fast_list_erase(l, i);
				e->destroy(e->ctx, t);
			}
			i = next;
		}
	}
}

void gs_tc_invalidate_type(const gs_tc_drop_env* e, int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only,
	const gs_tc_target* keep)
{
	gs_fast_list* const l = e->lists[type];
	const gs_psm_attr* const p = &gs_psm[write_psm];
	u16 i;

	for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
	{
		gs_tc_target* const t = TC_ITEM(l, i);
		bool alpha_low, alpha_high, rgb;

		/* (the caller's own target, just drawn to, stays) */
		if (bp != t->m_base_block || (dirty_only && t->m_dirty.count == 0) || t == keep)
			continue;

		alpha_low = t->m_valid_alpha_low && (p->trbpp == 24 || (p->trbpp == 32 && (write_fbmsk & 0x0F000000u) == 0x0F000000u));
		alpha_high = t->m_valid_alpha_high && (p->trbpp == 24 || (p->trbpp == 32 && (write_fbmsk & 0xF0000000u) == 0xF0000000u));
		rgb = t->m_valid_rgb && (p->trbpp >= 24 && (write_fbmsk & 0x00FFFFFFu) == 0x00FFFFFFu);

		/* What the draw leaves kept; no partial depth buffers. */
		if ((alpha_low || alpha_high || rgb) && (type != GS_TC_DEPTH_STENCIL || (gs_psm[t->m_TEX0.PSM].trbpp == 24 && rgb)))
		{
			t->m_valid_alpha_low = alpha_low;
			t->m_valid_alpha_high = alpha_high;
			t->m_valid_rgb = rgb;
			return;
		}

		/* Expanded buffers can switch banks while a colour target at the
		 * old depth base writes other blocks of that page. Preserve the old
		 * target's valid pixels before discarding its separate GPU image. */
		if (t->m_block_shift == 15 && e->read_init && e->read_queue && e->read_store)
		{
			int valid[4];
			u32 channels = t->m_valid_rgb ? 7u : 0u;
			if (t->m_valid_alpha_low || t->m_valid_alpha_high)
				channels |= 8u;
			gs_v4i_storeu(valid, t->m_valid);
			if (channels && valid[0] < valid[2] && valid[1] < valid[3])
			{
				/* Merge newer CPU uploads before queuing the complete valid rect. */
				if (t->m_dirty.count)
					gs_tc_target_apply_dirty(t);
				e->read_init(e->ctx, e->reads);
				e->read_queue(e->ctx, e->reads, t, valid, channels);
				e->read_store(e->ctx, e->reads);
			}
		}

		/* The sources made from it go, and a copy of it is a copy no more. */
		gs_tc_invalidate_sources_from_target(t);
		unmatch(e->lists[1 - type], t);
		gs_fast_list_erase(l, i);
		e->destroy(e->ctx, t);
		return;
	}
}
