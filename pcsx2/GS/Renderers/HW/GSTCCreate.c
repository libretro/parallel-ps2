/* See GSTCCreate.h. C89. */
#include <string.h>

#include "GSTCCreate.h"
#include "GSTCDrop.h"
#include "GSTCRelayout.h"
#include "GSTCTranslate.h"
#include "GSTCTargetOps.h"
#include "../Common/GSDeviceBase.h"
#include "../../GSState.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

#include <libretro.h>

extern retro_log_printf_t log_cb;

#define TC_ITEM(l, i) (*(gs_tc_target**)gs_fast_list_data((l), (i)))

/* Whether the writes amount to a clear the GPU can do: unknown until a
 * write is seen, then the conjunction of their zero_clear. */
enum
{
	HW_CLEAR_UNKNOWN,
	HW_CLEAR_NO,
	HW_CLEAR_YES
};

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

static bool rect_empty(const int r[4])
{
	return !(r[0] < r[2] && r[1] < r[3]);
}

static int imin(int a, int b)
{
	return a < b ? a : b;
}

static int imax(int a, int b)
{
	return a > b ? a : b;
}

static gs_texture* tex_of(const gs_tc_target* t)
{
	return (gs_texture*)t->m_texture;
}

/* A transfer's target rect, where it lands in dst at TEX0 */
static void transfer_rect(const gs_tc_create_env* e, const gs_upload_queue* q, const int r[4], GIFRegTEX0 TEX0,
	const int newrect[4], gs_tc_target* dst, int out[4])
{
	const u32 dpsm = q->blit.DPSM;
	if (gs_tc_can_translate(q->blit.DBP, q->blit.DBW, dpsm, r, TEX0.TBP0, TEX0.PSM, TEX0.TBW))
	{
		if (gs_psm[dpsm].depth == gs_psm[TEX0.PSM].depth)
			gs_tc_translate_rect_by_page(out, dst->m_base_block, dst->m_end_block, dst->m_TEX0.TBW, dst->m_TEX0.PSM,
				q->blit.DBP, dpsm, q->blit.DBW, r, true);
		else
		{
			/* Not page aligned: the whole pages it covers, to be safe. */
			const gs_int2 pg = gs_psm[dpsm].pgs;
			int nr[4];
			memcpy(nr, r, sizeof(nr));
			if (gs_psm[dpsm].bpp != gs_psm[TEX0.PSM].bpp)
			{
				rect_set(nr, nr[0] / pg.x, nr[1] / pg.y, (nr[2] + (pg.x - 1)) / pg.x, (nr[3] + (pg.y - 1)) / pg.y);
				rect_set(nr, nr[0] * pg.x, nr[1] * pg.y, nr[2] * pg.x, nr[3] * pg.y);
			}
			else
			{
				nr[0] &= ~(pg.x - 1);
				nr[1] &= ~(pg.y - 1);
				nr[2] = (nr[2] + (pg.x - 1)) & ~(pg.x - 1);
				nr[3] = (nr[3] + (pg.y - 1)) & ~(pg.y - 1);
			}
			gs_tc_translate_rect_by_page(out, dst->m_base_block, dst->m_end_block, dst->m_TEX0.TBW, dst->m_TEX0.PSM,
				q->blit.DBP & ~((1u << 5) - 1), dpsm, q->blit.DBW, nr, true);
		}
	}
	else if (q->blit.DBP == TEX0.TBP0)
		memcpy(out, r, 4 * sizeof(int));
	else
	{
		/* The rect offset where the base pointers differ */
		gs_tc_area a, b;
		gs_tc_surface_offset so;
		a.psm = dpsm;
		a.bp = q->blit.DBP;
		a.bw = q->blit.DBW;
		memcpy(a.rect, r, sizeof(a.rect));
		b.psm = TEX0.PSM;
		b.bp = TEX0.TBP0;
		b.bw = TEX0.TBW;
		memcpy(b.rect, newrect, sizeof(b.rect));
		so = gs_tc_surface_offset_find(e->offsets, &a, &b);
		memcpy(out, so.b2a, 4 * sizeof(int));
	}
}

/* The EE's uploads over dst since the draws, newest first, marked dirty
 * (and valid, when they were not a clear) */
