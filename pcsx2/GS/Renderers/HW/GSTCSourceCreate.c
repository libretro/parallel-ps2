/* A source made for a draw's texture (gs_tc_create_source, GSTCSources.h).
 * C89. */
#include <math.h>
#include <string.h>

#include "GSTCSources.h"
#include "GSTCDisplay.h"
#include "GSTCPaletteSource.h"
#include "GSTCTargetOps.h"
#include "GSTCTargets.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSDrawQuery.h"
#include "../../GSOptionEnums.h"
#include "../../GSPsm.h"
#include "../../GSUtil.h"
#include "../../gs_rect.h"

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static u32 umax(u32 a, u32 b) { return a > b ? a : b; }

static gs_texture* tex_of(GS_TC_TEX* t) { return (gs_texture*)t; }

/* GSTexture::GetMemUsage */
static u64 tex_bytes(const gs_texture* t)
{
	return (u64)(u32)(t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4));
}

static void rectf(gs_rectf* r, float x, float y, float z, float w)
{
	r->x = x;
	r->y = y;
	r->z = z;
	r->w = w;
}

static void recti(gs_recti* r, int x, int y, int z, int w)
{
	r->x = x;
	r->y = y;
	r->z = z;
	r->w = w;
}

static void copy_rect(gs_texture* s, gs_texture* d, const gs_recti* r, u32 x, u32 y)
{
	g_gs_device_c->m_ops->copy_rect(g_gs_device_c, s, d, r, x, y);
}

static void stretch_rect(gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr, int shader)
{
	g_gs_device_c->m_ops->stretch_rect(g_gs_device_c, s, sr, d, dr, shader, false);
}

/* The alpha's range from the target dst (the 24-bit formats' from TEXA) */
static void alpha_from(gs_tc_source* src, const gs_tc_target* dst, const GIFRegTEXA* TEXA)
{
	src->m_valid_alpha_minmax = true;
	if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
	{
		src->m_alpha_minmax.min = TEXA->AEM ? 0 : TEXA->TA0;
		src->m_alpha_minmax.max = TEXA->TA0;
		return;
	}
	src->m_alpha_minmax.min = dst->m_alpha_min;
	src->m_alpha_minmax.max = dst->m_alpha_max;
	if (!dst->m_32_bits_fmt)
	{
		const bool using_both = ((src->m_alpha_minmax.min ^ src->m_alpha_minmax.max) & 128) != 0;
		const bool using_ta1 = (src->m_alpha_minmax.max & 128) != 0;
		const int ta0 = TEXA->TA0, ta1 = TEXA->TA1;
		src->m_alpha_minmax.min = TEXA->AEM ? 0 : (using_both ? imin(ta1, ta0) : (using_ta1 ? ta1 : ta0));
		src->m_alpha_minmax.max = using_both ? imax(ta1, ta0) : (using_ta1 ? ta1 : ta0);
	}
}

/* The read's pages, each copied from its place in the target to its place
 * in the read: the texture runs from texel 0 to the end of the pages
 * read, what is not a page of the target clear. False with no texture. */
