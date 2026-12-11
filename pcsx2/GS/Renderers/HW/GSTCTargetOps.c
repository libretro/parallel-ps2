/* See GSTCTargetOps.h. C89. */
#include <math.h>
#include <string.h>

#include "GSTCTargetOps.h"
#include "GSTCTargets.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../Common/GSHWDrawConfig.h"
#include "../Common/GSScratch.h"
#include "../../GSPsm.h"

static struct gs_scratch s_pages;

void gs_tc_target_ops_init(void)
{
	gs_scratch_get(&s_pages, sizeof(gs_multi_stretch_rect) * GS_TC_COPY_PAGES_MAX);
}

void gs_tc_target_ops_free(void)
{
	gs_scratch_free(&s_pages);
}

void gs_tc_scale_size(int out[2], int w, int h, float scale)
{
	/* (the product a float, as it was; ceil of it exact in a double) */
	const float x = (float)w * scale, y = (float)h * scale;
	out[0] = (int)ceil((double)x);
	out[1] = (int)ceil((double)y);
}

float gs_tc_colour_to_depth(u32 c, int convert, bool clip_control)
{
	/* (2^-32 and 2^-24, exactly) */
	const float mult = clip_control ? 2.3283064365386963e-10f : 5.9604644775390625e-08f;
	switch (convert)
	{
		case GS_SHADER_CONVERT_RGB5A1_TO_FLOAT16:
			return (float)(((c & 0xF8u) >> 3) | (((c >> 8) & 0xF8u) << 2) | (((c >> 16) & 0xF8u) << 7)
				| (((c >> 24) & 0x80u) << 8)) * mult;
		case GS_SHADER_CONVERT_RGBA8_TO_FLOAT16:
			return (float)(c & 0x0000FFFFu) * mult;
		case GS_SHADER_CONVERT_RGBA8_TO_FLOAT24:
			return (float)(c & 0x00FFFFFFu) * mult;
		default:
			return (float)c * mult;
	}
}

static gs_texture* tc_tex(GS_TC_TEX* t) { return (gs_texture*)t; }

static void tc_stretch(gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr, int shader, bool linear)
{
	g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, s, sr, d, dr, shader, linear);
}

/* r's corners scaled, truncated */
static void tc_scaled(int out[4], const int r[4], float scale)
{
	int k;
	for (k = 0; k < 4; k++)
		out[k] = (int)((float)r[k] * scale);
}

/* GSVector4i::rintersect: each edge clamped into b, so a miss stays on b's edge */
static int tc_clamp(int v, int lo, int hi) { v = v > lo ? v : lo; return v < hi ? v : hi; }
static void tc_isect(int r[4], const int b[4])
{
	r[0] = tc_clamp(r[0], b[0], b[2]);
	r[1] = tc_clamp(r[1], b[1], b[3]);
	r[2] = tc_clamp(r[2], b[0], b[2]);
	r[3] = tc_clamp(r[3], b[1], b[3]);
}

void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale)
{
	gs_texture* rt;
	gs_texture* tex;
	int valid[4], scaled[4], d[4];
	gs_rectf sr, dr;

	if (t->m_rt_alpha_scale == scale || t->m_type != GS_TC_RENDER_TARGET)
		return;
	if (t->m_alpha_max > 0)
	{
		tex = tc_tex(t->m_texture);
		gs_v4i_storeu(valid, *(const gs_vec4i*)(const void*)&t->m_valid);
		tc_scaled(scaled, valid, t->m_scale);
		rt = gs_device_create_render_target(g_gs_device_c, tex->m_size.x, tex->m_size.y, GS_TEX_COLOR,
			!(scaled[0] == 0 && scaled[1] == 0 && scaled[2] == tex->m_size.x && scaled[3] == tex->m_size.y));
		if (rt)
		{
			/* only the valid area: there is no point "correcting" nothing */
			d[0] = d[1] = 0;
			d[2] = tex->m_size.x;
			d[3] = tex->m_size.y;
			tc_isect(d, scaled);
			dr.x = (float)d[0];
			dr.y = (float)d[1];
			dr.z = (float)d[2];
			dr.w = (float)d[3];
			sr.x = dr.x / (float)tex->m_size.x;
			sr.y = dr.y / (float)tex->m_size.y;
			sr.z = dr.z / (float)tex->m_size.x;
			sr.w = dr.w / (float)tex->m_size.y;
			tc_stretch(tex, &sr, rt, &dr, scale ? GS_SHADER_CONVERT_RTA_CORRECTION : GS_SHADER_CONVERT_RTA_DECORRECTION, false);
			gs_device_recycle(g_gs_device_c, tex);
			t->m_texture = (GS_TC_TEX*)rt;
		}
	}
	t->m_rt_alpha_scale = scale;
}