static int preload_uploads(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int newrect[4], u32 rect_end,
	bool preserve_target, gs_tc_target* dst, RGBAMask rgba)
{
	gs_upload_queue* const q = GS_ARRAY_ITEMS(e->transfers, gs_upload_queue);
	const int last_draw = q[e->transfers->count - 1].draw;
	int hw_clear = HW_CLEAR_UNKNOWN, ee[4];
	u32 n;

	rect_set(ee, 0, 0, 0, 0);
	for (n = (u32)e->transfers->count; n-- > 0;)
	{
		const gs_upload_queue* const it = &q[n];
		int r[4], targetr[4], isect[4];
		u32 transfer_end, transfer_start;

		/* (B-Boy reads what it uploaded some 200 draws back) */
		if (last_draw - it->draw > 500)
			break;

		gs_v4i_storeu(r, it->rect);
		transfer_end = gs_psm_end_block_unwrapped(it->blit.DBP, it->blit.DBW, it->blit.DPSM, r[2], r[3]);
		transfer_start = gs_psm_start_block(it->blit.DBP, it->blit.DBW, it->blit.DPSM, r[0], r[1]);
		/* Over the target, in a format that shares its bits */
		if (!(transfer_end >= TEX0.TBP0 && transfer_start <= rect_end && gs_util_has_compatible_bits(it->blit.DPSM, TEX0.PSM)))
			continue;

		transfer_rect(e, it, r, TEX0, newrect, dst, targetr);
		if (rect_empty(ee))
			memcpy(ee, targetr, sizeof(ee));
		else
			rect_set(ee, imin(ee[0], targetr[0]), imin(ee[1], targetr[1]), ee[2] > targetr[2] ? ee[2] : targetr[2],
				ee[3] > targetr[3] ? ee[3] : targetr[3]);

		/* (a partial write over an earlier clear is uploaded) */
		hw_clear = (hw_clear == HW_CLEAR_UNKNOWN ? it->zero_clear : (hw_clear == HW_CLEAR_YES && it->zero_clear)) ? HW_CLEAR_YES : HW_CLEAR_NO;

		/* A write over all of it: none earlier counts. */
		if (it->blit.DBP <= TEX0.TBP0 && transfer_end >= rect_end)
		{
			/* (RT and Z cleared at once: only this target's) */
			if (it->blit.DBP == TEX0.TBP0 && transfer_end == rect_end)
				gs_array_erase(e->transfers, n);
			break;
		}

		rect_isect(isect, ee, newrect);
		if (rect_eq(isect, newrect))
			break;
	}

	/* (Valkyrie Profile 2 dirties past what is valid, which does not count) */
	rect_isect(ee, ee, newrect);
	if (!rect_empty(ee))
	{
		const int* const save = preserve_target ? newrect : ee;
		if (hw_clear == HW_CLEAR_UNKNOWN)
			gs_tc_target_update_validity(dst, save, true);
		gs_tc_target_add_dirty(dst, save, TEX0.PSM, TEX0.TBW, rgba);
	}
	return hw_clear;
}

/* What of t, an older target dst overlaps, goes into dst; whether t is
 * done with (parked) */
typedef enum
{
	OVERLAP_KEEP,
	OVERLAP_PARK,
	OVERLAP_HALVED
} overlap_result;