static bool gather_pages(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_source* src, gs_tc_target* dst,
	int tw, int th)
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const gs_int2 pgs = gs_psm[TEX0.PSM].pgs;
	const float scale = dst->m_scale;
	const int* const rr = a->r;
	const u32 bw = umax(TEX0.TBW, 1u);
	const u32 tbw = umax(dst->m_TEX0.TBW, 1u);
	const int px1 = (gs_tc_read_end_x(bw, TEX0.PSM, rr) - 1) / pgs.x, py1 = (rr[3] - 1) / pgs.y;
	const int w = imin((px1 + 1) * pgs.x, tw), h = imin((py1 + 1) * pgs.y, th);
	const int sw = (int)ceil((double)(scale * (float)w)), sh = (int)ceil((double)(scale * (float)h));
	gs_texture* const dTex = gs_device_create_render_target(g_gs_device_c, sw, sh, GS_TEX_COLOR, true);
	int px, py;

	if (!dTex)
		return false;
	*e->source_memory += tex_bytes(dTex);
	e->update_target(dst);
	for (py = rr[1] / pgs.y; py <= py1; py++)
		for (px = rr[0] / pgs.x; px <= px1; px++)
		{
			const u32 block = TEX0.TBP0 + (u32)(py * (int)bw + px) * GS_BLOCKS_PER_PAGE;
			gs_texture* const sTex = tex_of(dst->m_texture);
			u32 n;
			int sx, sy;
			if (block < dst->m_TEX0.TBP0 || block >= gs_tc_surface_unwrapped_end((const gs_tc_surface*)dst) || px * pgs.x >= w ||
				py * pgs.y >= h)
				continue;
			n = (block - dst->m_TEX0.TBP0) >> 5;
			sx = (int)((n % tbw) * (u32)pgs.x);
			sy = (int)((n / tbw) * (u32)pgs.y);
			if (sx + pgs.x > dst->m_unscaled_size.x || sy + pgs.y > dst->m_unscaled_size.y)
				continue;
			if (dst->m_rt_alpha_scale)
			{
				gs_rectf sr, dr;
				rectf(&sr, (float)sx * scale / (float)sTex->m_size.x, (float)sy * scale / (float)sTex->m_size.y,
					(float)(sx + pgs.x) * scale / (float)sTex->m_size.x, (float)(sy + pgs.y) * scale / (float)sTex->m_size.y);
				rectf(&dr, (float)(px * pgs.x) * scale, (float)(py * pgs.y) * scale, (float)((px + 1) * pgs.x) * scale,
					(float)((py + 1) * pgs.y) * scale);
				stretch_rect(sTex, &sr, dTex, &dr, GS_SHADER_CONVERT_RTA_DECORRECTION);
			}
			else
			{
				gs_recti r;
				recti(&r, (int)((float)sx * scale), (int)((float)sy * scale), (int)((float)(sx + pgs.x) * scale),
					(int)((float)(sy + pgs.y) * scale));
				copy_rect(sTex, dTex, &r, (u32)(int)((float)(px * pgs.x) * scale), (u32)(int)((float)(py * pgs.y) * scale));
			}
		}

	src->m_texture = (GS_TC_TEX*)dTex;
	src->m_unscaled_size.x = w;
	src->m_unscaled_size.y = h;
	src->m_scale = scale;
	src->m_end_block = dst->m_end_block;
	src->m_target = true;
	src->m_from_target = dst;
	src->m_from_target_TEX0 = dst->m_TEX0;
	src->m_32_bits_fmt = dst->m_32_bits_fmt;
	src->m_valid_alpha_minmax = true;
	src->m_alpha_minmax.min = dst->m_alpha_min;
	src->m_alpha_minmax.max = dst->m_alpha_max;
	if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
	{
		src->m_alpha_minmax.min = a->TEXA.AEM ? 0 : a->TEXA.TA0;
		src->m_alpha_minmax.max = a->TEXA.TA0;
	}
	if (e->frame_or_z(e->ctx, dst->m_TEX0.TBP0))
		*e->temporary = src;
	return true;
}

/* At an offset in the target, sampled in place: the region the offset
 * and the texture's size make of it (a region clamp behind the target
 * kept to its end) */
static void at_offset(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_source* src, gs_tc_target* dst,
	int x_offset, int y_offset, int tw, int th, gs_tc_region region)
{
	if (x_offset < 0 && gs_tc_region_has_x(region))
		gs_tc_region_set_x(&src->m_region, x_offset, gs_tc_region_max_x(region) + x_offset);
	else
		gs_tc_region_set_x(&src->m_region, x_offset, x_offset + tw);
	if (y_offset < 0 && gs_tc_region_has_y(region))
		gs_tc_region_set_y(&src->m_region, y_offset, gs_tc_region_max_y(region) + y_offset);
	else
		gs_tc_region_set_y(&src->m_region, y_offset, y_offset + th);

	src->m_target_direct = true;
	src->m_texture = dst->m_texture;
	src->m_unscaled_size = dst->m_unscaled_size;
	src->m_shared_texture = true;
	e->channel_shuffle(e->ctx, dst);

	/* (the draw's own buffer: gone after the draw, before the write
	 * invalidates it) */
	if (e->frame_or_z(e->ctx, dst->m_TEX0.TBP0))
		*e->temporary = src;

	src->m_scale = dst->m_scale;
	src->m_end_block = dst->m_end_block;
	src->m_target = true;
	src->m_from_target = dst;
	src->m_from_target_TEX0 = dst->m_TEX0;
	alpha_from(src, dst, &a->TEXA);
	src->m_32_bits_fmt = dst->m_32_bits_fmt;

	/* (its palette, for the GPU's conversion) */
	if (gs_psm[a->TEX0.PSM].pal > 0)
		gs_tc_source_attach_palette(src, e->palettes, e->clut, gs_psm[a->TEX0.PSM].pal, true, true);
}