void gs_tc_copy_pages(const gs_tc_target* src, u32 sbw, u32 src_offset, gs_tc_target* dst, u32 dbw, u32 dst_offset,
	u32 num_pages, int shader)
{
	const gs_int2 pgs = gs_psm[dst->m_TEX0.PSM].pgs;
	const float sw = (float)src->m_unscaled_size.x, sh = (float)src->m_unscaled_size.y;
	const float scale = dst->m_scale;
	gs_multi_stretch_rect* const rects =
		(gs_multi_stretch_rect*)gs_scratch_at(&s_pages, sizeof(gs_multi_stretch_rect) * num_pages);
	u32 i;

	/* (both widths are targets' TBW, never clamped when a target is made) */
	if (sbw < 1)
		sbw = 1;
	if (dbw < 1)
		dbw = 1;
	if (!rects)
		return;
	for (i = 0; i < num_pages; i++)
	{
		const u32 sp = src_offset + i, dp = dst_offset + i;
		const int sx = (int)((sp % sbw) * (u32)pgs.x), sy = (int)((sp / sbw) * (u32)pgs.y);
		const int dx = (int)((dp % dbw) * (u32)pgs.x), dy = (int)((dp / dbw) * (u32)pgs.y);
		gs_multi_stretch_rect* const rc = &rects[i];
		rc->src = tc_tex(src->m_texture);
		rc->src_rect.x = (float)sx / sw;
		rc->src_rect.y = (float)sy / sh;
		rc->src_rect.z = (float)(sx + pgs.x) / sw;
		rc->src_rect.w = (float)(sy + pgs.y) / sh;
		rc->dst_rect.x = (float)dx * scale;
		rc->dst_rect.y = (float)dy * scale;
		rc->dst_rect.z = (float)(dx + pgs.x) * scale;
		rc->dst_rect.w = (float)(dy + pgs.y) * scale;
		rc->linear = false;
		rc->wmask.wrgba = 0xf;
	}
	/* (no sorting: all from one texture) */
	if (g_gs_device_c->m_ops->draw_multi_stretch_rects)
		g_gs_device_c->m_ops->draw_multi_stretch_rects(g_gs_device_c, rects, num_pages, tc_tex(dst->m_texture), shader);
	else
		for (i = 0; i < num_pages; i++)
			tc_stretch(rects[i].src, (const gs_rectf*)&rects[i].src_rect, tc_tex(dst->m_texture),
				(const gs_rectf*)&rects[i].dst_rect, shader, rects[i].linear);
}

static u64 tc_bytes(const gs_texture* t)
{
	return (u64)t->m_size.x * (u64)t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1u : 4u);
}