static overlap_result take_overlap(const gs_tc_create_env* e, gs_tc_target* t, gs_tc_target* dst, bool is_frame,
	bool preload, bool preserve_target, const int draw_rect[4], gs_tc_source* src, int hw_clear)
{
	const u32 bw = dst->m_TEX0.TBW > 1u ? (u32)dst->m_TEX0.TBW : 1u;
	/* (a signed page distance, as the bit-fields promote, taken unsigned
	 * with the width) */
	const int diff = (int)t->m_base_block - (int)dst->m_base_block;
	const u32 t_end = gs_tc_surface_unwrapped_end((const gs_tc_surface*)t);
	const u32 dst_end = gs_tc_surface_unwrapped_end((const gs_tc_surface*)dst);
	const gs_int2 pg = gs_psm[t->m_TEX0.PSM].pgs;
	int rt_pages, overlapping_pages, overlapping_pages_height, dst_offset_height, texture_height, old_texture_height;
	int dst_offset_width, dst_offset_scaled_width, dst_offset_scaled_height, scaled[4], isect[4];

	/* Misaligned: a relocation, the old target dirty (local memory is
	 * favoured) goes. */
	if (((u32)(diff >> 5) % bw) != 0 && t->m_dirty.count != 0)
		return OVERLAP_PARK;

	/* The second half of a double buffer overwritten: the first half kept. */
	if (((((t_end + 1) - t->m_base_block) >> 1) + t->m_base_block) == dst->m_base_block)
	{
		int v[4];
		gs_v4i_storeu(v, t->m_valid);
		v[3] /= 2;
		gs_tc_target_resize_validity(t, v);
		return OVERLAP_HALVED;
	}
	/* Behind it and engulfing it: dst shrunk to grow in the draw. */
	if (!(dst->m_base_block < t->m_base_block && (dst_end + 1) > t->m_base_block))
		return OVERLAP_KEEP;

	rt_pages = (int)(((t_end + 1) - t->m_base_block) >> 5);
	overlapping_pages = imin(rt_pages, (int)((dst_end + 1) - t->m_base_block) >> 5);
	overlapping_pages_height = (int)((((u32)overlapping_pages + (bw - 1)) / bw) * (u32)pg.y);
	if (overlapping_pages_height == 0)
		return OVERLAP_KEEP;
	if ((u32)overlapping_pages % bw)
	{
		/* The widths differ: the old target's pages to where the new width
		 * puts them, page for page, and the old target gone. Not into a
		 * display target, which spans the buffers drawn inside it. */
		if (is_frame || (src && src->m_target && src->m_from_target == t))
			return OVERLAP_KEEP;
		if (!gs_tc_copy_target_pages_into(t, dst, draw_rect, hw_clear == HW_CLEAR_UNKNOWN && (preserve_target || preload)))
			return OVERLAP_KEEP;
		return OVERLAP_PARK;
	}

	dst_offset_height = (int)(((u32)(diff >> 5) / bw) * (u32)pg.y);
	{
		int tv[4], dv[4], texture_width;
		gs_v4i_storeu(tv, t->m_valid);
		gs_v4i_storeu(dv, dst->m_valid);
		/* the old target's rows, for the copy; the texture grown to them
		 * and to dst's own valid area, which may reach further, in both
		 * directions (PCSX2/pcsx2 ea17ec7: it grew to the old rows only,
		 * and never wider) */
		old_texture_height = dst->m_TEX0.TBW == t->m_TEX0.TBW ? dst_offset_height + tv[3] : dst_offset_height + overlapping_pages_height;
		texture_height = imax(dv[3], old_texture_height);
		texture_width = imax(dv[2], dst->m_TEX0.TBW == t->m_TEX0.TBW ? imax(dst->m_unscaled_size.x, t->m_unscaled_size.x) : dst->m_unscaled_size.x);

		if ((texture_height > dst->m_unscaled_size.y || texture_width > dst->m_unscaled_size.x)
			&& !gs_tc_target_resize_texture_ex(dst, texture_width, texture_height, true))
		{
			/* Out of VRAM, likely: the CPU does it, a later preload grows it. */
			log_cb(RETRO_LOG_WARN, "Failed to resize target on preload? Draw %d\n", gs_state_n);
			return OVERLAP_KEEP;
		}

		dst_offset_width = (int)(((u32)(diff >> 5) % bw) * (u32)pg.x);
		dst_offset_scaled_width = (int)((float)dst_offset_width * dst->m_scale);
		dst_offset_scaled_height = (int)((float)dst_offset_height * dst->m_scale);
		rect_set(scaled, tv[0], dst_offset_height, tv[2], texture_height);
	}
	rect_isect(isect, scaled, draw_rect);

	if (((hw_clear == HW_CLEAR_UNKNOWN && (preserve_target || preload)) || rect_empty(isect)) && dst->m_scale == t->m_scale)
	{
		const gs_texture* const tt = tex_of(t);
		const gs_texture* const dt = tex_of(dst);
		int copy_width = (tt->m_size.x > dt->m_size.x ? dt->m_size.x : tt->m_size.x) - dst_offset_scaled_width;
		int copy_height = (int)((float)(old_texture_height - dst_offset_height) * t->m_scale);

		/* the dirty rects in first */
		e->update(e->ctx, t);
		e->update(e->ctx, dst);

		/* (too small, which should not be) */
		if (copy_width < 0)
			copy_width = 0;
		if (!t->m_valid_rgb || !(t->m_valid_alpha_high || t->m_valid_alpha_low) || t->m_scale != dst->m_scale)
		{
			const gs_texture* const s = tex_of(t);
			gs_rectf sr, dr;
			sr.x = 0.0f / (float)s->m_size.x;
			sr.y = 0.0f / (float)s->m_size.y;
			sr.z = (float)copy_width / (float)s->m_size.x;
			sr.w = (float)copy_height / (float)s->m_size.y;
			dr.x = (float)dst_offset_scaled_width;
			dr.y = (float)dst_offset_scaled_height;
			dr.z = (float)(dst_offset_scaled_width + copy_width);
			dr.w = (float)(dst_offset_scaled_height + copy_height);
			g_gs_device_c->m_ops->stretch_rect_mask(g_gs_device_c, tex_of(t), &sr, tex_of(dst), &dr, t->m_valid_rgb,
				t->m_valid_rgb, t->m_valid_rgb, t->m_valid_alpha_high || t->m_valid_alpha_low, GS_SHADER_CONVERT_COPY);
		}
		else
		{
			gs_recti r;
			const float dw = (float)dst->m_unscaled_size.x * dst->m_scale;
			const float dh = (float)dst->m_unscaled_size.y * dst->m_scale;
			if ((float)(copy_width + dst_offset_scaled_width) > dw || (float)(copy_height + dst_offset_scaled_height) > dh)
			{
				copy_width = imin(copy_width, (int)(dw - (float)dst_offset_scaled_width));
				copy_height = imin(copy_height, (int)(dh - (float)dst_offset_scaled_height));
			}
			r.x = 0;
			r.y = 0;
			r.z = copy_width;
			r.w = copy_height;
			g_gs_device_c->m_ops->copy_rect(g_gs_device_c, tex_of(t), tex_of(dst), &r, (u32)dst_offset_scaled_width,
				(u32)dst_offset_scaled_height);
		}
	}

	/* A source on the old target follows it into the new one. */
	if (src && src->m_target && src->m_from_target == t)
	{
		src->m_from_target = dst;
		src->m_texture = dst->m_texture;
		gs_tc_region_set_y(&src->m_region, gs_tc_region_min_y(src->m_region) + dst_offset_height,
			gs_tc_region_max_y(src->m_region) + dst_offset_height);
		gs_tc_region_set_x(&src->m_region, gs_tc_region_min_x(src->m_region) + dst_offset_width,
			gs_tc_region_max_x(src->m_region) + dst_offset_width);
	}

	/* The pages past the new target stay in local memory for a read. */
	return OVERLAP_PARK;
}