/* The whole target, sampled in place when it can be, else copied, its
 * depth converted or its pixels made indices (8 bits, or 4 where the
 * device converts them). False with no texture. */
static bool from_target(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_source* src, gs_tc_target* dst,
	bool half_right, int x_offset, int y_offset, int tw, int th)
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const gs_psm_attr* const psm = &gs_psm[TEX0.PSM];
	gs_texture* const dt = tex_of(dst->m_texture);
	int shader = dst->m_type != GS_TC_RENDER_TARGET ? GS_SHADER_CONVERT_FLOAT32_TO_RGBA8 : GS_SHADER_CONVERT_COPY;
	const bool channel_shuffle = e->channel_shuffle(e->ctx, dst);
	/* (a 4-bit read of a target here only where the device converts it,
	 * by the 8-bit pass) */
	const bool is_8bits = (TEX0.PSM == PSMT8 || (TEX0.PSM == PSMT4 && e->indexed4)) && !channel_shuffle;
	bool scaled_8bits, source_rect_empty, use_texture, hack = false;
	int new_size[2], s_rect[4], region_rect[4];
	float scale;

	if (is_8bits)
		shader = GS_SHADER_CONVERT_RGBA_TO_8I;
	if (psm->bpp > 8)
		src->m_32_bits_fmt = dst->m_32_bits_fmt;

	/* (where it came from) */
	src->m_target = true;
	src->m_unscaled_size.x = imin(dst->m_unscaled_size.x, tw);
	src->m_unscaled_size.y = imin(dst->m_unscaled_size.y, th);
	src->m_from_target = dst;
	src->m_from_target_TEX0 = dst->m_TEX0;
	src->m_valid_rect = dst->m_valid;
	src->m_end_block = dst->m_end_block;

	/* First: the alpha from a 24-bit target upgraded could come in */
	e->update_target(dst);
	alpha_from(src, dst, &a->TEXA);
	src->m_32_bits_fmt = dst->m_32_bits_fmt;

	/* (rounded up, never past the texture, itself rounded up) */
	new_size[0] = imin((int)ceil((double)((float)src->m_unscaled_size.x * dst->m_scale)), dt->m_size.x);
	new_size[1] = imin((int)ceil((double)((float)src->m_unscaled_size.y * dst->m_scale)), dt->m_size.y);

	/* The indexed conversion carries an integer scale through: a texel of
	 * the 8-bit view is a fixed part of a target pixel */
	scaled_8bits = is_8bits && dst->m_scale > 1.0f && (float)floor((double)dst->m_scale) == dst->m_scale;
	if (is_8bits)
	{
		src->m_unscaled_size.x = tw;
		src->m_unscaled_size.y = th;
		new_size[0] = scaled_8bits ? (int)((float)tw * dst->m_scale) : tw;
		new_size[1] = scaled_8bits ? (int)((float)th * dst->m_scale) : th;
	}

	/* Timesplitters blurs the target by blending it over itself */
	if (dst->m_TEX0.TBW == TEX0.TBW && tw < 1024)
		hack = true;

	scale = (is_8bits && !scaled_8bits) ? 1.0f : dst->m_scale;
	src->m_scale = scale;
	src->m_scaled_indexed = scaled_8bits;

	s_rect[0] = 0;
	s_rect[1] = 0;
	s_rect[2] = new_size[0];
	s_rect[3] = new_size[1];
	/* (a cleared target when the target is too small for any) */
	source_rect_empty = !(s_rect[0] < s_rect[2] && s_rect[1] < s_rect[3]);
	use_texture = shader == GS_SHADER_CONVERT_COPY && !source_rect_empty;
	region_rect[0] = 0;
	region_rect[1] = 0;
	region_rect[2] = tw;
	region_rect[3] = th;

	/* The Snowblind engine: the target's real width is its TBW (its
	 * texture is any size) */
	if (half_right)
	{
		const int half_width = (int)(dst->m_TEX0.TBW * (64 / 2));
		if (half_width < dst->m_unscaled_size.x)
		{
			const int copy_width = imin(half_width, dst->m_unscaled_size.x - half_width);
			gs_recti c, b;
			region_rect[0] = half_width;
			region_rect[1] = 0;
			region_rect[2] = half_width + copy_width;
			region_rect[3] = th;
			/* (clamped into the target, scaled: its left and right) */
			recti(&c, region_rect[0], region_rect[1], region_rect[2], region_rect[3]);
			recti(&b, 0, 0, dst->m_unscaled_size.x, dst->m_unscaled_size.y);
			gs_recti_clamp_into(&c, &b);
			s_rect[0] = (int)((float)c.x * dst->m_scale);
			s_rect[2] = (int)((float)c.z * dst->m_scale);
			new_size[0] = s_rect[2] - s_rect[0];
			src->m_unscaled_size.x = copy_width;
		}
	}

	/* Everything matching: sampled in place, not copied (still copied at
	 * a width mismatch, but for TBW 1, Jak 2) */
	if ((!half_right || region_rect[2] >= dst->m_unscaled_size.x) && use_texture)
	{
		src->m_texture = dst->m_texture;
		src->m_target_direct = true;
		src->m_scale = dst->m_scale;
		src->m_unscaled_size = dst->m_unscaled_size;
		src->m_shared_texture = true;
		src->m_32_bits_fmt = dst->m_32_bits_fmt;

		/* (the draw's own buffer: gone after the draw) */
		if (e->frame_or_z(e->ctx, dst->m_TEX0.TBP0) || channel_shuffle)
			*e->temporary = src;
		else
		{
			/* (another size: sampled through the region) */
			if (new_size[0] != dt->m_size.x)
				gs_tc_region_set_x(&src->m_region, region_rect[0], region_rect[2]);
			if (new_size[1] != dt->m_size.y)
				gs_tc_region_set_y(&src->m_region, region_rect[1], region_rect[3]);
		}
	}
	else
	{
		/* (a target too when the alpha is rescaled: that copy is a draw) */
		gs_texture* sTex = dt;
		gs_texture* const dTex = (use_texture && !dst->m_rt_alpha_scale) ?
		                             gs_device_create_texture(g_gs_device_c, new_size[0], new_size[1], 1, GS_TEX_COLOR, false) :
		                             gs_device_create_render_target(g_gs_device_c, new_size[0], new_size[1], GS_TEX_COLOR,
		                                 source_rect_empty);
		if (!dTex)
			return false;
		*e->source_memory += tex_bytes(dTex);
		src->m_texture = (GS_TC_TEX*)dTex;

		if (use_texture)
		{
			if (dst->m_rt_alpha_scale)
			{
				/* (the copy, the alpha rescaled) */
				gs_rectf sr, dr;
				rectf(&sr, (float)s_rect[0] / (float)sTex->m_size.x, (float)s_rect[1] / (float)sTex->m_size.y,
					(float)s_rect[2] / (float)sTex->m_size.x, (float)s_rect[3] / (float)sTex->m_size.y);
				rectf(&dr, 0.0f, 0.0f, (float)(s_rect[2] - s_rect[0]), (float)(s_rect[3] - s_rect[1]));
				stretch_rect(sTex, &sr, dTex, &dr, GS_SHADER_CONVERT_RTA_DECORRECTION);
			}
			else
			{
				gs_recti r;
				recti(&r, s_rect[0], s_rect[1], s_rect[2], s_rect[3]);
				copy_rect(sTex, dTex, &r, 0, 0);
			}
		}
		else if (!source_rect_empty)
		{
			if (is_8bits)
			{
				if (dst->m_rt_alpha_scale)
				{
					gs_tc_target_rt_alpha(dst, false);
					sTex = tex_of(dst->m_texture);
				}
				g_gs_device_c->m_ops->convert_to_indexed_texture(g_gs_device_c, sTex, dst->m_scale, (u32)x_offset, (u32)y_offset,
					umax(dst->m_TEX0.TBW, 1u) * 64, dst->m_TEX0.PSM, dTex, umax(TEX0.TBW, 1u) * 64, TEX0.PSM);
			}
			else
			{
				gs_rectf sr, dr;
				if (dst->m_rt_alpha_scale && shader == GS_SHADER_CONVERT_COPY)
					shader = GS_SHADER_CONVERT_RTA_DECORRECTION;
				/* (x and y over 1, as they always were) */
				rectf(&sr, (float)s_rect[0], (float)s_rect[1], (float)s_rect[2] / (float)sTex->m_size.x,
					(float)s_rect[3] / (float)sTex->m_size.y);
				rectf(&dr, 0.0f, 0.0f, (float)new_size[0], (float)new_size[1]);
				stretch_rect(sTex, &sr, dTex, &dr, shader);
			}
		}
	}

	/* A target's texture is on the GPU: its palette applied there, not
	 * converted by the CPU */
	if (psm->pal > 0)
		gs_tc_source_attach_palette(src, e->palettes, e->clut, psm->pal, true, true);

	dst->m_half_pixel_shift = hack;
	return true;
}

