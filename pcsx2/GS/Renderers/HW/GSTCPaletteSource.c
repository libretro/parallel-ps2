/* See GSTCPaletteSource.h. C89. */
#include "GSTCPaletteSource.h"
#include "GSTCTargetOps.h"
#include "../../GSOptionEnums.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

float gs_tc_native_sample(const gs_tc_target* t, int half_pixel_offset)
{
	const bool shifted = half_pixel_offset == GS_HPO_NATIVE || (half_pixel_offset == GS_HPO_NORMAL && t->m_half_pixel_shift);
	return (t->m_scale != 1.0f && shifted) ? t->m_scale * 0.5f : 0.5f;
}

/* Where in t's layout the palette at CBP starts, of size: that block's
 * page on t's page grid, its place in the page by its number, and the
 * palette's blocks there one after another, or the GPU copy would read
 * other memory. False when it is not so laid out. */
static bool tc_palette_in(const gs_tc_target* t, u32 CBP, const int size[2], int off[2])
{
	const gs_psm_attr* const info = &gs_psm[t->m_TEX0.PSM];
	const u32 rel = CBP - t->m_base_block;
	const u32 page = rel >> 5;
	const u32 tbw = t->m_TEX0.TBW > 1u ? (u32)t->m_TEX0.TBW : 1u;
	u32 nblocks;
	int px = -1, py = 0, x, y;

	for (y = 0; y < info->pgs.y && px < 0; y += info->bs.y)
		for (x = 0; x < info->pgs.x; x += info->bs.x)
			if ((gs_swizzle_bn(&info->info, x, y, 0, 1) & 31) == (rel & 31))
			{
				px = x;
				py = y;
				break;
			}
	if (px < 0 || px + size[0] > info->pgs.x || py + size[1] > info->pgs.y)
		return false;
	nblocks = (u32)(((size[0] + info->bs.x - 1) / info->bs.x) * ((size[1] + info->bs.y - 1) / info->bs.y));
	for (y = py; y < py + size[1]; y += info->bs.y)
		for (x = px; x < px + size[0]; x += info->bs.x)
		{
			const u32 blk = gs_swizzle_bn(&info->info, x, y, 0, 1) & 31;
			if (blk < (rel & 31) || blk >= (rel & 31) + nblocks)
				return false;
		}
	off[0] = (int)(page % tbw) * info->pgs.x + px;
	off[1] = (int)(page / tbw) * info->pgs.y + py;
	return true;
}

static void tc_get(int out[4], gs_vec4i v) { gs_v4i_storeu(out, v); }
static int tc_min(int a, int b) { return a < b ? a : b; }
static int tc_max(int a, int b) { return a > b ? a : b; }
/* rintersect(b) not empty: clamped into b, empty or not alike */
static bool tc_meets(const int a[4], const int b[4])
{
	return tc_max(a[0], b[0]) < tc_min(a[2], b[2]) && tc_max(a[1], b[1]) < tc_min(a[3], b[3]);
}

gs_tc_target* gs_tc_lookup_palette_target(gs_fast_list* rts, u32 CBP, u32 CPSM, u32 CBW, const int size[2],
	int half_pixel_offset, int offset[2], float* scale, float* sample)
{
	/* The palette is read from the target holding its blocks: one at CBP
	 * first, then one containing it. The target must hold the palette's
	 * area (its valid rect) with nothing the EE wrote since (its dirty
	 * rects), and have drawn some of it since local memory last took its
	 * data: where it did not, local memory holds the palette exactly and
	 * the target only an upscaled copy, so the CPU palette stands. */
	int pass;
	for (pass = 0; pass < 2; pass++)
	{
		u16 i;
		for (i = gs_fast_list_first(rts); i; i = gs_fast_list_next(rts, i))
		{
			gs_tc_target* const t = *(gs_tc_target**)gs_fast_list_data(rts, i);
			int off[2], rc[4], v[4], cut[4];
			size_t d;
			bool dirty = false;

			if (!t->m_used)
				continue;
			if (pass == 0)
			{
				if (t->m_base_block != CBP || t->m_TEX0.PSM != CPSM || (CBW != 0 && t->m_TEX0.TBW != CBW))
					continue;
				off[0] = off[1] = 0;
			}
			/* Through the target's texture, laid out as the target is; a
			 * target past the end of memory wraps, its end block below its
			 * base, so the palette is in it up to its unwrapped end. */
			else if (!(t->m_base_block < CBP && gs_tc_surface_unwrapped_end((const gs_tc_surface*)t) >= CBP)
				|| !gs_util_has_same_swizzle_bits(CPSM, t->m_TEX0.PSM) || !tc_palette_in(t, CBP, size, off))
				continue;

			rc[0] = off[0];
			rc[1] = off[1];
			rc[2] = off[0] + size[0];
			rc[3] = off[1] + size[1];
			tc_get(v, t->m_valid);
			cut[0] = tc_min(tc_max(v[0], rc[0]), rc[2]);
			cut[1] = tc_min(tc_max(v[1], rc[1]), rc[3]);
			cut[2] = tc_min(tc_max(v[2], rc[0]), rc[2]);
			cut[3] = tc_min(tc_max(v[3], rc[1]), rc[3]);
			if (cut[0] != rc[0] || cut[1] != rc[1] || cut[2] != rc[2] || cut[3] != rc[3])
				continue;
			tc_get(v, t->m_drawn_since_read);
			if (!tc_meets(v, rc))
				continue;
			for (d = 0; d < t->m_dirty.count && !dirty; d++)
			{
				tc_get(v, gs_dirty_rect_get(&t->m_dirty.items[d], t->m_TEX0.PSM, 0));
				dirty = tc_meets(v, rc);
			}
			if (dirty)
				continue;

			offset[0] = off[0];
			offset[1] = off[1];
			*scale = t->m_scale;
			*sample = gs_tc_native_sample(t, half_pixel_offset);
			gs_tc_target_rt_alpha(t, false);
			return t;
		}
	}
	return NULL;
}

void gs_tc_source_attach_palette(gs_tc_source* s, gs_tc_palette_map* map, const u32* clut, u16 pal, bool need_gs_texture,
	bool update_alpha_minmax)
{
	if (s->m_palette_obj)
		gs_tc_palette_release(s->m_palette_obj);
	s->m_palette_obj = gs_tc_palette_map_lookup(map, clut, pal, need_gs_texture);
	s->m_palette = need_gs_texture ? s->m_palette_obj->m_tex_palette : NULL;
	if (!update_alpha_minmax)
		return;
	s->m_alpha_minmax = s->m_palette_obj->m_alpha_minmax;
	s->m_valid_alpha_minmax = true;
	/* (unlikely, but the target's alpha known narrows the palette's) */
	if (s->m_TEX0.PSM == PSMT8H && s->m_from_target
		&& (s->m_from_target->m_valid_alpha_low || s->m_from_target->m_valid_alpha_high))
		s->m_alpha_minmax = gs_tc_palette_alpha_range(s->m_palette_obj, (u8)s->m_from_target->m_alpha_min,
			(u8)s->m_from_target->m_alpha_max);
}

void gs_tc_source_attach_gpu_clut(gs_tc_source* s, GS_TC_TEX* gpu_clut)
{
	if (s->m_palette_obj)
		gs_tc_palette_release(s->m_palette_obj);
	s->m_palette_obj = NULL;
	s->m_palette = gpu_clut;
	/* (unknown) */
	s->m_valid_alpha_minmax = false;
	s->m_alpha_minmax.min = 0;
	s->m_alpha_minmax.max = 255;
}