bool gs_tc_preload_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	bool is_frame, bool preload, bool preserve_target, const int draw_rect[4], gs_tc_target* dst, gs_tc_source* src)
{
	/* New targets, in theory, hold what local memory holds. In practice,
	 * the cache drops targets it should not (a write to alpha over valid
	 * colour), and local memory has what they had. */
	const gs_psm_attr* const psm_s = &gs_psm[TEX0.PSM];
	const bool supported_fmt = !e->no_depth || psm_s->depth == 0;
	const bool valid_draw_size = TEX0.TBW > 0 || (psm_s->pgs.x >= size[0] && psm_s->pgs.y >= size[1]);
	const gs_tc_drop_env* const de = e->life->drop_env;
	int hw_clear = HW_CLEAR_UNKNOWN, type;

	if (dst->m_block_shift == 15 && dst->m_base_block >= GS_MAX_BLOCKS && valid_draw_size && supported_fmt)
	{
		int newrect[4], valid[4];
		RGBAMask rgba;
		/* Transfer records carry hardware-width addresses. They cannot
		 * seed an upper-bank target. Restore its actual backing;
		 * later dirty uploads use the memory-aware texture reader. */
		rect_set(newrect, 0, 0, size[0], size[1]);
		rect_set(valid, 0, 0, valid_size[0], valid_size[1]);
		gs_tc_target_update_validity(dst, valid, true);
		gs_tc_take_restored_pages(e->rb, dst->m_base_block, TEX0.TBW, TEX0.PSM, newrect);
		rgba._u32 = gs_util_channel_mask(TEX0.PSM);
		gs_tc_target_add_dirty(dst, newrect, TEX0.PSM, TEX0.TBW, rgba);
		return false;
	}

	if (valid_draw_size && supported_fmt)
	{
		int newrect[4], valid[4], dv[4];
		u32 rect_end;
		RGBAMask rgba;

		rect_set(newrect, 0, 0, size[0], size[1]);
		rect_end = gs_psm_end_block_unwrapped(TEX0.TBP0, TEX0.TBW, TEX0.PSM, size[0], size[1]);
		rgba._u32 = gs_util_channel_mask(TEX0.PSM);
		rect_set(valid, 0, 0, valid_size[0], valid_size[1]);
		gs_tc_target_update_validity(dst, valid, true);

		/* Over pages a savestate restored, local memory is what the GPU
		 * had: the target starts from it. */
		if (gs_tc_take_restored_pages(e->rb, TEX0.TBP0, TEX0.TBW, TEX0.PSM, newrect))
			preload = true;

		if (!is_frame && !preload && !(src && src->m_base_block == dst->m_base_block))
		{
			gs_v4i_storeu(dv, dst->m_valid);
			if ((preserve_target || !rect_eq(draw_rect, dv)) && e->transfers->count > 0)
				hw_clear = preload_uploads(e, TEX0, newrect, rect_end, preserve_target, dst, rgba);
		}
		else
		{
			if (e->transfers->count > 0)
			{
				const gs_upload_queue* const last = &GS_ARRAY_ITEMS(e->transfers, gs_upload_queue)[e->transfers->count - 1];
				if (last->zero_clear && last->blit.DBP == TEX0.TBP0 && last->blit.DBW == TEX0.TBW)
				{
					hw_clear = HW_CLEAR_YES;
					e->transfers->count--;
				}
			}
			/* (not valid: no telling this is the data wanted) */
			gs_tc_target_add_dirty(dst, newrect, TEX0.PSM, TEX0.TBW, rgba);
		}
	}

	/* No channel writes to depth targets, and DirectX copies no part of
	 * one. */
	if (psm_s->depth != 0)
		return hw_clear == HW_CLEAR_YES;

	for (type = 0; type < 2; type++)
	{
		gs_fast_list* const l = de->lists[type];
		u16 i = gs_fast_list_first(l);
		while (i)
		{
			gs_tc_target* const t = TC_ITEM(l, i);
			const u16 next = gs_fast_list_next(l, i);
			int dvalid[4];
			overlap_result r;

			gs_v4i_storeu(dvalid, dst->m_valid);
			if (dst == t || t->m_TEX0.PSM != dst->m_TEX0.PSM ||
				!gs_tc_surface_overlaps((const gs_tc_surface*)t, dst->m_base_block, dst->m_TEX0.TBW, dst->m_TEX0.PSM, dvalid))
			{
				i = next;
				continue;
			}
			r = take_overlap(e, t, dst, is_frame, preload, preserve_target, draw_rect, src, hw_clear);
			if (r == OVERLAP_HALVED)
				return hw_clear == HW_CLEAR_YES;
			if (r == OVERLAP_PARK)
			{
				/* (what it drew stays in local memory for a read) */
				gs_tc_park_target(e->life->park, e->life->drop, t, de);
				gs_fast_list_erase(l, i);
			}
			i = next;
		}
	}
	return hw_clear == HW_CLEAR_YES;
}

