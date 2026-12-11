/* See GSTCRelayout.h. C89. */
#include <string.h>

#include "GSTCRelayout.h"
#include "GSTCTargets.h"
#include "GSTCTargetOps.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_vector.h"

static u64* s_memory;
static gs_fast_list* s_heights;

void gs_tc_relayout_bind(u64* target_memory, gs_fast_list* heights)
{
	s_memory = target_memory;
	s_heights = heights;
}

/* --- small things --- */

static gs_texture* tc_tex(GS_TC_TEX* t) { return (gs_texture*)t; }
static int tc_min(int a, int b) { return a < b ? a : b; }
static int tc_max(int a, int b) { return a > b ? a : b; }
static void tc_set(int r[4], int x, int y, int z, int w) { r[0] = x; r[1] = y; r[2] = z; r[3] = w; }
static bool tc_rempty(const int r[4]) { return !(r[0] < r[2] && r[1] < r[3]); }
static bool tc_req(const int a[4], const int b[4]) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3]; }

/* GSVector4i::rintersect: each edge clamped into b */
static void tc_isect(int out[4], const int a[4], const int b[4])
{
	out[0] = tc_min(tc_max(a[0], b[0]), b[2]);
	out[1] = tc_min(tc_max(a[1], b[1]), b[3]);
	out[2] = tc_min(tc_max(a[2], b[0]), b[2]);
	out[3] = tc_min(tc_max(a[3], b[1]), b[3]);
}

static void tc_get(int out[4], gs_vec4i v) { gs_v4i_storeu(out, v); }
static gs_vec4i tc_v(const int r[4]) { return gs_v4i_set4(r[0], r[1], r[2], r[3]); }
static bool tc_is_depth(const gs_texture* t) { return t->m_type == GS_TEXTYPE_DEPTH_STENCIL; }
static u64 tc_bytes(const gs_texture* t)
{
	return (u64)((u32)t->m_size.x * (u32)t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1u : 4u));
}

static void tc_copy(gs_texture* s, gs_texture* d, const int r[4], u32 x, u32 y)
{
	gs_recti rc;
	rc.x = r[0];
	rc.y = r[1];
	rc.z = r[2];
	rc.w = r[3];
	g_gs_device_c->m_ops->copy_rect(g_gs_device_c, s, d, &rc, x, y);
}

static void tc_stretch(gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr, int shader, bool linear)
{
	g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, s, sr, d, dr, shader, linear);
}

static void tc_clear_colour(gs_texture* t, u32 c)
{
	t->m_state = GS_TEXSTATE_CLEARED;
	t->m_clear_value.color = c;
}

static void tc_clear_depth(gs_texture* t, float d)
{
	t->m_state = GS_TEXSTATE_CLEARED;
	t->m_clear_value.depth = d;
}

/* The old texture's bytes in the count become the new one's */
static void tc_swap_memory(const gs_texture* old, const gs_texture* tex)
{
	*s_memory = (*s_memory - tc_bytes(old)) + tc_bytes(tex);
}

static void tc_remember_size(const gs_tc_target* t, u32 bp, u32 bw, u32 psm, int w, int h)
{
	int size[2];
	(void)t;
	if (t->m_block_shift == 15)
		gs_tc_target_size_at(s_heights, bp, bw, psm, w, h, true, size);
	else
		gs_tc_target_size(s_heights, bp, bw, psm, w, h, true, size);
}

static void tc_dirty(gs_tc_target* t, int x, int y, int z, int w, u32 rgba)
{
	int r[4];
	RGBAMask m;
	tc_set(r, x, y, z, w);
	m._u32 = rgba;
	gs_tc_target_add_dirty(t, r, t->m_TEX0.PSM, t->m_TEX0.TBW, m);
}

/* --- a texture at another size --- */