bool gs_tc_copy_rgb_from_depth(gs_tc_target* dst, gs_tc_target* depth_src, void (*update)(gs_tc_target* t),
	u64* target_memory, gs_fast_list* heights)
{
	int depth_valid[4], new_size[2], scaled[2], clear_rc[4];
	gs_texture* tex = tc_tex(dst->m_texture);
	gs_texture* ds;
	bool needs_new_tex;
	size_t i;

	/* the depth target can be the larger (Driv3r) */
	gs_v4i_storeu(depth_valid, *(const gs_vec4i*)(const void*)&depth_src->m_valid);
	new_size[0] = dst->m_unscaled_size.x > depth_valid[2] ? dst->m_unscaled_size.x : depth_valid[2];
	new_size[1] = dst->m_unscaled_size.y > depth_valid[3] ? dst->m_unscaled_size.y : depth_valid[3];
	gs_tc_scale_size(scaled, new_size[0], new_size[1], dst->m_scale);
	needs_new_tex = new_size[0] != dst->m_unscaled_size.x || new_size[1] != dst->m_unscaled_size.y;
	if (needs_new_tex)
	{
		int size[2];
		tex = gs_device_create_render_target(g_gs_device_c, scaled[0], scaled[1], GS_TEX_COLOR, true);
		if (!tex)
			return false;
		*target_memory = (*target_memory - tc_bytes(tc_tex(dst->m_texture))) + tc_bytes(tex);
		/* (the new size remembered, against more resizes) */
	if (dst->m_block_shift == 15)
			gs_tc_target_size_at(heights, dst->m_base_block, dst->m_TEX0.TBW, dst->m_TEX0.PSM, new_size[0], new_size[1], true, size);
	else
			gs_tc_target_size(heights, dst->m_base_block, dst->m_TEX0.TBW, dst->m_TEX0.PSM, new_size[0], new_size[1], true, size);
	}

	/* the dirty RGB this replaces is not taken from local memory */
	clear_rc[0] = clear_rc[1] = 0;
	clear_rc[2] = depth_src->m_unscaled_size.x;
	clear_rc[3] = depth_src->m_unscaled_size.y;
	for (i = 0; i < dst->m_dirty.count; i++)
	{
		gs_dirty_rect* const dr = &dst->m_dirty.items[i];
		int r[4];
		gs_v4i_storeu(r, gs_dirty_rect_get(dr, dst->m_TEX0.PSM, 0));
		tc_isect(r, clear_rc);
		if (r[0] < r[2] && r[1] < r[3])
			if ((dr->rgba._u32 &= ~0x7u) == 0)
				gs_dirty_rect_list_erase(&dst->m_dirty, i);
	}

	/* the depth up to date */
	update(depth_src);

	ds = tc_tex(depth_src->m_texture);
	if (ds->m_state == GS_TEXSTATE_CLEARED)
	{
		tex->m_state = GS_TEXSTATE_CLEARED;
		tex->m_clear_value.color = gs_tc_depth_to_colour(ds->m_clear_value.depth, false,
			g_gs_device_c->m_features.clip_control);
	}
	else if (ds->m_state != GS_TEXSTATE_INVALIDATED)
	{
		int c[4];
		gs_rectf sr, dr;
		c[0] = c[1] = 0;
		c[2] = depth_src->m_unscaled_size.x;
		c[3] = depth_src->m_unscaled_size.y;
		if (new_size[0] < c[2]) c[2] = new_size[0];
		if (new_size[1] < c[3]) c[3] = new_size[1];
		sr.x = (float)c[0] / (float)depth_src->m_unscaled_size.x;
		sr.y = (float)c[1] / (float)depth_src->m_unscaled_size.y;
		sr.z = (float)c[2] / (float)depth_src->m_unscaled_size.x;
		sr.w = (float)c[3] / (float)depth_src->m_unscaled_size.y;
		dr.x = (float)c[0] * dst->m_scale;
		dr.y = (float)c[1] * dst->m_scale;
		dr.z = (float)c[2] * dst->m_scale;
		dr.w = (float)c[3] * dst->m_scale;
		tc_stretch(ds, &sr, tex, &dr, GS_SHADER_CONVERT_FLOAT32_TO_RGB8, false);
	}

	/* a new texture takes the alpha */
	if (needs_new_tex)
	{
		gs_texture* const old = tc_tex(dst->m_texture);
		if (dst->m_valid_alpha_low || dst->m_valid_alpha_high)
		{
			int c[4];
			gs_rectf sr, dr;
			c[0] = c[1] = 0;
			c[2] = tex->m_size.x < old->m_size.x ? tex->m_size.x : old->m_size.x;
			c[3] = tex->m_size.y < old->m_size.y ? tex->m_size.y : old->m_size.y;
			dr.x = (float)c[0];
			dr.y = (float)c[1];
			dr.z = (float)c[2];
			dr.w = (float)c[3];
			sr.x = dr.x / (float)old->m_size.x;
			sr.y = dr.y / (float)old->m_size.y;
			sr.z = dr.z / (float)old->m_size.x;
			sr.w = dr.w / (float)old->m_size.y;
			g_gs_device_c->m_ops->stretch_rect_mask(g_gs_device_c, old, &sr, tex, &dr, false, false, false, true,
				GS_SHADER_CONVERT_COPY);
		}
		gs_device_recycle(g_gs_device_c, old);
		dst->m_texture = (GS_TC_TEX*)tex;
	}

	dst->m_unscaled_size.x = new_size[0];
	dst->m_unscaled_size.y = new_size[1];
	dst->m_valid_rgb = true;
	dst->m_32_bits_fmt = true;
	return true;
}