static gs_tc_target* tc_new_target_at(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src, u32 physical_bp, u32 bytes)
{
	gs_tc_target* dst;
	bool was_clear;

	/* (no garbage targets, PCRTC's mostly) */
	if (!(0 < size[0] && 0 < size[1]))
		return NULL;

	dst = gs_tc_target_create_at(e->life, TEX0, size[0], size[1], scale, type, true, physical_bp, bytes);
	if (!dst)
		return NULL;

	was_clear = gs_tc_preload_target(e, TEX0, size, valid_size, is_frame, preload, preserve_target, draw_rect, dst, src);

	dst->m_is_frame = is_frame;
	dst->m_used |= used;

	if (!is_frame)
	{
		const int bpp = (int)gs_psm[TEX0.PSM].trbpp;
		const u32 mask = gs_psm[TEX0.PSM].fmsk;
		gs_fast_list* const rev = e->life->drop_env->lists[1 - type];
		u16 j;

		/* (not strictly, with RGB masked; then it is no texture) */
		dst->m_valid_rgb = true;

		/* A target of the other kind there without valid RGB matches it. */
		for (j = gs_fast_list_first(rev); j; j = gs_fast_list_next(rev, j))
		{
			gs_tc_target* const r = TC_ITEM(rev, j);
			if (r->m_base_block == dst->m_base_block && gs_psm[r->m_TEX0.PSM].bpp == gs_psm[dst->m_TEX0.PSM].bpp)
			{
				if (!r->m_valid_rgb)
					r->m_was_dst_matched = true;
				break;
			}
		}

		/* Alpha masked and preloaded is valid, or a texture of valid RGB
		 * would not read all of it. */
		if (((fbmask & 0xFF000000u) & mask) != (mask & 0xFF000000u) && bpp != 24)
		{
			dst->m_valid_alpha_high = ((~(fbmask & mask) & 0xf0000000u) & mask) != 0;
			dst->m_valid_alpha_low = ((~(fbmask & mask) & 0x0f000000u) & mask) != 0;
			if (bpp == 16)
				dst->m_valid_alpha_low = dst->m_valid_alpha_high;
		}
		else if ((gs_dirty_channels(dst->m_dirty.items, dst->m_dirty.count) & 0x8) && bpp != 24)
		{
			if (!preload || was_clear)
			{
				dst->m_valid_alpha_high = true;
				dst->m_valid_alpha_low = true;
			}
			else
			{
				const gs_upload_queue* const q = GS_ARRAY_ITEMS(e->transfers, gs_upload_queue);
				const int start_transfer = gs_state_transfer_n;
				const u32 tex_end = gs_psm_end_block_unwrapped(TEX0.TBP0, TEX0.TBW, TEX0.PSM, size[0], size[1]);
				u32 n;
				for (n = (u32)e->transfers->count; n-- > 0;)
				{
					const gs_upload_queue* const it = &q[n];
					int r[4];
					u32 transfer_end;
					gs_v4i_storeu(r, it->rect);
					transfer_end = gs_psm_end_block_unwrapped(it->blit.DBP, it->blit.DBW, it->blit.DPSM, r[2], r[3]);
					/* At it, sharing its bits, its width or a whole-width
					 * write past it */
					if (TEX0.TBP0 == it->blit.DBP && gs_util_has_compatible_bits(it->blit.DPSM, TEX0.PSM) &&
						(it->blit.DBW == dst->m_TEX0.TBW || (transfer_end >= tex_end && (int)(it->blit.DBW * 64) == r[2])))
					{
						dst->m_valid_alpha_high = it->blit.DPSM != PSMT4HL;
						dst->m_valid_alpha_low = it->blit.DPSM != PSMT4HH;
						break;
					}
					if ((start_transfer - it->draw) > 100)
						break;
				}
			}
		}
		if (was_clear)
			dst->m_dirty.count = 0;
	}

	dst->readbacks_since_draw = 0;
	dst->m_last_draw = gs_state_n;

	/* Scaled, with what it holds already (pages of an older target) along;
	 * not past an alpha of 0x80, which does not scale. */
	if (dst->m_dirty.count == 0 && gs_psm[TEX0.PSM].depth == 0 && (gs_util_channel_mask(TEX0.PSM) & 0x8) && dst->m_alpha_max <= 128)
		gs_tc_target_rt_alpha(dst, true);
	else
		dst->m_last_draw += 1; /* (decorrected at the next draw, preloaded or not) */
	return dst;
}