/* From local memory: the hash cache's texture, or one to load (indices
 * when the palette is applied on the GPU). False with no texture. */
static bool from_memory(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_source* src, int tw, int th, int tlevels,
	gs_tc_region region, void* gpu_clut)
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const gs_psm_attr* const psm = &gs_psm[TEX0.PSM];
	bool paltex = (e->gpu_palette && psm->pal > 0) || gpu_clut;
	const u32* const clut = psm->pal > 0 ? e->clut : NULL;
	gs_tc_hash_read rd = *e->rd;
	gs_draw_query q;

	/* Targets missed there: wrong now */
	if (gs_util_channel_mask(TEX0.PSM) == 0xf && TEX0.TBP0 != e->frame_block(e->ctx) && TEX0.TBP0 != e->zbuf_block(e->ctx))
	{
		gs_tc_invalidate_type(e->drop_env, GS_TC_RENDER_TARGET, TEX0.TBP0, TEX0.PSM, e->frame_fbmsk(e->ctx), true, NULL);
		gs_tc_invalidate_type(e->drop_env, GS_TC_DEPTH_STENCIL, TEX0.TBP0, TEX0.PSM, e->frame_fbmsk(e->ctx), true, NULL);
	}

	/* (the size the region gives) */
	if (gs_tc_region_has_x(region))
		tw = gs_tc_region_max_x(region) - gs_tc_region_min_x(region);
	if (gs_tc_region_has_y(region))
		th = gs_tc_region_max_y(region) - gs_tc_region_min_y(region);
	src->m_region = region;
	src->m_unscaled_size.x = tw;
	src->m_unscaled_size.y = th;
	src->m_scale = 1.0f;

	e->draw_query(e->ctx, &q);
	rd.q = &q;
	src->m_from_hash_cache = gs_tc_hash_lookup(e->hash, &rd, &TEX0, &a->TEXA, &paltex, clut, a->lod, region);
	if (src->m_from_hash_cache)
	{
		src->m_texture = src->m_from_hash_cache->texture;
		src->m_alpha_minmax = src->m_from_hash_cache->alpha_minmax;
		src->m_valid_alpha_minmax = src->m_from_hash_cache->valid_alpha_minmax;
		if (gpu_clut)
			gs_tc_source_attach_gpu_clut(src, (GS_TC_TEX*)gpu_clut);
		else if (psm->pal > 0)
			gs_tc_source_attach_palette(src, e->palettes, e->clut, psm->pal, paltex, false);
	}
	else
	{
		gs_texture* const t =
			gs_device_create_texture(g_gs_device_c, tw, th, tlevels, paltex ? GS_TEX_UNORM8 : GS_TEX_COLOR, false);
		if (!t)
			return false;
		src->m_texture = (GS_TC_TEX*)t;
		*e->source_memory += tex_bytes(t);
		if (gpu_clut)
			gs_tc_source_attach_gpu_clut(src, (GS_TC_TEX*)gpu_clut);
		else if (paltex)
			gs_tc_source_attach_palette(src, e->palettes, e->clut, psm->pal, true, true);
		else if (psm->pal > 0)
			gs_tc_source_attach_palette(src, e->palettes, e->clut, psm->pal, false, true);
	}

	/* The draw's frame: gone after the draw, before the write invalidates
	 * it (only a source made) */
	if (e->frame_shares_texture(e->ctx, TEX0.TBP0))
		*e->temporary = src;
	return true;
}