bool gs_tc_target_resize_texture_ex(gs_tc_target* t, int new_unscaled_width, int new_unscaled_height, bool recycle_old)
{
	gs_texture* const old = tc_tex(t->m_texture);
	gs_texture* tex;
	int new_size[2];
	bool clear;

	if (t->m_unscaled_size.x == new_unscaled_width && t->m_unscaled_size.y == new_unscaled_height)
		return true;
	gs_tc_scale_size(new_size, new_unscaled_width, new_unscaled_height, t->m_scale);
	clear = new_size[0] > old->m_size.x || new_size[1] > old->m_size.y;
	tex = tc_is_depth(old) ?
		gs_device_create_depth_stencil(g_gs_device_c, new_size[0], new_size[1], old->m_format, clear) :
		gs_device_create_render_target(g_gs_device_c, new_size[0], new_size[1], old->m_format, clear);
	if (!tex)
		return false;

	/* (copied only once written) */
	if (old->m_state == GS_TEXSTATE_DIRTY)
	{
		int rc[4];
		tc_set(rc, 0, 0, tc_min(old->m_size.x, new_size[0]), tc_min(old->m_size.y, new_size[1]));
		if (tc_is_depth(tex))
		{
			/* depth as a full quad: no partial depth copies */
			gs_rectf sr, dr;
			sr.x = sr.y = 0.0f;
			sr.z = sr.w = 1.0f;
			dr.x = (float)rc[0];
			dr.y = (float)rc[1];
			dr.z = (float)rc[2];
			dr.w = (float)rc[3];
			tc_stretch(old, &sr, tex, &dr, GS_SHADER_CONVERT_DEPTH_COPY, false);
		}
		else
			tc_copy(old, tex, rc, 0, 0);
	}
	else if (old->m_state == GS_TEXSTATE_CLEARED)
	{
		if (tex->m_type != GS_TEXTYPE_DEPTH_STENCIL)
			tc_clear_colour(tex, old->m_clear_value.color);
		else
			tc_clear_depth(tex, old->m_clear_value.depth);
	}
	else
		tex->m_state = GS_TEXSTATE_INVALIDATED;

	tc_swap_memory(old, tex);
	if (recycle_old)
		gs_device_recycle(g_gs_device_c, old);
	else
		old->m_ops->free(old);
	t->m_texture = (GS_TC_TEX*)tex;
	t->m_unscaled_size.x = new_unscaled_width;
	t->m_unscaled_size.y = new_unscaled_height;
	return true;
}

bool gs_tc_target_resize_texture(gs_tc_target* t, int new_unscaled_width, int new_unscaled_height)
{
	return gs_tc_target_resize_texture_ex(t, new_unscaled_width, new_unscaled_height, true);
}

/* --- a target grown --- */

void gs_tc_resize_target(gs_tc_target* t, const int rect[4], u32 tbp, u32 psm, u32 tbw)
{
	int v[4], d[2], nv[4];
	u32 rgba;

	tc_get(v, t->m_valid);
	/* the valid area short of the texture: no point growing it */
	if (v[2] < t->m_unscaled_size.x || v[3] < t->m_unscaled_size.y)
		return;
	d[0] = tc_max(0, rect[2] - v[2]);
	d[1] = tc_max(0, rect[3] - v[3]);
	/* (a row of one is bilinear's reach past the texture) */
	if (d[0] <= 1 && d[1] <= 1)
		return;
	rgba = gs_util_channel_mask(t->m_TEX0.PSM);
	tc_dirty(t, v[0], v[3], v[2] + d[0], v[3] + d[1], rgba);
	tc_dirty(t, v[2], v[1], v[2] + d[0], v[3], rgba);
	tc_set(nv, v[0], v[1], v[2] + d[0], v[3] + d[1]);
	/* (edges grown by bilinear reads of a target that is the draw's own
	 * would make bad valid rects) */
	gs_tc_target_update_validity(t, nv, d[0] > 2 || d[1] > 2);
	tc_remember_size(t, tbp, tbw, psm, nv[2], nv[3]);
	gs_tc_target_resize_texture(t, tc_max(t->m_unscaled_size.x, nv[2]), tc_max(t->m_unscaled_size.y, nv[3]));
}

