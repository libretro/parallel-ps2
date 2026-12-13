/* A source made for a draw's texture (gs_tc_create_source, GSTCSources.h).
 * C89. */
#include <math.h>
#include <string.h>

#include "GSTCSources.h"
#include "GSTCDisplay.h"
#include "GSTCPaletteSource.h"
#include "GSTCTargetOps.h"
#include "GSTCTargets.h"
#include "GSTCTranslate.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSHWDrawConfig.h"
#include "../Common/GSScratch.h"
#include "../Common/GSStableGroup.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSDrawQuery.h"
#include "../../GSLocalMemory.h"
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
			const u32 block = gs_tc_source_args_base(a) + (u32)(py * (int)bw + px) * GS_BLOCKS_PER_PAGE;
			gs_texture* const sTex = tex_of(dst->m_texture);
			u32 n;
			int sx, sy, cw, ch;
			if (block < dst->m_base_block || block >= gs_tc_surface_unwrapped_end((const gs_tc_surface*)dst) || px * pgs.x >= w ||
				py * pgs.y >= h)
				continue;
			/* The final page may be only a fragment of the texture. */
			cw = imin(pgs.x, w - px * pgs.x);
			ch = imin(pgs.y, h - py * pgs.y);
			n = (block - dst->m_base_block) >> 5;
			sx = (int)((n % tbw) * (u32)pgs.x);
			sy = (int)((n / tbw) * (u32)pgs.y);
			if (sx + cw > dst->m_unscaled_size.x || sy + ch > dst->m_unscaled_size.y)
				continue;
			if (dst->m_rt_alpha_scale)
			{
				gs_rectf sr, dr;
				rectf(&sr, (float)sx * scale / (float)sTex->m_size.x, (float)sy * scale / (float)sTex->m_size.y,
					(float)(sx + cw) * scale / (float)sTex->m_size.x, (float)(sy + ch) * scale / (float)sTex->m_size.y);
				rectf(&dr, (float)(px * pgs.x) * scale, (float)(py * pgs.y) * scale, (float)(px * pgs.x + cw) * scale,
					(float)(py * pgs.y + ch) * scale);
				stretch_rect(sTex, &sr, dTex, &dr, GS_SHADER_CONVERT_RTA_DECORRECTION);
			}
			else
			{
				gs_recti r;
				recti(&r, (int)((float)sx * scale), (int)((float)sy * scale), (int)((float)(sx + cw) * scale),
					(int)((float)(sy + ch) * scale));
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
	src->m_from_target_base_block = dst->m_base_block;
	src->m_32_bits_fmt = dst->m_32_bits_fmt;
	src->m_valid_alpha_minmax = true;
	src->m_alpha_minmax.min = dst->m_alpha_min;
	src->m_alpha_minmax.max = dst->m_alpha_max;
	if ((src->m_TEX0.PSM & 0xf) == PSMCT24)
	{
		src->m_alpha_minmax.min = a->TEXA.AEM ? 0 : a->TEXA.TA0;
		src->m_alpha_minmax.max = a->TEXA.TA0;
	}
	if (e->frame_or_z(e->ctx, dst->m_base_block))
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
	if (e->frame_or_z(e->ctx, dst->m_base_block))
		*e->temporary = src;

	src->m_scale = dst->m_scale;
	src->m_end_block = dst->m_end_block;
	src->m_target = true;
	src->m_from_target = dst;
	src->m_from_target_TEX0 = dst->m_TEX0;
	src->m_from_target_base_block = dst->m_base_block;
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
	src->m_from_target_base_block = dst->m_base_block;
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
		if (e->frame_or_z(e->ctx, dst->m_base_block) || channel_shuffle)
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
	if (gs_util_channel_mask(TEX0.PSM) == 0xf && gs_tc_source_args_base(a) != e->frame_block(e->ctx) && gs_tc_source_args_base(a) != e->zbuf_block(e->ctx))
	{
		gs_tc_invalidate_type(e->drop_env, GS_TC_RENDER_TARGET, gs_tc_source_args_base(a), TEX0.PSM, e->frame_fbmsk(e->ctx), true, NULL);
		gs_tc_invalidate_type(e->drop_env, GS_TC_DEPTH_STENCIL, gs_tc_source_args_base(a), TEX0.PSM, e->frame_fbmsk(e->ctx), true, NULL);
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
	src->m_from_hash_cache = a->physical_base_plus_one ? NULL : gs_tc_hash_lookup(e->hash, &rd, &TEX0, &a->TEXA, &paltex, clut, a->lod, region);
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
	if (e->frame_shares_texture(e->ctx, gs_tc_source_args_base(a)))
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
		gs_tc_park_flush(e->park, e->drop, gs_tc_source_args_base(a), gs_psm_end_block_unwrapped_for_memory(gs_tc_source_args_base(a), TEX0.TBW, TEX0.PSM, tw0, th0, a->physical_base_plus_one ? e->rd->mem->m_vm_bytes : VM_SIZE),
			e->drop_env);
	src = gs_tc_source_new(&TEX0, &a->TEXA);
	if (src)
		gs_tc_surface_set_backing((gs_tc_surface*)src, gs_tc_source_args_base(a), e->rd->mem->m_vm_bytes);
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

/* --- the targets a texture spans, merged --- */

extern gs_lm_psm gs_lm_psm_table[64];

/* Its lists, sized by page counts, not on the stack (GSScratch.h): as
 * many copies as a merged target can have, 63 pages by 64 rows of them */
#define MERGED_PAGES 4096
static struct gs_scratch s_done;
static struct gs_scratch s_queue;

void gs_tc_merged_init(void)
{
	gs_scratch_get(&s_done, MERGED_PAGES / 8);
	gs_scratch_get(&s_queue, sizeof(gs_multi_stretch_rect) * MERGED_PAGES * 2);
}

void gs_tc_merged_free(void)
{
	gs_scratch_free(&s_done);
	gs_scratch_free(&s_queue);
}

/* GSDevice::DrawMultiStretchRects: the batch at once when the device can,
 * one by one otherwise (masked by the first rect's mask through the plain
 * copy, as that does) */
static void draw_rects(const gs_multi_stretch_rect* rects, u32 n, gs_texture* dst, int shader)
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

/* (GSDevice::SortMultiStretchRects: one source and filter together) */
static int same_batch(const void* a, const void* b)
{
	const gs_multi_stretch_rect* const l = (const gs_multi_stretch_rect*)a;
	const gs_multi_stretch_rect* const r = (const gs_multi_stretch_rect*)b;
	return l->src == r->src && l->linear == r->linear;
}

static void queue_rect(gs_multi_stretch_rect* q, gs_texture* src, const gs_rectf* s, const gs_rectf* d, bool linear)
{
	q->src_rect = *s;
	q->dst_rect = *d;
	q->src = src;
	q->linear = linear;
	q->wmask.key = 0;
	q->wmask.wrgba = 0xf;
}

/* A merge under way: local memory's texture for the pages no target holds */
typedef struct merge
{
	const gs_tc_sources_env* e;
	const GIFRegTEX0* TEX0;
	const GIFRegTEXA* TEXA;
	gs_offset lm_off;
	gs_texture* lmtex;
	gs_texture_map lmtex_map;
	bool lmtex_mapped;
	float scale;
	int page_width, page_height, tex_width, tex_height;
	gs_multi_stretch_rect* queue;
	u32 count;
} merge;

/* A page of local memory at dst_x, dst_y */
static void preload_page(merge* m, int dst_x, int dst_y)
{
	const gs_lm_psm* const lpsm = &gs_lm_psm_table[m->TEX0->PSM];
	gs_texture_rect tr;
	gs_rectf s, d;
	int rect[4];

	if (!m->lmtex)
	{
		m->lmtex = gs_device_create_texture(g_gs_device_c, m->tex_width, m->tex_height, 1, GS_TEX_COLOR, false);
		if (!m->lmtex)
			return;
		m->lmtex_mapped = m->lmtex->m_ops->map(m->lmtex, &m->lmtex_map, NULL, 0) != 0;
	}

	rect[0] = dst_x;
	rect[1] = dst_y;
	rect[2] = imin(dst_x + m->page_width, m->tex_width);
	rect[3] = imin(dst_y + m->page_height, m->tex_height);
	if (m->lmtex_mapped)
		lpsm->rtx(m->e->rd->mem, &m->lm_off, rect,
			m->lmtex_map.bits + dst_y * m->lmtex_map.pitch + dst_x * (int)sizeof(u32), m->lmtex_map.pitch, m->TEXA);
	else
	{
		/* Slow for DX11 (page_width * 4 still 32-byte aligned for AVX) */
		const int pitch = m->page_width * (int)sizeof(u32);
		lpsm->rtx(m->e->rd->mem, &m->lm_off, rect, m->e->rd->scratch, pitch, m->TEXA);
		memcpy(&tr, rect, sizeof(tr));
		m->lmtex->m_ops->update(m->lmtex, &tr, m->e->rd->scratch, pitch, 0);
	}

	/* the texture to the target */
	rectf(&s, (float)rect[0] / (float)m->lmtex->m_size.x, (float)rect[1] / (float)m->lmtex->m_size.y,
		(float)rect[2] / (float)m->lmtex->m_size.x, (float)rect[3] / (float)m->lmtex->m_size.y);
	rectf(&d, (float)rect[0] * m->scale, (float)rect[1] * m->scale, (float)rect[2] * m->scale, (float)rect[3] * m->scale);
	queue_rect(&m->queue[m->count++], m->lmtex, &s, &d, m->scale != 1.0f);
}

#define PAGE_DONE(d, n) (((d)[(n) / 8] & (1u << ((n) % 8))) != 0)
#define SET_DONE(d, n) ((d)[(n) / 8] |= (u8)(1u << ((n) % 8)))

/* The pages of t from page_num (at page_x, page_y) copied in: as many as
 * its width allows when TBW matches; none when its surface offset is not
 * to be had */
static void copy_target(merge* m, gs_tc_target* t, u8* done, int page_num, int page_x, int page_y, u32 start_block,
	int width_in_pages, int height_in_pages)
{
	const GIFRegTEX0* const TEX0 = m->TEX0;
	const gs_psm_attr* const psm = &gs_psm[TEX0->PSM];
	const int row_page_increment = TEX0->TBW;
	gs_texture* const ttex = tex_of(t->m_texture);
	/* (one page at a time past the TBW) */
	const bool copy_multiple_pages = t->m_TEX0.TBW == TEX0->TBW && page_x < row_page_increment;
	int src_rect[4], t_rect[4], b2a[4];
	int available_pages_x = 1, available_pages_y = 1;
	int src_x_end, src_y_end, src_y, dst_y, current_copy_page, copy_page_y;
	bool linear;

	src_rect[0] = 0;
	src_rect[1] = 0;
	src_rect[2] = psm->pgs.x;
	src_rect[3] = psm->pgs.y;
	if (copy_multiple_pages)
	{
		available_pages_x = row_page_increment - page_x;
		available_pages_y = height_in_pages - page_y;
		src_rect[2] = available_pages_x * m->page_width;
		src_rect[3] = available_pages_y * m->page_height;
	}

	/* From 0, not the valid rect's corner: surface offsets go haywire
	 * from another (Guitar Hero's player meshes and Aqua Teen Hunger
	 * Force do not touch the corner) */
	gs_v4i_storeu(t_rect, t->m_valid);
	t_rect[0] = 0;
	t_rect[1] = 0;

	if (start_block > t->m_base_block)
	{
		gs_tc_area a, b;
		gs_tc_surface_offset so;
		a.psm = TEX0->PSM;
		a.bp = start_block;
		a.bw = TEX0->TBW;
		memcpy(a.rect, src_rect, sizeof(a.rect));
		b.psm = t->m_TEX0.PSM;
		b.bp = t->m_base_block;
		b.bw = t->m_TEX0.TBW;
		memcpy(b.rect, t_rect, sizeof(b.rect));
		so = gs_tc_surface_offset_find(m->e->offsets, &a, &b);
		if (!so.is_valid)
			return;
		memcpy(b2a, so.b2a, sizeof(b2a));
	}
	else
	{
		gs_recti c, bb;
		memcpy(&c, src_rect, sizeof(c));
		memcpy(&bb, t_rect, sizeof(bb));
		gs_recti_clamp_into(&c, &bb);
		memcpy(b2a, &c, sizeof(b2a));
	}

	/* What the target has (not past its end) */
	if (copy_multiple_pages)
	{
		available_pages_x = imin(available_pages_x, ((b2a[2] - b2a[0]) + (psm->pgs.x - 1)) / psm->pgs.x);
		available_pages_y = imin(available_pages_y, ((b2a[3] - b2a[1]) + (psm->pgs.y - 1)) / psm->pgs.y);
	}

	/* (maybe not a whole page valid) */
	linear = m->scale != t->m_scale;
	src_x_end = b2a[2];
	src_y_end = b2a[3];
	src_y = b2a[1];
	dst_y = page_y * m->page_height;
	current_copy_page = page_num;
	for (copy_page_y = 0; copy_page_y < available_pages_y; copy_page_y++)
	{
		const int wanted_height = imin(m->tex_height - dst_y, m->page_height);
		const int copy_height = imin(src_y_end - src_y, wanted_height);
		int src_x = b2a[0];
		int dst_x = page_x * m->page_width;
		int row_page = current_copy_page;
		int copy_page_x;
		if (src_y >= src_y_end)
			break;
		for (copy_page_x = 0; copy_page_x < available_pages_x; copy_page_x++)
		{
			if (src_x >= src_x_end)
				break;
			if (!PAGE_DONE(done, row_page))
			{
				/* (a page not wholly valid) */
				const int wanted_width = imin(m->tex_width - dst_x, m->page_width);
				const int copy_width = imin(src_x_end - src_x, wanted_width);
				gs_rectf s, d;
				SET_DONE(done, row_page);

				/* The missing parts preloaded (a valid rect not page aligned) */
				if (m->e->preload_frame && (copy_width < wanted_width || copy_height < wanted_height))
					preload_page(m, dst_x, dst_y);

				rectf(&s, (float)src_x * t->m_scale / (float)ttex->m_size.x, (float)src_y * t->m_scale / (float)ttex->m_size.y,
					(float)(src_x + copy_width) * t->m_scale / (float)ttex->m_size.x,
					(float)(src_y + copy_height) * t->m_scale / (float)ttex->m_size.y);
				rectf(&d, (float)dst_x * m->scale, (float)dst_y * m->scale, (float)(dst_x + copy_width) * m->scale,
					(float)(dst_y + copy_height) * m->scale);
				queue_rect(&m->queue[m->count++], ttex, &s, &d, linear);
			}
			row_page++;
			src_x += m->page_width;
			dst_x += m->page_width;
		}
		current_copy_page += width_in_pages;
		src_y += m->page_height;
		dst_y += m->page_height;
	}
}

gs_tc_source* gs_tc_create_merged_source(const gs_tc_sources_env* e, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, gs_tc_region region, float scale)
{
	return gs_tc_create_merged_source_at(e, TEX0, TEXA, region, scale, TEX0.TBP0);
}

gs_tc_source* gs_tc_create_merged_source_at(const gs_tc_sources_env* e, GIFRegTEX0 TEX0, GIFRegTEXA TEXA,
	gs_tc_region region, float scale, u32 base_block)
{
	/* TBW for the width would do but for Destroy All Humans 2: TBW 10,
	 * sampling 64 through 703, the next row at the end */
	const int tex_width = imax(64 * (int)TEX0.TBW, gs_tc_region_max_x(region));
	const int tex_height = gs_tc_region_has_y(region) ? gs_tc_region_max_y(region) - gs_tc_region_min_y(region) : (1 << TEX0.TH);
	const int scaled_width = (int)((float)tex_width * scale);
	const int scaled_height = (int)((float)tex_height * scale);
	const gs_psm_attr* const psm = &gs_psm[TEX0.PSM];
	/* (the end block the size makes) */
	const gs_offset end_off = gs_offset_make(&psm->info, base_block, TEX0.TBW, TEX0.PSM);
	const u32 end_block = base_block >= GS_MAX_BLOCKS ?
							  gs_offset_bn_nowrap(&end_off, tex_width - 1, tex_height - 1) & (e->rd->mem->m_vm_bytes / 256u - 1u) :
							  gs_offset_bn(&end_off, tex_width - 1, tex_height - 1);
	const int page_blocks = 32;
	/* (pages a row: maybe fewer than the width's) */
	const int page_block_increment = (int)TEX0.TBW * page_blocks;
	const int width_in_pages = (tex_width + (psm->pgs.x - 1)) / psm->pgs.x;
	const int height_in_pages = (tex_height + (psm->pgs.y - 1)) / psm->pgs.y;
	const int num_pages = width_in_pages * height_in_pages;
	u8* const done = (u8*)gs_scratch_at(&s_done, (size_t)(num_pages + 7) / 8);
	/* (twice: a page may be preloaded as well) */
	gs_multi_stretch_rect* const queue =
		(gs_multi_stretch_rect*)gs_scratch_at(&s_queue, sizeof(gs_multi_stretch_rect) * (size_t)num_pages * 2);
	u32 start_TBP0 = base_block, current_TBP0 = base_block;
	int page_x = 0, page_y = 0, page_num;
	gs_texture* dtex;
	gs_tc_source* src;
	gs_offset off;
	merge m;

	if (!done || !queue)
		return NULL;
	memset(done, 0, (size_t)(num_pages + 7) / 8);
	memset(&m, 0, sizeof(m));
	m.e = e;
	m.TEX0 = &TEX0;
	m.TEXA = &TEXA;
	m.lm_off = gs_offset_make(&psm->info, base_block, TEX0.TBW, TEX0.PSM);
	m.scale = scale;
	m.page_width = psm->pgs.x;
	m.page_height = psm->pgs.y;
	m.tex_width = tex_width;
	m.tex_height = tex_height;
	m.queue = queue;

	/* The texture's pages: the targets over them copied in, batched; the
	 * others, preloading, from local memory */
	for (page_num = 0; page_num < num_pages; page_num++)
	{
		const u32 this_start_block = current_TBP0;
		const u32 this_end_block = (current_TBP0 + page_blocks) - 1;
		bool found = false;

		if (!PAGE_DONE(done, page_num))
		{
			gs_fast_list* const l = e->lists[GS_TC_RENDER_TARGET];
			u16 i;
			for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
			{
				gs_tc_target* const t = *(gs_tc_target**)gs_fast_list_data(l, i);
				if (this_start_block >= t->m_base_block && this_end_block <= t->m_end_block &&
					gs_util_has_compatible_bits(t->m_TEX0.PSM, TEX0.PSM))
				{
					/* (no surface offset: the page is left, not preloaded) */
					copy_target(&m, t, done, page_num, page_x, page_y, this_start_block, width_in_pages, height_in_pages);
					found = true;
					break;
				}
			}
			if (!found && e->preload_frame)
			{
				SET_DONE(done, page_num);
				preload_page(&m, page_x * m.page_width, page_y * m.page_height);
			}
		}

		current_TBP0 += page_blocks;
		page_x++;
		if (page_x == width_in_pages)
		{
			start_TBP0 += page_block_increment;
			current_TBP0 = start_TBP0;
			page_x = 0;
			page_y++;
		}
	}

	/* (nothing found: none) */
	if (m.count == 0)
		return NULL;

	if (m.lmtex_mapped)
		m.lmtex->m_ops->unmap(m.lmtex);

	/* everything drawn into one target, batched by texture */
	dtex = gs_device_create_render_target(g_gs_device_c, scaled_width, scaled_height, GS_TEX_COLOR, true);
	if (!dtex)
	{
		/* (local memory's texture goes with the merge) */
		if (m.lmtex)
			gs_device_recycle(g_gs_device_c, m.lmtex);
		return NULL;
	}
	*e->source_memory += tex_bytes(dtex);
	gs_stable_group(queue, m.count, sizeof(*queue), same_batch);
	draw_rects(queue, m.count, dtex, GS_SHADER_CONVERT_COPY);

	if (m.lmtex)
		gs_device_recycle(g_gs_device_c, m.lmtex);

	src = gs_tc_source_new(&TEX0, &TEXA);
	if (src)
		gs_tc_surface_set_backing((gs_tc_surface*)src, base_block, e->rd->mem->m_vm_bytes);
	if (!src)
	{
		/* (out of the count it went into) */
		*e->source_memory -= tex_bytes(dtex);
		gs_device_recycle(g_gs_device_c, dtex);
		return NULL;
	}
	src->m_texture = (GS_TC_TEX*)dtex;
	src->m_scale = scale;
	src->m_unscaled_size.x = tex_width;
	src->m_unscaled_size.y = tex_height;
	src->m_end_block = end_block;
	src->m_target = true;

	/* Its pages by its size (SetPages would take TW/TH, maybe wrong) */
	off = gs_offset_make(&psm->info, base_block, TEX0.TBW, TEX0.PSM);
	gs_offset_page_looper(&src->m_pages, &off, 0, 0, tex_width, tex_height);
	gs_tc_source_map_add(e->src, src);
	return src;
}