gs_tc_target* gs_tc_new_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src)
{
	return tc_new_target_at(e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target,
		draw_rect, src, TEX0.TBP0, VM_SIZE);
}

gs_tc_target* gs_tc_new_target_at(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], const int valid_size[2],
	float scale, int type, bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_target, const int draw_rect[4],
	gs_tc_source* src, u32 bp, u32 bytes)
{
	if (!gs_tc_surface_address_valid(&TEX0, bp, bytes))
		return NULL;
	return tc_new_target_at(e, TEX0, size, valid_size, scale, type, used, fbmask, is_frame, preload, preserve_target,
		draw_rect, src, bp, bytes);
}

gs_tc_target* gs_tc_lookup_display_target(const gs_tc_create_env* e, GIFRegTEX0 TEX0, const int size[2], float scale,
	bool is_feedback, bool preload)
{
	static const int none[4] = {0, 0, 0, 0};
	gs_tc_target* const t = e->lookup_display(e->ctx, TEX0, size, scale);
	if (t)
		return t;
	/* None: one made if the frame was uploaded. */
	if (!is_feedback && !gs_tc_display_uploaded(e->transfers, TEX0, size[0], size[1]))
		return NULL;
	if (e->rb && e->rb->mem && e->rb->mem->m_vm_bytes == 2u * VM_SIZE)
		return gs_tc_new_target_at(e, TEX0, size, size, scale, GS_TC_RENDER_TARGET, true, 0, true, preload, true, none, NULL,
			TEX0.TBP0, 2u * VM_SIZE);
	return gs_tc_new_target(e, TEX0, size, size, scale, GS_TC_RENDER_TARGET, true, 0, true, preload, true, none, NULL);
}