bool gs_tc_widen_target(gs_tc_target* t, int new_width)
{
	const int old_width = t->m_unscaled_size.x;
	const int height = t->m_unscaled_size.y;
	const int max_width = (int)((t->m_TEX0.TBW > 1u ? (u32)t->m_TEX0.TBW : 1u) * (u32)gs_psm[t->m_TEX0.PSM].pgs.x);
	int r[4];

	if (new_width <= old_width)
		return true;
	if (new_width > max_width || !t->m_texture)
		return false;
	/* (sources made from it share the texture the resize recycles) */
	gs_tc_invalidate_sources_from_target(t);
	if (!gs_tc_target_resize_texture(t, new_width, height))
		return false;
	tc_dirty(t, old_width, 0, new_width, height, gs_util_channel_mask(t->m_TEX0.PSM));
	tc_set(r, old_width, 0, new_width, height);
	gs_tc_target_update_validity(t, r, true);
	tc_remember_size(t, t->m_base_block, t->m_TEX0.TBW, t->m_TEX0.PSM, new_width, height);
	return true;
}

/* --- pages one target takes from another --- */

/* The pages of t that the new target dst takes, copied into dst page for
 * page: the two are laid out at different widths, or t spans part of a
 * row of dst, so each page of t goes to where dst's width puts it, as
 * local memory would have it. Pages past dst's texture are left to t.
 * Unless the draw keeps what is under it, a page the draw covers is not
 * copied: the draw writes it. 32-bit colour targets at one scale only. */