gs_tc_source* gs_tc_create_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_target* dst, bool half_right,
	int x_offset, int y_offset, int page_gather, gs_tc_region region, void* gpu_clut)
{
	const GIFRegTEX0 TEX0 = a->TEX0;
	const int tw0 = 1 << TEX0.TW, th0 = 1 << TEX0.TH;
	int tw, th, tlevels = 1;
	bool indexed_from_target, made;
	gs_tc_source* src;

	/* A source from local memory reads what parked targets drew there */
	if (!dst)
		gs_tc_park_flush(e->park, e->drop, TEX0.TBP0, gs_psm_end_block_unwrapped(TEX0.TBP0, TEX0.TBW, TEX0.PSM, tw0, th0),
			e->drop_env);
	src = gs_tc_source_new(&TEX0, &a->TEXA);
	if (!src)
		return NULL;

	/* The region past TW/TH is the texture (Timesplitters 2's frame
	 * blending, small TW/TH and triangles; DBZ BT3's split screen a pixel
	 * too wide), the biggest when from a target, its TW/TH nonsense */
	tw = imax(gs_tc_region_fixed_w(region, tw0) ? gs_tc_region_max_x(region) - gs_tc_region_min_x(region) : tw0, dst ? tw0 : 0);
	th = imax(gs_tc_region_fixed_h(region, th0) ? gs_tc_region_max_y(region) - gs_tc_region_min_y(region) : th0, dst ? th0 : 0);

	if (a->lod)
	{
		/* (all the levels: basic mipmapping hashes only some) */
		tlevels = e->rd->mipmap_mode >= GS_MIPMAP_ENABLED ?
		              imin(a->lod[1] - a->lod[0] + 1, gs_device_mipmap_levels_for_size(tw, th)) : -1;
		src->m_lod.x = a->lod[0];
		src->m_lod.y = a->lod[1];
	}

	/* An indexed read of a target is converted, offset and all; only a
	 * colour read (or a channel shuffle) samples the target in place */
	indexed_from_target = dst && (TEX0.PSM == PSMT8 || (TEX0.PSM == PSMT4 && e->indexed4)) && !e->channel_shuffle(e->ctx, dst);

	if (dst && page_gather)
		made = gather_pages(e, a, src, dst, tw, th);
	else if (dst && (x_offset != 0 || y_offset != 0) && !indexed_from_target)
	{
		e->update_target(dst);
		at_offset(e, a, src, dst, x_offset, y_offset, tw, th, region);
		made = true;
	}
	else if (dst)
		made = from_target(e, a, src, dst, half_right, x_offset, y_offset, tw, th);
	else
		made = from_memory(e, a, src, tw, th, tlevels, region, gpu_clut);

	if (!made)
	{
		gs_tc_source_delete(src, e->source_memory);
		return NULL;
	}
	if (src != *e->temporary)
	{
		gs_tc_source_set_pages(src, e->rd->mem, e->rd->preloading);
		gs_tc_source_map_add(e->src, src);
	}
	return src;
}