bool gs_tc_copy_target_pages_into(gs_tc_target* t, gs_tc_target* dst, const int draw_rect[4], bool keep_under_draw)
{
	const gs_int2 pgs = gs_psm[t->m_TEX0.PSM].pgs;
	const u32 src_tbw = t->m_TEX0.TBW > 1u ? (u32)t->m_TEX0.TBW : 1u;
	const u32 dst_tbw = dst->m_TEX0.TBW > 1u ? (u32)dst->m_TEX0.TBW : 1u;
	const float scale = t->m_scale;
	const bool t_alpha = t->m_valid_alpha_low || t->m_valid_alpha_high;
	const bool whole = t->m_valid_rgb && t_alpha;
	int taken[4], t_valid[4], dst_size[4];
	u32 rows, pages, rel0, p;
	int pass;

	if (!t->m_texture || !dst->m_texture || t->m_scale != dst->m_scale || t->m_TEX0.PSM != dst->m_TEX0.PSM
		|| gs_psm[t->m_TEX0.PSM].bpp != 32 || tc_is_depth(tc_tex(t->m_texture))
		|| t->m_base_block < dst->m_base_block || ((t->m_base_block - dst->m_base_block) & (GS_BLOCKS_PER_PAGE - 1)))
		return false;

	/* A channel t holds that dst has not drawn: dst's other pages take
	 * local memory's, as a target preloaded has them, and the channel is
	 * dst's from here, so a read of it finds t's pages in dst. */
	{
		const bool dst_alpha = dst->m_valid_alpha_low || dst->m_valid_alpha_high;
		const u32 rgba = ((t->m_valid_rgb && !dst->m_valid_rgb) ? 0x7u : 0u) | ((t_alpha && !dst_alpha) ? 0x8u : 0u);
		if (rgba)
		{
			int dv[4];
			RGBAMask m;
			tc_get(dv, dst->m_valid);
			m._u32 = rgba;
			gs_tc_target_add_dirty(dst, dv, dst->m_TEX0.PSM, dst->m_TEX0.TBW, m);
			if (rgba & 0x7u)
				dst->m_valid_rgb = true;
			if (rgba & 0x8u)
			{
				dst->m_valid_alpha_low = true;
				dst->m_valid_alpha_high = true;
			}
		}
	}
	tc_set(taken, 0, 0, 0, 0);
	tc_get(t_valid, t->m_valid);
	tc_set(dst_size, 0, 0, dst->m_unscaled_size.x, dst->m_unscaled_size.y);
	rows = (u32)((t->m_unscaled_size.y + pgs.y - 1) / pgs.y);
	pages = rows * src_tbw;
	rel0 = (t->m_base_block - dst->m_base_block) >> 5;
	/* The first pass finds the pages dst takes; the second copies them,
	 * once dst is valid over them: a page past what dst drew is dst's
	 * from here, read back with it, so what dst's validity grows over
	 * besides is local memory's first. */
	for (pass = 0; pass < 2; pass++)
	{
		if (pass == 1)
		{
			int dv[4], cut[4];
			tc_get(dv, dst->m_valid);
			tc_isect(cut, dv, taken);
			if (!tc_rempty(taken) && !tc_req(cut, taken))
			{
				int nv[4];
				gs_tc_target_update_validity(dst, taken, true);
				tc_get(nv, dst->m_valid);
				if (nv[2] > dv[2])
					tc_dirty(dst, dv[2], nv[1], nv[2], nv[3], 0xFu);
				if (nv[3] > dv[3])
					tc_dirty(dst, nv[0], dv[3], dv[2], nv[3], 0xFu);
			}
			/* Read back with what dst drew: local memory gets them from
			 * dst, as t's they are no longer. */
			if (!tc_rempty(taken))
				gs_tc_target_update_drawn(dst, taken, true);
			gs_tc_target_apply_dirty(t);
			gs_tc_target_apply_dirty(dst);
			/* The alpha dst may hold spans t's too: a blend by the alpha
			 * of a page copied in is not skipped for dst's alone being
			 * flat. */
			if (t_alpha)
			{
				dst->m_alpha_min = tc_min(dst->m_alpha_min, t->m_alpha_min);
				dst->m_alpha_max = tc_max(dst->m_alpha_max, t->m_alpha_max);
				dst->m_alpha_range |= t->m_alpha_range;
			}
			/* Both keep their alpha as the GS does, or the copy would carry
			 * one target's scaling into the other; as the GS does rather
			 * than scaled, which an alpha past 0x80 cannot be. */
			if (t->m_rt_alpha_scale)
				gs_tc_target_rt_alpha(t, false);
			if (dst->m_rt_alpha_scale)
				gs_tc_target_rt_alpha(dst, false);
		}
		for (p = 0; p < pages; p++)
		{
			const int sx = (int)(p % src_tbw) * pgs.x;
			const int sy = (int)(p / src_tbw) * pgs.y;
			const int dx = (int)((rel0 + p) % dst_tbw) * pgs.x;
			const int dy = (int)((rel0 + p) / dst_tbw) * pgs.y;
			int sr[4], dr[4], page[4], cut[4];

			tc_set(page, sx, sy, sx + pgs.x, sy + pgs.y);
			tc_isect(sr, page, t_valid);
			if (tc_rempty(sr) || sy >= t->m_unscaled_size.y || dx >= dst->m_unscaled_size.x || dy >= dst->m_unscaled_size.y)
				continue;
			tc_set(page, dx + (sr[0] - sx), dy + (sr[1] - sy), dx + (sr[2] - sx), dy + (sr[3] - sy));
			tc_isect(dr, page, dst_size);
			if (tc_rempty(dr))
				continue;
			if (!keep_under_draw)
			{
				tc_isect(cut, dr, draw_rect);
				if (!tc_rempty(cut))
					continue;
			}
			if (pass == 0)
			{
				if (tc_rempty(taken))
					memcpy(taken, dr, sizeof(taken));
				else
				{
					taken[0] = tc_min(taken[0], dr[0]);
					taken[1] = tc_min(taken[1], dr[1]);
					taken[2] = tc_max(taken[2], dr[2]);
					taken[3] = tc_max(taken[3], dr[3]);
				}
				continue;
			}
			sr[2] = sr[0] + (dr[2] - dr[0]);
			sr[3] = sr[1] + (dr[3] - dr[1]);
			if (whole)
			{
				int r[4];
				tc_set(r, (int)((float)sr[0] * scale), (int)((float)sr[1] * scale), (int)((float)sr[2] * scale),
					(int)((float)sr[3] * scale));
				tc_copy(tc_tex(t->m_texture), tc_tex(dst->m_texture), r, (u32)((float)dr[0] * scale),
					(u32)((float)dr[1] * scale));
			}
			else
			{
				const gs_texture* const st = tc_tex(t->m_texture);
				gs_rectf s, d;
				s.x = (float)sr[0] / (float)st->m_size.x;
				s.y = (float)sr[1] / (float)st->m_size.y;
				s.z = (float)sr[2] / (float)st->m_size.x;
				s.w = (float)sr[3] / (float)st->m_size.y;
				d.x = (float)dr[0] * scale;
				d.y = (float)dr[1] * scale;
				d.z = (float)dr[2] * scale;
				d.w = (float)dr[3] * scale;
				g_gs_device_c->m_ops->stretch_rect_mask(g_gs_device_c, tc_tex(t->m_texture), &s, tc_tex(dst->m_texture), &d,
					t->m_valid_rgb, t->m_valid_rgb, t->m_valid_rgb, t_alpha, GS_SHADER_CONVERT_COPY);
			}
		}
	}
	return true;
}

/* --- pages at another width --- */

/* A 32-bit colour target taken at another buffer width than the one it
 * is laid out at: its pages moved to where the new width puts them, as
 * local memory holds them, so what a draw at one width left in a page is
 * what a draw at the other finds there, as far down as max_height; pages
 * past it are left to local memory. Page-aligned targets only. */
bool gs_tc_relayout_target_width(gs_tc_target* t, u32 new_tbw, int max_height, GS_TC_TEX* from_tex, int shader)
{
	gs_texture* const from = tc_tex(from_tex);
	const gs_int2 pgs = gs_psm[t->m_TEX0.PSM].pgs;
	const u32 old_tbw = t->m_TEX0.TBW;
	const float scale = t->m_scale;
	gs_texture* old;
	gs_texture* tex;
	int new_unscaled[2], new_scaled[2], v[4];
	u32 rows_old, pages, rows_new, p, run;

	if (old_tbw == new_tbw || old_tbw == 0 || new_tbw == 0 || !t->m_texture || tc_is_depth(tc_tex(t->m_texture))
		|| gs_psm[t->m_TEX0.PSM].bpp != 32 || (t->m_base_block & (GS_BLOCKS_PER_PAGE - 1)))
		return false;

	gs_tc_target_apply_dirty(t);
	old = tc_tex(t->m_texture);
	rows_old = (u32)((t->m_unscaled_size.y + pgs.y - 1) / pgs.y);
	pages = rows_old * old_tbw;
	rows_new = (pages + new_tbw - 1) / new_tbw;
	if (max_height > 0 && rows_new > (u32)((max_height + pgs.y - 1) / pgs.y))
	{
		rows_new = (u32)((max_height + pgs.y - 1) / pgs.y);
		pages = rows_new * new_tbw;
	}
	new_unscaled[0] = (int)(new_tbw * (u32)pgs.x);
	new_unscaled[1] = (int)(rows_new * (u32)pgs.y);
	gs_tc_scale_size(new_scaled, new_unscaled[0], new_unscaled[1], scale);
	tex = gs_device_create_render_target(g_gs_device_c, new_scaled[0], new_scaled[1], old->m_format, false);
	if (!tex)
		return false;

	if (!from && old->m_state == GS_TEXSTATE_CLEARED)
		tc_clear_colour(tex, old->m_clear_value.color);
	else if (from || old->m_state == GS_TEXSTATE_DIRTY)
	{
		/* Pages next to each other at both widths go in one copy; from
		 * another texture in the old layout (a depth buffer's, say), each
		 * run is converted by the shader on its way. */
		const float fw = from ? (float)from->m_size.x : 1.0f;
		const float fh = from ? (float)from->m_size.y : 1.0f;
		for (p = 0; p < pages; p += run)
		{
			const u32 sx = (p % old_tbw) * (u32)pgs.x, sy = (p / old_tbw) * (u32)pgs.y;
			const u32 dx = (p % new_tbw) * (u32)pgs.x, dy = (p / new_tbw) * (u32)pgs.y;
			int sr[4];
			run = 1;
			while (p + run < pages && (p + run) % old_tbw != 0 && (p + run) % new_tbw != 0)
				run++;
			if ((int)sy >= t->m_unscaled_size.y || (from && (float)(sy + (u32)pgs.y) * scale > fh))
				continue;
			tc_set(sr, (int)((float)(int)sx * scale), (int)((float)(int)sy * scale),
				(int)((float)(int)(sx + run * (u32)pgs.x) * scale), (int)((float)(int)(sy + (u32)pgs.y) * scale));
			if (from)
			{
				gs_rectf s, d;
				s.x = (float)sr[0] / fw;
				s.y = (float)sr[1] / fh;
				s.z = (float)sr[2] / fw;
				s.w = (float)sr[3] / fh;
				d.x = (float)(sr[0] - sr[0]) + (float)(int)dx * scale;
				d.y = (float)(sr[1] - sr[1]) + (float)(int)dy * scale;
				d.z = (float)(sr[2] - sr[0]) + (float)(int)dx * scale;
				d.w = (float)(sr[3] - sr[1]) + (float)(int)dy * scale;
				tc_stretch(from, &s, tex, &d, shader, false);
			}
			else
				tc_copy(old, tex, sr, (u32)((float)dx * scale), (u32)((float)dy * scale));
		}
	}
	else
		tex->m_state = GS_TEXSTATE_INVALIDATED;

	tc_swap_memory(old, tex);
	gs_device_recycle(g_gs_device_c, old);
	t->m_texture = (GS_TC_TEX*)tex;
	t->m_TEX0.TBW = new_tbw;
	t->m_unscaled_size.x = new_unscaled[0];
	t->m_unscaled_size.y = new_unscaled[1];
	tc_set(v, 0, 0, new_unscaled[0], new_unscaled[1]);
	t->m_valid = tc_v(v);
	gs_tc_target_update_validity(t, v, true);
	t->m_drawn_since_read = t->m_valid;
	tc_remember_size(t, t->m_base_block, new_tbw, t->m_TEX0.PSM, new_unscaled[0], new_unscaled[1]);
	return true;
}

/* A target's pages keep their addresses when the game draws it with another
 * buffer width: each moves to where that width puts it, so the target stays
 * the memory it stands for, and what is written into it at either width
 * lands on the same pages. */
bool gs_tc_relayout_target(gs_tc_target* t, u32 tbw, bool keep_none, const int draw_rect[4])
{
	const gs_int2 pgs = gs_psm[t->m_TEX0.PSM].pgs;
	const int old_tbw = tc_max(1, (int)t->m_TEX0.TBW);
	const int new_tbw = tc_max(1, (int)tbw);
	const int rows = (t->m_unscaled_size.y + pgs.y - 1) / pgs.y;
	const float sc = t->m_scale;
	gs_texture* old;
	gs_texture* tex;
	int pages, new_rows, n, new_unscaled[2], new_size[2], in_layout[4], r[4], out[4];
	size_t i;

	if (old_tbw == new_tbw)
		return true;
	/* The pages the target stands for: up to its last block, within its
	 * rows and its width (a texture fitted wider than its width holds
	 * nothing the width can address beyond it); the box around them at the
	 * new width can take in more, which would grow it at every change of
	 * width otherwise. */
	pages = (int)((gs_tc_surface_unwrapped_end((const gs_tc_surface*)t) - t->m_base_block) >> 5) + 1;
	if (pages > old_tbw * rows)
		pages = old_tbw * rows;
	if (pages < 1)
		pages = 1;
	new_rows = (pages + new_tbw - 1) / new_tbw;
	new_unscaled[0] = new_tbw * pgs.x;
	new_unscaled[1] = new_rows * pgs.y;
	gs_tc_scale_size(new_size, new_unscaled[0], new_unscaled[1], sc);
	if (new_size[0] > 16384 || new_size[1] > 16384)
		return false;

	old = tc_tex(t->m_texture);
	tex = (t->m_type == GS_TC_DEPTH_STENCIL) ?
		gs_device_create_depth_stencil(g_gs_device_c, new_size[0], new_size[1], old->m_format, true) :
		gs_device_create_render_target(g_gs_device_c, new_size[0], new_size[1], old->m_format, true);
	if (!tex)
		return false;

	/* A cleared target is the clear everywhere, so its pages need no move;
	 * nor do they when the draw that wants the width keeps nothing of
	 * them and covers every page at it. */
	if (keep_none && draw_rect[0] <= 0 && draw_rect[1] <= 0 && draw_rect[2] >= new_unscaled[0] && draw_rect[3] >= new_unscaled[1])
		tex->m_state = GS_TEXSTATE_INVALIDATED;
	else if (old->m_state == GS_TEXSTATE_CLEARED)
	{
		if (t->m_type == GS_TC_DEPTH_STENCIL)
			tc_clear_depth(tex, old->m_clear_value.depth);
		else
			tc_clear_colour(tex, old->m_clear_value.color);
	}
	else if (old->m_state == GS_TEXSTATE_DIRTY)
	{
		for (n = 0; n < pages; n++)
		{
			int sr[4], dr[4];
			sr[0] = (int)((float)((n % old_tbw) * pgs.x) * sc);
			sr[1] = (int)((float)((n / old_tbw) * pgs.y) * sc);
			sr[2] = tc_min((int)((float)sr[0] + (float)pgs.x * sc), old->m_size.x);
			sr[3] = tc_min((int)((float)sr[1] + (float)pgs.y * sc), old->m_size.y);
			if (sr[2] <= sr[0] || sr[3] <= sr[1])
				continue;
			dr[0] = (int)((float)((n % new_tbw) * pgs.x) * sc);
			dr[1] = (int)((float)((n / new_tbw) * pgs.y) * sc);
			dr[2] = dr[0] + (sr[2] - sr[0]);
			dr[3] = dr[1] + (sr[3] - sr[1]);
			if (t->m_type == GS_TC_DEPTH_STENCIL)
			{
				gs_rectf s, d;
				s.x = (float)sr[0] / (float)old->m_size.x;
				s.y = (float)sr[1] / (float)old->m_size.y;
				s.z = (float)sr[2] / (float)old->m_size.x;
				s.w = (float)sr[3] / (float)old->m_size.y;
				d.x = (float)dr[0];
				d.y = (float)dr[1];
				d.z = (float)dr[2];
				d.w = (float)dr[3];
				tc_stretch(old, &s, tex, &d, GS_SHADER_CONVERT_DEPTH_COPY, false);
			}
			else
				tc_copy(old, tex, sr, (u32)dr[0], (u32)dr[1]);
		}
	}

	tc_set(in_layout, 0, 0, old_tbw * pgs.x, rows * pgs.y);
	tc_get(r, t->m_valid);
	tc_isect(r, r, in_layout);
	gs_tc_relayout_rect(out, r, pgs, old_tbw, new_tbw);
	t->m_valid = tc_v(out);
	tc_get(r, t->m_drawn_since_read);
	tc_isect(r, r, in_layout);
	gs_tc_relayout_rect(out, r, pgs, old_tbw, new_tbw);
	t->m_drawn_since_read = tc_v(out);
	for (i = 0; i < t->m_dirty.count; i++)
	{
		gs_dirty_rect* const d = &t->m_dirty.items[i];
		tc_get(r, gs_dirty_rect_get(d, t->m_TEX0.PSM, 0));
		tc_isect(r, r, in_layout);
		gs_tc_relayout_rect(out, r, pgs, old_tbw, new_tbw);
		d->r = tc_v(out);
		d->psm = t->m_TEX0.PSM;
		d->bw = tbw;
	}

	gs_tc_invalidate_sources_from_target(t);
	tc_swap_memory(old, tex);
	gs_device_recycle(g_gs_device_c, old);
	t->m_texture = (GS_TC_TEX*)tex;
	t->m_unscaled_size.x = new_unscaled[0];
	t->m_unscaled_size.y = new_unscaled[1];
	t->m_TEX0.TBW = tbw;
	return true;
}
