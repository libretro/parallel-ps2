/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's addressing and primitive helpers (was gs_util.cpp).
 * tests/pgs/pgs_util_equiv holds this to that C++. */

#include <float.h>
#include <math.h>
#include <string.h>
#include <compat/intrinsics.h>

#include "pgs_util.h"
#include "shaders/swizzle_utils.h"
#include "pgs_vertex_kernels.h"
#include "../../GSDepthAddress.h"

/* --- the registers' fields, from their 64 bits --- */
#define PGS_REG(bits, shift, width) ((uint32_t)(((bits) >> (shift)) & ((1u << (width)) - 1u)))

#define PGS_TEX0_TBP0(r) PGS_REG(r, 0, 14)
#define PGS_TEX0_TBW(r)  PGS_REG(r, 14, 6)
#define PGS_TEX0_PSM(r)  PGS_REG(r, 20, 6)
#define PGS_TEX0_TW(r)   PGS_REG(r, 26, 4)
#define PGS_TEX0_TH(r)   PGS_REG(r, 30, 4)

#define PGS_TEX1_MXL(r)  PGS_REG(r, 2, 3)

/* a texture's largest size (log2) and most levels */
#define PGS_TEX_MAX_SIZE_LOG2 10u
#define PGS_TEX_MAX_LEVELS    7u

#define PGS_CLAMP_WMS(r)  PGS_REG(r, 0, 2)
#define PGS_CLAMP_WMT(r)  PGS_REG(r, 2, 2)
#define PGS_CLAMP_MINU(r) PGS_REG(r, 4, 10)
#define PGS_CLAMP_MAXU(r) PGS_REG(r, 14, 10)
#define PGS_CLAMP_MINV(r) PGS_REG(r, 24, 10)
#define PGS_CLAMP_MAXV(r) PGS_REG(r, 34, 10)

#define PGS_PRIM_PRIM(r) PGS_REG(r, 0, 3)
#define PGS_PRIM_TME(r)  PGS_REG(r, 4, 1)
#define PGS_PRIM_FGE(r)  PGS_REG(r, 5, 1)
#define PGS_PRIM_AA1(r)  PGS_REG(r, 7, 1)
#define PGS_PRIM_FST(r)  PGS_REG(r, 8, 1)

/* CLAMP's wrap modes */
#define PGS_CLAMP_REGION_CLAMP  2u
#define PGS_CLAMP_REGION_REPEAT 3u

/* PRIM's kinds that never antialias */
#define PGS_PRIM_POINT  0u
#define PGS_PRIM_SPRITE 6u

/* the bytes of a page */
#define PGS_PAGE_SIZE (8u * 1024u)

static uint32_t pgs_min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint32_t pgs_max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }

uint32_t pgs_psm_word_write_mask(uint32_t psm)
{
	switch (psm)
	{
	case PSMCT24:
	case PSMZ24:
		return 0xffffffu;
	case PSMT8H:
		return 0xffu << 24;
	case PSMT4HL:
		return 0xfu << 24;
	case PSMT4HH:
		return 0xfu << 28;
	default:
		return UINT32_MAX;
	}
}

pgs_extent1d pgs_compute_effective_texture_extent(uint32_t extent, uint32_t wrap_mode, uint32_t lo, uint32_t hi,
	uint32_t levels)
{
	pgs_extent1d r;
	uint32_t base = 0;

	/* try to make an optimized region texture */
	if (wrap_mode == PGS_CLAMP_REGION_CLAMP)
	{
		lo     = pgs_min_u32(lo, hi);
		extent = pgs_max_u32(hi, lo) - lo + 1;

		if (levels > 1)
		{
			const uint32_t max_level = levels - 1;
			const uint32_t mask      = (1u << max_level) - 1u;

			/* extent and lo snapped so that no mip level used has an
			 * odd size */
			extent += lo & mask;
			lo &= ~mask;
			extent = (extent + mask) & ~mask;
		}

		base = lo;
	}
	else if (wrap_mode == PGS_CLAMP_REGION_REPEAT)
	{
		const uint32_t msk = lo;
		const uint32_t fix = hi;

		if (msk == 0)
		{
			extent = 1;
			base   = fix;
		}
		else
		{
			const uint32_t msk_msb = compat_highbit_u32(msk);
			const uint32_t fix_lsb = fix ? (uint32_t)compat_ctz(fix) : 32u;

			/* with LSB > MSB, (x & A) | B is (x & A) + B */
			if (fix_lsb > msk_msb)
			{
				extent = pgs_min_u32(1u << (msk_msb + 1), extent);
				base   = fix;
			}
		}
	}

	r.base   = base;
	r.extent = extent;
	return r;
}

pgs_texture_rect pgs_compute_effective_texture_rect(uint64_t tex0, uint64_t tex1, uint64_t clamp)
{
	const uint32_t width_log2  = pgs_min_u32(PGS_TEX0_TW(tex0), PGS_TEX_MAX_SIZE_LOG2);
	const uint32_t height_log2 = pgs_min_u32(PGS_TEX0_TH(tex0), PGS_TEX_MAX_SIZE_LOG2);
	const uint32_t max_levels  = pgs_min_u32(PGS_TEX_MAX_LEVELS, pgs_min_u32(width_log2, height_log2) + 1u);
	pgs_texture_rect rect;
	pgs_extent1d u, v;

	rect.levels = pgs_min_u32(PGS_TEX1_MXL(tex1) + 1u, max_levels);
	u = pgs_compute_effective_texture_extent(1u << width_log2, PGS_CLAMP_WMS(clamp), PGS_CLAMP_MINU(clamp),
		PGS_CLAMP_MAXU(clamp), rect.levels);
	v = pgs_compute_effective_texture_extent(1u << height_log2, PGS_CLAMP_WMT(clamp), PGS_CLAMP_MINV(clamp),
		PGS_CLAMP_MAXV(clamp), rect.levels);
	rect.x      = u.base;
	rect.y      = v.base;
	rect.width  = u.extent;
	rect.height = v.extent;
	return rect;
}

void pgs_compute_has_potential_feedback(uint64_t tex0, uint64_t clamp, uint64_t frame, uint64_t zbuf,
	uint32_t pages_in_vram, int *color_feedback, int *depth_feedback, uint32_t physical_texture_base)
{
	uint32_t fb_base_page = gs_frame_page_decode((uint32_t)frame, pages_in_vram * PGS_PAGE_ALIGNMENT_BYTES);
	uint32_t z_base_page  = gs_depth_page_decode((uint32_t)zbuf, pages_in_vram * PGS_PAGE_ALIGNMENT_BYTES);
	const uint32_t psm           = PGS_TEX0_PSM(tex0);
	const uint32_t row_length_64 = PGS_TEX0_TBW(tex0);
	const LocalDataStructure layout = get_data_structure(psm);
	const uint32_t page_stride   = psm == PSMT4 || psm == PSMT8 ? (row_length_64 >> 1) : row_length_64;
	uint32_t width               = 1u << PGS_TEX0_TW(tex0);
	uint32_t height              = 1u << PGS_TEX0_TH(tex0);
	const pgs_extent1d u_extent  = pgs_compute_effective_texture_extent(
		width, PGS_CLAMP_WMS(clamp), PGS_CLAMP_MINU(clamp), PGS_CLAMP_MAXU(clamp), 1);
	const pgs_extent1d v_extent  = pgs_compute_effective_texture_extent(
		height, PGS_CLAMP_WMT(clamp), PGS_CLAMP_MINV(clamp), PGS_CLAMP_MAXV(clamp), 1);
	uint32_t base_block, base_page, fb_base_block, z_base_block, last_page_x, last_page_y, last_page;

	/* region clamps may reach past the texture */
	width  = u_extent.base + u_extent.extent;
	height = v_extent.base + v_extent.extent;

	/* a stride under the texture's width: the area sampled is likely
	 * smaller. Only for an obvious dummy width such as 1024; under it,
	 * a texture that should have been partial feedback would not be,
	 * with many false hazards. */
	if (width >= 1024 && row_length_64)
		width = pgs_min_u32(width, row_length_64 * PGS_BUFFER_WIDTH_SCALE);

	base_block = physical_texture_base == ~0u ? PGS_TEX0_TBP0(tex0) : physical_texture_base;
	base_page  = base_block / PGS_BLOCKS_PER_PAGE;

	fb_base_block = fb_base_page * PGS_BLOCKS_PER_PAGE;
	z_base_block  = z_base_page * PGS_BLOCKS_PER_PAGE;

	/* VRAM taken to wrap around (not known for certain the PS2 does) */
	if (fb_base_block < base_block)
		fb_base_page += pages_in_vram;
	if (z_base_block < base_block)
		z_base_page += pages_in_vram;

	last_page_x = (width - 1) >> layout.page_width_log2;
	last_page_y = (height - 1) >> layout.page_height_log2;
	last_page   = base_page + last_page_x + last_page_y * page_stride;
	/* a misaligned base may straddle one more (accuracy not needed) */
	if (base_block % PGS_BLOCKS_PER_PAGE)
		last_page++;

	last_page -= base_page;
	fb_base_page -= base_page;
	z_base_page -= base_page;

	*color_feedback = last_page >= fb_base_page;
	*depth_feedback = last_page >= z_base_page;
}

int pgs_texture_uv_page_rect(uint32_t base_block, uint64_t tex0, const ivec4 *uv_bb, pgs_page_rect *rect)
{
	const uint32_t psm    = PGS_TEX0_PSM(tex0);
	const LocalDataStructure layout = get_data_structure(psm);
	const uint32_t stride = PGS_TEX0_TBW(tex0) >> (psm == PSMT4 || psm == PSMT8 ? 1 : 0);
	uint32_t min_x, min_y;

	if (stride == 0 || uv_bb->x < 0 || uv_bb->y < 0)
		return 0;
	min_x = (uint32_t)uv_bb->x >> layout.page_width_log2;
	min_y = (uint32_t)uv_bb->y >> layout.page_height_log2;
	rect->base_page   = base_block / PGS_BLOCKS_PER_PAGE + min_y * stride + min_x;
	rect->page_width  = ((uint32_t)uv_bb->z >> layout.page_width_log2) - min_x + 1 +
		((base_block & (PGS_BLOCKS_PER_PAGE - 1)) != 0 ? 1 : 0);
	rect->page_height = ((uint32_t)uv_bb->w >> layout.page_height_log2) - min_y + 1;
	rect->page_stride = stride;
	rect->block_mask  = ~0u;
	rect->write_mask  = ~0u;
	return 1;
}

int pgs_texture_region_page_rect(uint32_t base_block, const ivec4 *uv_bb, const pgs_potential_feedback *feedback,
	int checked, pgs_page_rect *rect)
{
	const uint32_t max_page_x = (uint32_t)uv_bb->z >> feedback->page_width_log2;
	const uint32_t max_page_y = (uint32_t)uv_bb->w >> feedback->page_height_log2;

	/* (no need to go over the pages when none can collide: safe only once
	 * they were gone through and the buffer did not move since) */
	if (checked && max_page_x + max_page_y * feedback->page_stride <= feedback->max_safe_page)
		return 0;

	/* (clamped, so the texture is not invalidated falsely) */
	rect->base_page   = base_block / PGS_BLOCKS_PER_PAGE;
	rect->page_width  = max_page_x + 1 + feedback->width_bias;
	rect->page_height = max_page_y + 1;
	rect->page_stride = feedback->page_stride;
	rect->block_mask  = ~0u;
	rect->write_mask  = ~0u;
	return 1;
}

void pgs_texture_level_page_rects(const uint32_t rect[4], uint32_t levels, const pgs_texture_level *level,
	uint32_t psm, pgs_page_rect *out)
{
	uint32_t l;
	for (l = 0; l < levels; l++)
		out[l] = pgs_compute_page_rect(level[l].base, rect[0] >> l, rect[1] >> l, rect[2] >> l, rect[3] >> l,
			level[l].stride, psm);
}

int pgs_state_is_z_sensitive(uint64_t test, uint64_t zbuf)
{
	/* TEST: ATE 0, ATST 1:3, AFAIL 12:2, ZTE 16, ZTST 17:2; ZBUF: ZMSK 32 */
	const uint32_t ate = PGS_REG(test, 0, 1), atst = PGS_REG(test, 1, 3), afail = PGS_REG(test, 12, 2);
	if (!PGS_REG(test, 16, 1))
		return 0;
	/* (depth read) */
	if (PGS_REG(test, 17, 2) > 1u)
		return 1;
	/* (depth written; ZTST NEVER is a degenerate draw, not here) */
	return !(ate && atst == ATST_NEVER && afail != AFAIL_ZB_ONLY) && !PGS_REG(zbuf, 32, 1);
}

pgs_page_rect pgs_compute_buffer_page_rect(uint32_t base_page, const ivec4 *bb, uint32_t page_width_log2,
	uint32_t page_height_log2, uint32_t fbw, uint32_t block_psm, uint32_t write_psm)
{
	const int32_t x0 = bb->x >> (int32_t)page_width_log2, y0 = bb->y >> (int32_t)page_height_log2;
	const int32_t x1 = bb->z >> (int32_t)page_width_log2, y1 = bb->w >> (int32_t)page_height_log2;
	pgs_page_rect rect;

	/* (sub-page tracking only within a page: it costs more to set up) */
	if (x0 == x1 && y0 == y1)
		return pgs_compute_page_rect(base_page * (PGS_PAGE_SIZE / 256), (uint32_t)bb->x, (uint32_t)bb->y,
			(uint32_t)(bb->z - bb->x + 1), (uint32_t)(bb->w - bb->y + 1), fbw, block_psm);

	rect.page_width  = (uint32_t)(x1 - x0 + 1);
	rect.page_height = (uint32_t)(y1 - y0 + 1);
	rect.page_stride = fbw;
	rect.base_page   = base_page + (uint32_t)x0 + (uint32_t)y0 * fbw;
	rect.block_mask  = ~0u;
	rect.write_mask  = pgs_psm_word_write_mask(write_psm);
	return rect;
}

pgs_page_rect pgs_compute_page_rect(uint32_t base_256, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
	uint32_t row_length_64, uint32_t psm)
{
	const uint32_t blocks_per_page = PGS_PAGE_SIZE / 256;
	pgs_page_rect rect;
	LocalDataStructure layout;
	uint32_t page_stride, fixed_page_offset_x, fixed_page_offset_y, block_offset, max_block_x, max_block_y;
	int single_page_rect;

	memset(&rect, 0, sizeof(rect));
	if (!width || !height)
		return rect;

	/* pages are 64x32, 64x64, 128x64 and 128x128 for 32, 16, 8 and 4 bits */
	page_stride = psm == PSMT4 || psm == PSMT8 ? (row_length_64 >> 1) : row_length_64;
	layout      = get_data_structure(psm);

	rect.base_page   = base_256 / blocks_per_page;
	rect.page_stride = page_stride;
	rect.write_mask  = pgs_psm_word_write_mask(psm);

	fixed_page_offset_x = x >> layout.page_width_log2;
	fixed_page_offset_y = y >> layout.page_height_log2;
	rect.base_page += fixed_page_offset_x + page_stride * fixed_page_offset_y;
	x -= fixed_page_offset_x << layout.page_width_log2;
	y -= fixed_page_offset_y << layout.page_height_log2;

	/* an offset pages cannot account for is more width and height; with
	 * no straddle, the lower blocks can be masked out */
	width += x;
	height += y;

	rect.page_width  = ((width - 1) >> layout.page_width_log2) + 1;
	rect.page_height = ((height - 1) >> layout.page_height_log2) + 1;

	/* a base not page aligned may straddle: the overlap considered */
	block_offset = base_256 % blocks_per_page;

	/* the highest block seen in the spill region */
	max_block_x = ((width - 1) >> layout.block_width_log2) % blocks_per_page;
	max_block_y = ((height - 1) >> layout.block_height_log2) % blocks_per_page;

	/* straddle within a page, and fine tracking of a one-page rect */
	single_page_rect = rect.page_width == 1 && rect.page_height == 1;

	if (block_offset != 0 || single_page_rect)
	{
		const uint32_t min_block_x = x >> layout.block_width_log2;
		const uint32_t min_block_y = y >> layout.block_height_log2;
		const uint64_t block_mask  = swizzle_block_mask_PS2(block_offset, min_block_x, min_block_y,
			max_block_x - min_block_x + 1, max_block_y - min_block_y + 1, psm);
		const uint32_t hi_mask = (uint32_t)(block_mask >> 32);
		const uint32_t lo_mask = (uint32_t)block_mask;

		if (hi_mask == 0)
		{
			/* no straddle */
			if (single_page_rect)
				rect.block_mask = lo_mask;
		}
		else if (single_page_rect && lo_mask == 0)
		{
			/* only the second page read (Z swizzles): the base moved */
			rect.base_page++;
			rect.block_mask = hi_mask;
		}
		else
		{
			/* straddle: each row of pages reaches one more */
			rect.page_width++;
		}
	}

	/* straddling pages: the whole pages taken, blocks no use then */
	if (!rect.block_mask)
		rect.block_mask = UINT32_MAX;

	return rect;
}

int pgs_triangle_is_parallelogram_candidate(const VertexPosition *pos, const VertexAttribute *attr,
	const int32_t *lo, const int32_t *hi, uint64_t prim, pgs_prim_order *out_order)
{
	const uint32_t type = PGS_PRIM_PRIM(prim);
	pgs_prim_order order;
	int32_t ab_x, ab_y, ac_x, ac_y, bc_x, bc_y;
	int64_t area, cos_angle;

	if (PGS_PRIM_AA1(prim) && type != PGS_PRIM_SPRITE && type != PGS_PRIM_POINT)
		return 0;

	/* flat Q */
	if (PGS_PRIM_FST(prim) == 0 && PGS_PRIM_TME(prim))
		if (attr[0].q != attr[1].q || attr[1].q != attr[2].q)
			return 0;

	/* flat Z */
	if (pos[0].z != pos[1].z || pos[1].z != pos[2].z)
		return 0;

	/* flat fog, if enabled */
	if (PGS_PRIM_FGE(prim))
		if (attr[0].fog != attr[1].fog || attr[1].fog != attr[2].fog)
			return 0;

	/* flat RGBA, IIP or not: it is still used, just not interpolated */
	if (attr[0].rgba != attr[1].rgba || attr[1].rgba != attr[2].rgba)
		return 0;

	ab_x = pos[1].pos.x - pos[0].pos.x;
	ab_y = pos[1].pos.y - pos[0].pos.y;
	ac_x = pos[2].pos.x - pos[0].pos.x;
	ac_y = pos[2].pos.y - pos[0].pos.y;
	bc_x = pos[2].pos.x - pos[1].pos.x;
	bc_y = pos[2].pos.y - pos[1].pos.y;
	/* products of two sides span more than 32 bits for a large triangle */
	area = (int64_t)ab_x * ac_y - (int64_t)ab_y * ac_x;
	if (area < 0)
		area = -area;
	/* only a right-angled triangle's area matches its box's */
	if (area != (int64_t)(hi[0] - lo[0]) * (hi[1] - lo[1]))
		return 0;

	if (ab_x != 0 && ab_y != 0)
	{
		/* AB the diagonal, C provoking: its corner 90 degrees, which the
		 * area alone does not make sure of */
		order.x = 2; order.y = 1; order.z = 0;
		cos_angle = (int64_t)ac_x * bc_x + (int64_t)ac_y * bc_y;
	}
	else if (ac_x != 0 && ac_y != 0)
	{
		/* AC the diagonal, B provoking: the angle at B, between BA and BC */
		order.x = 1; order.y = 2; order.z = 0;
		cos_angle = (int64_t)ab_x * bc_x + (int64_t)ab_y * bc_y;
	}
	else
	{
		/* not on the diagonal: A provoking */
		order.x = 0; order.y = 1; order.z = 2;
		cos_angle = (int64_t)ac_x * ab_x + (int64_t)ac_y * ab_y;
	}
	if (cos_angle != 0)
		return 0;

	/* the diagonal's points chosen invariantly, to match them up */
	if (pos[order.y].pos.x > pos[order.z].pos.x)
	{
		const int32_t t = order.y;
		order.y = order.z;
		order.z = t;
	}

	*out_order = order;
	return 1;
}

int pgs_triangles_form_parallelogram(const VertexPosition *pos, const VertexAttribute *attr,
	const pgs_prim_order *order, const VertexPosition *last_pos, const VertexAttribute *last_attr,
	const pgs_prim_order *last_order, uint64_t prim)
{
	const VertexPosition *const pos0 = &pos[order->x];
	const VertexPosition *const pos1 = &pos[order->y];
	const VertexPosition *const pos2 = &pos[order->z];
	const VertexAttribute *const attr0 = &attr[order->x];
	const VertexAttribute *const attr1 = &attr[order->y];
	const VertexAttribute *const attr2 = &attr[order->z];
	const VertexAttribute *const last_attr0 = &last_attr[last_order->x];
	const VertexAttribute *const last_attr1 = &last_attr[last_order->y];
	const VertexAttribute *const last_attr2 = &last_attr[last_order->z];
	ivec2 pos3;

	pos3.x = pos1->pos.x + pos2->pos.x - pos0->pos.x;
	pos3.y = pos1->pos.y + pos2->pos.y - pos0->pos.y;

	if (!pgs_ivec2_eq(&pos3, &last_pos[last_order->x].pos) || !pgs_ivec2_eq(&pos1->pos, &last_pos[last_order->y].pos)
		|| !pgs_ivec2_eq(&pos2->pos, &last_pos[last_order->z].pos))
		return 0;

	if (pos[0].z != last_pos[0].z)
		return 0;
	if (!PGS_PRIM_FST(prim) && PGS_PRIM_TME(prim) && attr[0].q != last_attr[0].q)
		return 0;
	if (PGS_PRIM_FGE(prim) && attr[0].fog != last_attr[0].fog)
		return 0;
	if (attr[0].rgba != last_attr[0].rgba)
		return 0;

	if (PGS_PRIM_TME(prim))
	{
		if (PGS_PRIM_FST(prim))
		{
			uint16_t uv3[2];
			uv3[0] = (uint16_t)(attr1->uv.x + attr2->uv.x - attr0->uv.x);
			uv3[1] = (uint16_t)(attr1->uv.y + attr2->uv.y - attr0->uv.y);
			if (!pgs_u16vec2_eq(uv3, &last_attr0->uv) || !pgs_u16vec2_eq(&attr1->uv, &last_attr1->uv)
				|| !pgs_u16vec2_eq(&attr2->uv, &last_attr2->uv))
				return 0;
		}
		else
		{
			/* a very small error accepted: under a subtexel at 1k x 1k.
			 * Float compares, so a NaN stays unequal to itself. The
			 * divide by Q needs no guard: nothing becomes an integer,
			 * a zero Q with a nonzero numerator is an infinity that
			 * fails, and a zero numerator a NaN that passes, rightly,
			 * since a zero numerator IS the parallelogram condition. A
			 * NaN Q never gets here: the flat-Q compares rejected it. */
			const float st3_error_x =
				(float)fabs((attr2->st.x + attr1->st.x - attr0->st.x - last_attr0->st.x) / attr0->q);
			const float st3_error_y =
				(float)fabs((attr2->st.y + attr1->st.y - attr0->st.y - last_attr0->st.y) / attr0->q);

			if (attr1->st.x != last_attr1->st.x || attr1->st.y != last_attr1->st.y || attr2->st.x != last_attr2->st.x
				|| attr2->st.y != last_attr2->st.y || st3_error_x > 1e-4f || st3_error_y > 1e-4f)
				return 0;
		}
	}

	return 1;
}

/* --- the renderer's small decisions ---------------------------------- */

#define PGS_BITBLTBUF_SPSM(r) PGS_REG(r, 24, 6)
#define PGS_BITBLTBUF_DPSM(r) PGS_REG(r, 56, 6)
#define PGS_TRXPOS_DSAX(r)    PGS_REG(r, 32, 11)
#define PGS_TRXPOS_DSAY(r)    PGS_REG(r, 48, 11)
#define PGS_TRXREG_RRW(r)     PGS_REG(r, 0, 12)
#define PGS_TRXREG_RRH(r)     PGS_REG(r, 32, 12)
#define PGS_TRXDIR_XDIR(r)    PGS_REG(r, 0, 2)

uint32_t pgs_effective_z_psm(uint32_t color_psm, uint32_t depth_psm)
{
	/* Somewhat speculative: mostly a colour-swizzled frame with depth
	 * wanting the depth swizzle, or the reverse. (Group 2, CT16 and Z16,
	 * is left alone: fixing it up only seems to cause trouble.) */
	if (color_psm == (uint32_t)PSMCT32 || color_psm == (uint32_t)PSMCT24 || color_psm == (uint32_t)PSMCT16S)
	{
		if (depth_psm == (uint32_t)PSMCT32)
			return PSMZ32;
		if (depth_psm == (uint32_t)PSMCT24)
			return PSMZ24;
		if (depth_psm == (uint32_t)PSMCT16 || depth_psm == (uint32_t)PSMCT16S)
			return PSMZ16S;
	}
	else if (color_psm == (uint32_t)PSMZ32 || color_psm == (uint32_t)PSMZ24 || color_psm == (uint32_t)PSMZ16S)
	{
		if (depth_psm == (uint32_t)PSMZ32)
			return PSMCT32;
		if (depth_psm == (uint32_t)PSMZ24)
			return PSMCT24;
		if (depth_psm == (uint32_t)PSMZ16S || depth_psm == (uint32_t)PSMZ16)
			return PSMCT16S;
	}
	return depth_psm;
}

int pgs_copy_is_fused_nibble(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir)
{
	if (PGS_BITBLTBUF_DPSM(bitbltbuf) != (uint32_t)PSMT4)
		return 0;
	/* offsets or a size off the 8x8 block need sub-byte writes: atomics */
	if (((PGS_TRXPOS_DSAX(trxpos) | PGS_TRXPOS_DSAY(trxpos) | PGS_TRXREG_RRW(trxreg) | PGS_TRXREG_RRH(trxreg))
			& 7) != 0)
		return 0;
	/* a local copy between different depths goes the fallback way */
	if (PGS_TRXDIR_XDIR(trxdir) == (uint32_t)LOCAL_TO_LOCAL && get_bits_per_pixel(PGS_BITBLTBUF_SPSM(bitbltbuf)) != 4)
		return 0;
	return 1;
}

uint32_t pgs_copy_pipeline_key(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint64_t trxdir)
{
	return PGS_BITBLTBUF_SPSM(bitbltbuf) | PGS_BITBLTBUF_DPSM(bitbltbuf) << 8 | PGS_TRXDIR_XDIR(trxdir) << 16
		| (uint32_t)pgs_copy_is_fused_nibble(bitbltbuf, trxpos, trxreg, trxdir) << 24;
}

uint32_t pgs_clut_upload_format(uint32_t psm, uint32_t cpsm)
{
	if (psm != (uint32_t)PSMT8 && psm != (uint32_t)PSMT8H && psm != (uint32_t)PSMT4 && psm != (uint32_t)PSMT4HH
		&& psm != (uint32_t)PSMT4HL)
		return 0;
	return (cpsm == (uint32_t)PSMCT16 || cpsm == (uint32_t)PSMCT16S) ? (uint32_t)PSMCT16 : (uint32_t)PSMCT32;
}

uint32_t pgs_align_coarse_tiles(uint32_t num_tiles, uint32_t hier_binning)
{
	return (num_tiles + hier_binning - 1) & ~(hier_binning - 1);
}

uint32_t pgs_hierarchical_binning(uint32_t num_primitives, uint32_t coarse_tiles_width, uint32_t coarse_tiles_height,
	uint32_t subgroup_size, uint32_t max_invocations)
{
	uint32_t target, invocations;
	/* blits and small passes: the flat binner; small screens cannot go wide */
	if (num_primitives < 256 || coarse_tiles_width <= 4 || coarse_tiles_height <= 4)
		return 1;
	target = num_primitives < 4096 ? 2 : 4;
	invocations = subgroup_size * target * target;
	while (invocations > max_invocations)
	{
		invocations /= 4;
		target /= 2;
	}
	return target;
}

uint32_t pgs_binning_shared_1024(uint32_t hier_binning, uint32_t num_primitives)
{
	uint32_t v = num_primitives;
	if (hier_binning <= 1)
		return 1;
	/* next power of two */
	v--;
	v |= v >> 16;
	v |= v >> 8;
	v |= v >> 4;
	v |= v >> 2;
	v |= v >> 1;
	return (v + 1 + 1023u) / 1024u;
}

uint32_t pgs_binning_blend_demote(int allow, const StateVector *states, uint32_t num_states)
{
	uint32_t i;
	if (!allow)
		return 0;
	for (i = 0; i < num_states; i++)
		if ((states[i].blend_mode & BLEND_MODE_ABE_BIT) == 0)
			return 0;
	return 32;
}

int pgs_instance_might_field_render(uint32_t base_y, uint32_t coarse_tiles_height, uint32_t coarse_tile_size_log2)
{
	/* (a shaky heuristic: it cannot catch every case) */
	return base_y + (coarse_tiles_height << coarse_tile_size_log2) <= 256;
}

/* --- instances of a render pass that collide -------------------------- */

/* (page wrap not taken into account) */
static int pgs_page_rects_overlap(const pgs_page_rect *a, const pgs_page_rect *b)
{
	const uint32_t a_end = a->base_page + (a->page_height - 1) * a->page_stride + a->page_width - 1;
	const uint32_t b_end = b->base_page + (b->page_height - 1) * b->page_stride + b->page_width - 1;
	return pgs_max_u32(a->base_page, b->base_page) <= pgs_min_u32(a_end, b_end);
}

int pgs_instance_hazard_mask(const pgs_page_rect *fb_rects, const pgs_page_rect *z_rects, const uint8_t *z_flags,
	uint32_t num_instances, uint8_t *mask)
{
	int has_hazard = 0;
	uint32_t i, j;
	for (i = 0; i < num_instances; i++)
		mask[i] = 0;
	for (i = 0; i < num_instances; i++)
	{
		const int a_reads_z = (z_flags[i] & PGS_INSTANCE_Z_SENSITIVE) != 0;
		for (j = i + 1; j < num_instances; j++)
		{
			const int b_reads_z = (z_flags[j] & PGS_INSTANCE_Z_SENSITIVE) != 0;
			if (pgs_page_rects_overlap(&fb_rects[i], &fb_rects[j])
				|| (b_reads_z && pgs_page_rects_overlap(&fb_rects[i], &z_rects[j]))
				|| (a_reads_z && pgs_page_rects_overlap(&fb_rects[j], &z_rects[i]))
				|| (a_reads_z && b_reads_z && ((z_flags[i] | z_flags[j]) & PGS_INSTANCE_Z_WRITE) != 0
					&& pgs_page_rects_overlap(&z_rects[i], &z_rects[j])))
			{
				mask[i] = (uint8_t)(mask[i] | (1u << j));
				mask[j] = (uint8_t)(mask[j] | (1u << i));
				has_hazard = 1;
			}
		}
	}
	return has_hazard;
}

/* --- a texture as its upload sees it --------------------------------- */

#define PGS_TEX0_TCC_SHIFT  34
#define PGS_TEX0_TFX_SHIFT  35
#define PGS_TEX0_CBP_SHIFT  37
#define PGS_TEX0_CPSM_SHIFT 51
#define PGS_TEX0_CSM_SHIFT  55
#define PGS_TEX0_CSA_SHIFT  56
#define PGS_TEX0_CLD_SHIFT  61
#define PGS_TEX0_FIELD(shift, width) ((((uint64_t)1 << (width)) - 1) << (shift))
#define PGS_TEX0_CPSM(r) PGS_REG(r, PGS_TEX0_CPSM_SHIFT, 4)
#define PGS_TEX0_CSA(r)  PGS_REG(r, PGS_TEX0_CSA_SHIFT, 5)

uint32_t pgs_texture_upload_tex0(uint64_t tex0, uint64_t *upload_tex0, int *uses_texa)
{
	const uint32_t psm = PGS_TEX0_PSM(tex0);
	uint32_t cpsm      = PGS_TEX0_CPSM(tex0);
	uint32_t csa_mask  = 0;

	/* a CT24 palette, which the GS does not have, read as CT32 */
	if (cpsm == (uint32_t)PSMCT24)
	{
		cpsm = PSMCT32;
		tex0 = (tex0 & ~PGS_TEX0_FIELD(PGS_TEX0_CPSM_SHIFT, 4)) | (uint64_t)cpsm << PGS_TEX0_CPSM_SHIFT;
	}

	*uses_texa = 0;
	if (is_palette_format(psm))
	{
		/* (CT32 and CT16(S) the only palette formats) */
		if (cpsm != (uint32_t)PSMCT32)
			*uses_texa = 1;
		else
			tex0 &= ~((uint64_t)16 << PGS_TEX0_CSA_SHIFT);

		csa_mask = (psm == (uint32_t)PSMT8 || psm == (uint32_t)PSMT8H) ? 0xffffu : 1u;
		csa_mask <<= PGS_TEX0_CSA(tex0);

		/* 32-bit colour reads the upper bank as well */
		if (cpsm == (uint32_t)PSMCT32)
		{
			csa_mask &= 0xffffu;
			csa_mask |= csa_mask << 16;
		}
	}
	else
	{
		/* no palette to care about */
		tex0 &= ~(PGS_TEX0_FIELD(PGS_TEX0_CPSM_SHIFT, 4) | PGS_TEX0_FIELD(PGS_TEX0_CSA_SHIFT, 5));
		if (psm != (uint32_t)PSMCT32 && psm != (uint32_t)PSMZ32)
			*uses_texa = 1;
	}

	/* shading's (TCC, TFX) and the palette load's (CBP, CSM, CLD) */
	tex0 &= ~(PGS_TEX0_FIELD(PGS_TEX0_TCC_SHIFT, 1) | PGS_TEX0_FIELD(PGS_TEX0_TFX_SHIFT, 2)
		| PGS_TEX0_FIELD(PGS_TEX0_CBP_SHIFT, 14) | PGS_TEX0_FIELD(PGS_TEX0_CSM_SHIFT, 1)
		| PGS_TEX0_FIELD(PGS_TEX0_CLD_SHIFT, 3));
	*upload_tex0 = tex0;
	return csa_mask;
}

/* --- a render pass's binning and sampling ---------------------------- */

uint32_t pgs_coarse_tile_size_log2(const ivec4 *bb, size_t bb_stride, uint32_t num_instances,
	uint32_t num_primitives, uint32_t sampling_rate_y_log2)
{
	const unsigned char *at = (const unsigned char *)bb;
	uint32_t binning_cost = 0;
	uint32_t size_log2;
	uint32_t i;

	for (i = 0; i < num_instances; i++)
	{
		const ivec4 *const b = (const ivec4 *)(at + i * bb_stride);
		const uint32_t tile_width  = (uint32_t)((b->z - b->x) >> PGS_FB_SWIZZLE_WIDTH_LOG2) + 1;
		const uint32_t tile_height = (uint32_t)((b->w - b->y) >> PGS_FB_SWIZZLE_HEIGHT_LOG2) + 1;
		binning_cost += tile_width * tile_height * num_primitives;
	}

	/* somewhat arbitrary: a balance of binning load */
	if (binning_cost < 10u * 1000u)
		size_log2 = 3;
	else if (binning_cost < 10u * 1000u * 1000u)
		size_log2 = 4;
	else if (binning_cost < 100u * 1000u * 1000u)
		size_log2 = 5;
	else
		size_log2 = 6;
	if (sampling_rate_y_log2 != 0 && size_log2 > 3)
		size_log2 -= 1;

	/* Keep each binning list under Granite's 64 MiB sub-allocation: a
	 * performance matter only. */
	for (i = 0; i < num_instances; i++)
	{
		const ivec4 *const b = (const ivec4 *)(at + i * bb_stride);
		const uint32_t coarse_width  = (uint32_t)((b->z - b->x) >> size_log2) + 1;
		const uint32_t coarse_height = (uint32_t)((b->w - b->y) >> size_log2) + 1;
		uint64_t list_size = (uint64_t)(coarse_width * coarse_height * num_primitives) * sizeof(uint16_t);
		while (list_size > 48u * 1024u * 1024u)
		{
			size_log2 += 1;
			list_size /= 4;
		}
	}
	return size_log2;
}

int pgs_write_mask_is_16bit_channel_slice(uint32_t psm, uint32_t color_write_mask)
{
	/* (all or nothing of a channel is not a shuffle a game means) */
	if (psm != (uint32_t)PSMCT32 && psm != (uint32_t)PSMCT24 && psm != (uint32_t)PSMZ32 && psm != (uint32_t)PSMZ24)
	{
		const uint32_t fb_mask = color_write_mask & 0xf8f8f8u;
		if (fb_mask != 0xf8f8f8u && fb_mask != 0)
			return 1;
	}
	return 0;
}

void pgs_instance_sampling_rate(int textures_super_sampled, int channel_shuffle, int z_feedback, int z_onto_frame,
	uint32_t *sampling_rate_x_log2, uint32_t *sampling_rate_y_log2)
{
	/* Super-sampled textures (or field-aware rendering) avoid the SSAA
	 * troubles below; without them: */
	if (textures_super_sampled)
		return;
	if ((*sampling_rate_x_log2 || *sampling_rate_y_log2) && channel_shuffle)
	{
		/* a 16-bit shuffle over a 32-bit frame slices a channel: resolving
		 * that in 16 bits gives nonsense */
	}
	else if (z_feedback)
	{
		/* super-sampled Z turned to colour and down-sampled bleeds across
		 * geometry */
	}
	else if (z_onto_frame)
	{
		/* colour and Z aliased: no normal rendering to super-sample */
	}
	else
		return;
	*sampling_rate_x_log2 = 0;
	*sampling_rate_y_log2 = 0;
}

/* --- palettes drawn as lines, read from their texture ----------------- */

/* A float rounded to float at every step even where the FPU keeps more
 * (x87), so no wider intermediate decides a texel. */
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
#define PGS_STEP_FLOAT volatile float
#else
#define PGS_STEP_FLOAT float
#endif

/* The texel column a horizontal line puts on each of the pixels 0 to 7,
 * for a line from x = 0 with U u0 to x1 (1/16 pixel) with U u1 (1/16
 * texel), stepped the way the software rasterizer steps it: the start
 * truncated to 16.16, plus a step per pixel, U's rate as a float
 * truncated to 16.16 and to 21 significant bits. Returns 0 for a
 * coordinate below the texture. */
static int pgs_line_texels(int32_t x1, uint32_t u0, uint32_t u1, uint32_t *texels)
{
	PGS_STEP_FLOAT t0 = (float)(int32_t)(u0 << 12);
	PGS_STEP_FLOAT t1 = (float)(int32_t)(u1 << 12);
	PGS_STEP_FLOAT du = t1 - t0;
	PGS_STEP_FLOAT dx = (float)x1 * (1.0f / (float)PGS_SUBPIXELS);
	PGS_STEP_FLOAT dt = du / dx;
	const int32_t base = (int32_t)t0;
	int32_t sign = 0;
	int32_t step;
	float stepf;
	uint32_t bits;
	uint32_t k;

	if (!(dt > -134217728.0f && dt < 134217728.0f))
		return 0;
	/* the float's three low mantissa bits cleared, as eight steps hold */
	stepf = (float)(int32_t)dt;
	memcpy(&bits, &stepf, sizeof(bits));
	bits &= ~7u;
	memcpy(&stepf, &bits, sizeof(bits));
	step = (int32_t)stepf;
	for (k = 0; k < 8; k++)
	{
		const int32_t u = (int32_t)((uint32_t)base + (uint32_t)step * k);
		sign |= u;
		texels[k] = (uint32_t)u >> 16;
	}
	return sign >= 0;
}

/* Whether a texel coordinate reads itself under a wrap mode, for a texture
 * of 1 << size_log2 texels. */
static int pgs_texel_unwrapped(uint32_t t, uint32_t mode, uint32_t size_log2, uint32_t lo, uint32_t hi)
{
	if (size_log2 > 10)
		return 0;
	if (mode == PGS_CLAMP_REGION_CLAMP)
		return t >= lo && t <= hi;
	if (mode == PGS_CLAMP_REGION_REPEAT)
		return ((t & lo) | hi) == t && t < (1u << size_log2);
	return t < (1u << size_log2);
}

int pgs_forwarded_palette_lines(const VertexPosition *pos, const VertexAttribute *attr, uint64_t source_tex0,
	uint64_t source_clamp, const int32_t *scissor_lo, const int32_t *scissor_hi, pgs_forwarded_palette *out)
{
	/* (as recorded: each line's second vertex first) */
	const VertexPosition *const pos0 = &pos[1];
	const VertexPosition *const pos1 = &pos[0];
	const VertexPosition *const pos2 = &pos[4];
	const VertexPosition *const pos3 = &pos[3];
	const VertexAttribute *const attr0 = &attr[1];
	const VertexAttribute *const attr1 = &attr[0];
	const VertexAttribute *const attr2 = &attr[4];
	const VertexAttribute *const attr3 = &attr[3];
	uint32_t texels[16];
	uint32_t row, lo, hi, i;
	PGS_STEP_FLOAT v_float;

	/* rows 0 and 1, each from x = 0 to past the seventh pixel */
	if (pos0->pos.x != 0 || pos0->pos.y != 0 || pos1->pos.x <= 7 * PGS_SUBPIXELS || pos1->pos.y != 0
		|| pos2->pos.x != 0 || pos2->pos.y != PGS_SUBPIXELS || pos3->pos.x <= 7 * PGS_SUBPIXELS
		|| pos3->pos.y != PGS_SUBPIXELS)
		return 0;

	/* Pixels 0 to 7 of both rows and nothing else written, so the next
	 * palette drawn there replaces all of this one */
	if (scissor_lo[0] > 0 || scissor_lo[1] > 0 || scissor_hi[1] < 1 || scissor_hi[0] < 7)
		return 0;
	if (scissor_hi[0] > 7
		&& (((pos1->pos.x + PGS_SUBPIXELS - 1) >> PGS_SUBPIXEL_BITS) != 8
			|| ((pos3->pos.x + PGS_SUBPIXELS - 1) >> PGS_SUBPIXEL_BITS) != 8))
		return 0;

	/* every entry from one row of the source */
	if (attr0->uv.y != attr1->uv.y || attr0->uv.y != attr2->uv.y || attr0->uv.y != attr3->uv.y)
		return 0;
	if (PGS_TEX0_PSM(source_tex0) != (uint32_t)PSMCT32)
		return 0;

	if (!pgs_line_texels(pos1->pos.x, attr0->uv.x, attr1->uv.x, texels)
		|| !pgs_line_texels(pos3->pos.x, attr2->uv.x, attr3->uv.x, texels + 8))
		return 0;

	/* the row, stepped the same way: a constant V truncated from its float */
	v_float = (float)(int32_t)((uint32_t)attr0->uv.y << 12);
	row     = (uint32_t)(int32_t)v_float >> 16;
	if (!pgs_texel_unwrapped(row, PGS_CLAMP_WMT(source_clamp), PGS_TEX0_TH(source_tex0), PGS_CLAMP_MINV(source_clamp),
			PGS_CLAMP_MAXV(source_clamp)))
		return 0;

	lo = hi = texels[0];
	for (i = 0; i < 16; i++)
	{
		if (!pgs_texel_unwrapped(texels[i], PGS_CLAMP_WMS(source_clamp), PGS_TEX0_TW(source_tex0),
				PGS_CLAMP_MINU(source_clamp), PGS_CLAMP_MAXU(source_clamp)))
			return 0;
		lo = texels[i] < lo ? texels[i] : lo;
		hi = texels[i] > hi ? texels[i] : hi;
	}
	if (hi - lo > 255)
		return 0;

	out->row   = row;
	out->bias  = lo;
	out->width = hi - lo + 1;
	for (i = 0; i < 4; i++)
		out->x_offsets[i] = (texels[4 * i] - lo) | ((texels[4 * i + 1] - lo) << 8) | ((texels[4 * i + 2] - lo) << 16)
			| ((texels[4 * i + 3] - lo) << 24);
	return 1;
}

/* --- draws that change nothing --------------------------------------- */

#define PGS_SCISSOR_SCAX0(r) PGS_REG(r, 0, 11)
#define PGS_SCISSOR_SCAX1(r) PGS_REG(r, 16, 11)
#define PGS_SCISSOR_SCAY0(r) PGS_REG(r, 32, 11)
#define PGS_SCISSOR_SCAY1(r) PGS_REG(r, 48, 11)

#define PGS_TEST_ATE(r)   PGS_REG(r, 0, 1)
#define PGS_TEST_ATST(r)  PGS_REG(r, 1, 3)
#define PGS_TEST_AFAIL(r) PGS_REG(r, 12, 2)
#define PGS_TEST_ZTE(r)   PGS_REG(r, 16, 1)
#define PGS_TEST_ZTST(r)  PGS_REG(r, 17, 2)
#define PGS_TEST_ZTE_ENABLED 1u
#define PGS_TEST_ZTST_NEVER  0u

#define PGS_FRAME_PSM(r)   PGS_REG(r, 24, 6)
#define PGS_FRAME_FBMSK(r) ((uint32_t)((r) >> 32))
#define PGS_ZBUF_ZMSK(r)   PGS_REG(r, 32, 1)
#define PGS_ALPHA_A(r)     PGS_REG(r, 0, 2)
#define PGS_ALPHA_B(r)     PGS_REG(r, 2, 2)
#define PGS_ALPHA_D(r)     PGS_REG(r, 6, 2)
#define PGS_PRIM_ABE(r)    PGS_REG(r, 6, 1)

int pgs_draw_is_degenerate(uint64_t prim, uint64_t scissor, uint64_t test, uint64_t frame, uint64_t zbuf,
	uint64_t alpha)
{
	uint32_t fbmsk = PGS_FRAME_FBMSK(frame);
	uint32_t zmsk  = PGS_ZBUF_ZMSK(zbuf);
	const int alpha_never = PGS_TEST_ATE(test) && PGS_TEST_ATST(test) == (uint32_t)ATST_NEVER;

	/* a scissor with no area */
	if (PGS_SCISSOR_SCAX0(scissor) > PGS_SCISSOR_SCAX1(scissor)
		|| PGS_SCISSOR_SCAY0(scissor) > PGS_SCISSOR_SCAY1(scissor))
		return 1;
	/* a depth test that never passes */
	if (PGS_TEST_ZTE(test) == PGS_TEST_ZTE_ENABLED && PGS_TEST_ZTST(test) == PGS_TEST_ZTST_NEVER)
		return 1;
	/* an alpha test that never passes, its failure keeping everything */
	if (alpha_never && PGS_TEST_AFAIL(test) == (uint32_t)AFAIL_KEEP)
		return 1;

	/* What is written. A 24-bit buffer has no alpha; an alpha test that
	 * never passes is a second write mask, by what its failure writes. */
	if (PGS_FRAME_PSM(frame) == (uint32_t)PSMCT24 || PGS_FRAME_PSM(frame) == (uint32_t)PSMZ24)
		fbmsk |= 0xffu << 24;
	if (alpha_never)
	{
		switch (PGS_TEST_AFAIL(test))
		{
		case AFAIL_ZB_ONLY:
			fbmsk = UINT32_MAX;
			break;
		case AFAIL_KEEP:
			fbmsk = UINT32_MAX;
			zmsk |= 1;
			break;
		case AFAIL_FB_ONLY:
			zmsk |= 1;
			break;
		case AFAIL_RGB_ONLY:
			fbmsk |= 0xffu << 24;
			break;
		default:
			break;
		}
	}
	/* a blend giving back the destination's colour: (A - A) * C + D */
	if (PGS_PRIM_ABE(prim) && PGS_ALPHA_D(alpha) == (uint32_t)BLEND_RGB_DEST && PGS_ALPHA_A(alpha) == PGS_ALPHA_B(alpha))
		fbmsk |= 0xffffffu;

	/* (an undefined Z test leaves depth alone) */
	return fbmsk == UINT32_MAX && (zmsk || PGS_TEST_ZTE(test) != PGS_TEST_ZTE_ENABLED);
}

/* --- what a primitive reading its own frame buffer reads -------------- */

#define PGS_TEX1_MMAG(r) PGS_REG(r, 5, 1)
#define PGS_TEX1_LINEAR  1u

/* (a box this wide still takes adding and subtracting in an int32) */
#define PGS_UV_LIMIT (INT32_MAX / 2)
static int32_t pgs_uv_clamp(int32_t v)
{
	return v < INT32_MIN / 2 ? INT32_MIN / 2 : v > PGS_UV_LIMIT ? PGS_UV_LIMIT : v;
}

void pgs_compute_uv_bb(const VertexAttribute *attr, uint64_t tex0, uint64_t tex1, uint64_t prim, int quad,
	int conservative, int32_t *uv_bb, int32_t *uvs, int *needs_perspective)
{
	const uint32_t num = quad ? 2u : 3u;
	const float fwidth  = (float)((1 << PGS_TEX0_TW(tex0)) * 16);
	const float fheight = (float)((1 << PGS_TEX0_TH(tex0)) * 16);
	int32_t local_uvs[6];
	int32_t uv_min[2], uv_max[2];
	uint32_t k;

	if (needs_perspective)
		*needs_perspective = 0;
	if (!uvs)
		uvs = local_uvs;

	if (PGS_PRIM_FST(prim))
	{
		for (k = 0; k < num; k++)
		{
			uvs[2 * k + 0] = (int32_t)attr[k].uv.x;
			uvs[2 * k + 1] = (int32_t)attr[k].uv.y;
		}
	}
	else
	{
		/* Perspective rules out pixel correctness. A sprite's Q is flat:
		 * only Q0 is used. */
		if (!quad && needs_perspective)
			if (attr[0].q != attr[1].q || attr[1].q != attr[2].q)
				*needs_perspective = 1;

		/* No texel bound comes from a Q of zero or NaN: the widest box,
		 * which sends every consumer down its conservative branch. */
		if (!pgs_q_is_usable(attr[0].q) || !pgs_q_is_usable(attr[1].q)
			|| (!quad && !pgs_q_is_usable(attr[2].q)))
		{
			if (needs_perspective)
				*needs_perspective = 1;
			uv_bb[0] = INT32_MIN / 2;
			uv_bb[1] = INT32_MIN / 2;
			uv_bb[2] = PGS_UV_LIMIT;
			uv_bb[3] = PGS_UV_LIMIT;
			return;
		}

		/* S/Q can still land past an int32: the conversions saturate,
		 * then clamp to the widest box's range */
		for (k = 0; k < num; k++)
		{
			const float inv_q = 1.0f / attr[k].q;
			uvs[2 * k + 0] = pgs_uv_clamp(pgs_f32_to_i32_sat(fwidth * (attr[k].st.x * inv_q)));
			uvs[2 * k + 1] = pgs_uv_clamp(pgs_f32_to_i32_sat(fheight * (attr[k].st.y * inv_q)));
		}
	}

	pgs_pair_min2(&uvs[0], &uvs[2], uv_min);
	pgs_pair_max2(&uvs[0], &uvs[2], uv_max);
	if (!quad)
	{
		pgs_pair_min2(uv_min, &uvs[4], uv_min);
		pgs_pair_max2(uv_max, &uvs[4], uv_max);
	}

	if (conservative)
	{
		if (PGS_TEX1_MMAG(tex1) != 0)
		{
			/* linear filtering reads half a texel further */
			uv_min[0] -= 1 << (PGS_SUBPIXEL_BITS - 1);
			uv_min[1] -= 1 << (PGS_SUBPIXEL_BITS - 1);
			uv_max[0] += (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
			uv_max[1] += (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
		}
		else if (!PGS_PRIM_FST(prim))
		{
			/* float rounding */
			uv_min[0] -= 1;
			uv_min[1] -= 1;
			uv_max[0] += 1;
			uv_max[1] += 1;
		}
	}

	/* (this can safely become a REGION_CLAMP) */
	uv_bb[0] = uv_min[0] >> PGS_SUBPIXEL_BITS;
	uv_bb[1] = uv_min[1] >> PGS_SUBPIXEL_BITS;
	uv_bb[2] = uv_max[0] >> PGS_SUBPIXEL_BITS;
	uv_bb[3] = uv_max[1] >> PGS_SUBPIXEL_BITS;

	if (!conservative)
	{
		/* Raster rules leave the bottom-right texels unused: a one-texel
		 * overlap there is all but always a false positive. */
		uv_bb[2] = uv_bb[2] - 1 > 0 ? uv_bb[2] - 1 : 0;
		uv_bb[3] = uv_bb[3] - 1 > 0 ? uv_bb[3] - 1 : 0;
	}
}

int pgs_deduce_color_feedback_mode(const VertexPosition *pos, const VertexAttribute *attr, uint64_t tex0,
	uint64_t tex1, uint64_t clamp, uint64_t prim, int quad, uint32_t num_vertices, int32_t *uv_bb,
	const int32_t *bb)
{
	const int32_t width  = 1 << PGS_TEX0_TW(tex0);
	const int32_t height = 1 << PGS_TEX0_TH(tex0);
	const uint32_t num   = quad ? 2u : 3u;
	int needs_perspective = 0;
	int32_t uvs[6] = { 0, 0, 0, 0, 0, 0 };
	int32_t min_delta[2], max_delta[2], delta[2];
	int32_t min_delta2, max_delta2;
	uint32_t k;

	/* sprites and triangles; never lines */
	if (!(num_vertices == 3 || (quad && num_vertices == 2)))
		return PGS_FB_FEEDBACK_NONE;

	pgs_compute_uv_bb(attr, tex0, tex1, prim, quad, 1, uv_bb, uvs, &needs_perspective);

	/* Sampling outside the texture clamps or repeats: no 1:1 mapping.
	 * Equal is allowed, the bottom-right pixels going unrendered as a
	 * rule. Perspective rules it out too. */
	if (needs_perspective)
		return PGS_FB_FEEDBACK_SLICED;

	/* a region clamp holding the whole primitive cannot be seen */
	if (PGS_CLAMP_WMS(clamp) == PGS_CLAMP_REGION_CLAMP)
	{
		if (bb[0] < (int32_t)PGS_CLAMP_MINU(clamp) || bb[2] > (int32_t)PGS_CLAMP_MAXU(clamp))
			return PGS_FB_FEEDBACK_SLICED;
	}
	else if (bb[2] >= width)
		return PGS_FB_FEEDBACK_SLICED;

	if (PGS_CLAMP_WMT(clamp) == PGS_CLAMP_REGION_CLAMP)
	{
		if (bb[1] < (int32_t)PGS_CLAMP_MINV(clamp) || bb[3] > (int32_t)PGS_CLAMP_MAXV(clamp))
			return PGS_FB_FEEDBACK_SLICED;
	}
	else if (bb[3] >= height)
		return PGS_FB_FEEDBACK_SLICED;

	min_delta[0] = max_delta[0] = uvs[0] - pos[0].pos.x;
	min_delta[1] = max_delta[1] = uvs[1] - pos[0].pos.y;
	for (k = 1; k < num; k++)
	{
		delta[0] = uvs[2 * k + 0] - pos[k].pos.x;
		delta[1] = uvs[2 * k + 1] - pos[k].pos.y;
		pgs_pair_min2(min_delta, delta, min_delta);
		pgs_pair_max2(max_delta, delta, max_delta);
	}
	min_delta2 = min_delta[0] < min_delta[1] ? min_delta[0] : min_delta[1];
	max_delta2 = max_delta[0] > max_delta[1] ? max_delta[0] : max_delta[1];

	if (PGS_TEX1_MMAG(tex1) == PGS_TEX1_LINEAR)
	{
		/* linear only on the pixel centres */
		if (min_delta2 != (1 << (PGS_SUBPIXEL_BITS - 1)) || max_delta2 != (1 << (PGS_SUBPIXEL_BITS - 1)))
			return PGS_FB_FEEDBACK_SLICED;
	}
	else if (min_delta2 < 0 || max_delta2 >= (1 << PGS_SUBPIXEL_BITS))
	{
		/* nearest snaps within [0, 1) texel: 8 subtexels is ideal */
		return PGS_FB_FEEDBACK_SLICED;
	}
	return PGS_FB_FEEDBACK_PIXEL;
}

#undef PGS_UV_LIMIT

/* --- local transfers through the host's copy of the GS memory ---------- */

/* One loop per format, each with its format a constant, so the swizzle and
 * the pixel's switch fold to that format alone. */
#define PGS_VRAM_LOOP(psm, body)                                                                   \
	for (y = 0; y < height; y++)                                                                   \
	{                                                                                              \
		const uint32_t pgs_vram_y = (y + y0) & 2047;                                               \
		uint32_t pixel            = y * width;                                                     \
		for (x = 0; x < width; x++, pixel++)                                                       \
		{                                                                                          \
			const uint32_t addr = swizzle_PS2((x + x0) & 2047, pgs_vram_y, base_256, page_stride, \
				psm, vram_mask);                                                                   \
			body                                                                                   \
		}                                                                                          \
	}

#define PGS_READ_U32(i) (((const uint32_t *)host_data)[i])

static void pgs_vram_readback_4(uint8_t *out, const void *host_data, uint32_t psm, uint32_t base_256,
	uint32_t page_stride, uint32_t x0, uint32_t y0, uint32_t width, uint32_t height, uint32_t vram_mask)
{
	uint32_t x, y;
	/* (three loops, so that each one's format stays a constant) */
#define PGS_VRAM_NIBBLE_OUT(nib)                                                     \
	{                                                                                \
		const uint32_t pgs_vram_nibble = (nib) & 0xfu;                               \
		if (pixel & 1)                                                               \
			out[pixel / 2] = (uint8_t)(out[pixel / 2] | (pgs_vram_nibble << 4));     \
		else                                                                         \
			out[pixel / 2] = (uint8_t)pgs_vram_nibble;                               \
	}
	if (psm == PSMT4)
	{
		PGS_VRAM_LOOP(PSMT4, PGS_VRAM_NIBBLE_OUT(((const uint8_t *)host_data)[addr / 2] >> (4 * (addr & 1))))
	}
	else if (psm == PSMT4HL)
	{
		PGS_VRAM_LOOP(PSMT4HL, PGS_VRAM_NIBBLE_OUT(PGS_READ_U32(addr) >> 24))
	}
	else
	{
		PGS_VRAM_LOOP(PSMT4HH, PGS_VRAM_NIBBLE_OUT(PGS_READ_U32(addr) >> 28))
	}
#undef PGS_VRAM_NIBBLE_OUT
}

int pgs_vram_readback(void *readback_data, const void *host_data, uint32_t psm, uint32_t base_256,
	uint32_t page_stride, uint32_t x0, uint32_t y0, uint32_t width, uint32_t height, uint32_t vram_mask)
{
	uint32_t x, y;
	uint32_t *const out32 = (uint32_t *)readback_data;
	uint16_t *const out16 = (uint16_t *)readback_data;
	uint8_t *const out8   = (uint8_t *)readback_data;
	switch (psm)
	{
#define PGS_VRAM_CASE(p, body) \
	case p:                    \
		PGS_VRAM_LOOP(p, body) \
		return 1;
	PGS_VRAM_CASE(PSMCT32, out32[pixel] = PGS_READ_U32(addr);)
	PGS_VRAM_CASE(PSMZ32, out32[pixel] = PGS_READ_U32(addr);)
#define PGS_VRAM_OUT24                                    \
	{                                                     \
		const uint32_t pgs_vram_word = PGS_READ_U32(addr); \
		uint8_t *const dst24 = out8 + pixel * 3;           \
		dst24[0] = (uint8_t)(pgs_vram_word >> 0);          \
		dst24[1] = (uint8_t)(pgs_vram_word >> 8);          \
		dst24[2] = (uint8_t)(pgs_vram_word >> 16);         \
	}
	PGS_VRAM_CASE(PSMCT24, PGS_VRAM_OUT24)
	PGS_VRAM_CASE(PSMZ24, PGS_VRAM_OUT24)
#undef PGS_VRAM_OUT24
	PGS_VRAM_CASE(PSMCT16, out16[pixel] = ((const uint16_t *)host_data)[addr];)
	PGS_VRAM_CASE(PSMCT16S, out16[pixel] = ((const uint16_t *)host_data)[addr];)
	PGS_VRAM_CASE(PSMZ16, out16[pixel] = ((const uint16_t *)host_data)[addr];)
	PGS_VRAM_CASE(PSMZ16S, out16[pixel] = ((const uint16_t *)host_data)[addr];)
	PGS_VRAM_CASE(PSMT8, out8[pixel] = ((const uint8_t *)host_data)[addr];)
	PGS_VRAM_CASE(PSMT8H, out8[pixel] = ((const uint8_t *)host_data)[4 * addr + 3];)
#undef PGS_VRAM_CASE
	case PSMT4:
	case PSMT4HL:
	case PSMT4HH:
		pgs_vram_readback_4(out8, host_data, psm, base_256, page_stride, x0, y0, width, height, vram_mask);
		return 1;
	default:
		break;
	}
	return 0;
}

int pgs_vram_upload(void *vram_data, const void *upload_data, uint32_t psm, uint32_t base_256,
	uint32_t page_stride, uint32_t x0, uint32_t y0, uint32_t width, uint32_t height, uint32_t vram_mask)
{
	uint32_t x, y;
	uint32_t *const vram32    = (uint32_t *)vram_data;
	uint16_t *const vram16    = (uint16_t *)vram_data;
	uint8_t *const vram8      = (uint8_t *)vram_data;
	const uint8_t *const in8  = (const uint8_t *)upload_data;
	/* a 4-bit pixel of the upload, first in the low nibble */
#define PGS_VRAM_IN4 ((uint32_t)(in8[pixel / 2] >> (4 * (pixel & 1))) & 0xfu)
	switch (psm)
	{
#define PGS_VRAM_CASE(p, body) \
	case p:                    \
		PGS_VRAM_LOOP(p, body) \
		return 1;
	PGS_VRAM_CASE(PSMCT32, vram32[addr] = ((const uint32_t *)upload_data)[pixel];)
	PGS_VRAM_CASE(PSMZ32, vram32[addr] = ((const uint32_t *)upload_data)[pixel];)
#define PGS_VRAM_IN24                                 \
	{                                                 \
		uint8_t *const dst24       = vram8 + addr * 4;  \
		const uint8_t *const src24 = in8 + pixel * 3;   \
		dst24[0] = src24[0];                            \
		dst24[1] = src24[1];                            \
		dst24[2] = src24[2];                            \
	}
	PGS_VRAM_CASE(PSMCT24, PGS_VRAM_IN24)
	PGS_VRAM_CASE(PSMZ24, PGS_VRAM_IN24)
#undef PGS_VRAM_IN24
	PGS_VRAM_CASE(PSMCT16, vram16[addr] = ((const uint16_t *)upload_data)[pixel];)
	PGS_VRAM_CASE(PSMCT16S, vram16[addr] = ((const uint16_t *)upload_data)[pixel];)
	PGS_VRAM_CASE(PSMZ16, vram16[addr] = ((const uint16_t *)upload_data)[pixel];)
	PGS_VRAM_CASE(PSMZ16S, vram16[addr] = ((const uint16_t *)upload_data)[pixel];)
	PGS_VRAM_CASE(PSMT8, vram8[addr] = in8[pixel];)
	PGS_VRAM_CASE(PSMT8H, vram8[4 * addr + 3] = in8[pixel];)
	PGS_VRAM_CASE(PSMT4,
		{
			uint8_t *const pix4 = &vram8[addr / 2];
			if (addr & 1)
				*pix4 = (uint8_t)((*pix4 & 0xfu) | (PGS_VRAM_IN4 << 4));
			else
				*pix4 = (uint8_t)((*pix4 & 0xf0u) | PGS_VRAM_IN4);
		})
	PGS_VRAM_CASE(PSMT4HL, vram32[addr] = (vram32[addr] & 0xf0ffffffu) | (PGS_VRAM_IN4 << 24);)
	PGS_VRAM_CASE(PSMT4HH, vram32[addr] = (vram32[addr] & 0x0fffffffu) | (PGS_VRAM_IN4 << 28);)
#undef PGS_VRAM_CASE
	default:
		break;
	}
#undef PGS_VRAM_IN4
	return 0;
}

#undef PGS_READ_U32
#undef PGS_VRAM_LOOP

uint64_t pgs_texture_upload_tex1(uint64_t tex1)
{
	/* LCM 0, MMAG 5, MMIN 6:3, MTBA 9, L 19:2, K 32:12 */
	return tex1 & ~((uint64_t)1 | (uint64_t)1 << 5 | (uint64_t)7 << 6 | (uint64_t)1 << 9 | (uint64_t)3 << 19 |
	                (uint64_t)0xfff << 32);
}

void pgs_texture_upload_levels(uint32_t levels, uint64_t miptbp1, uint64_t miptbp2, uint64_t *upload,
	uint32_t *level)
{
	/* each register holds three levels of TBP (14 bits) and TBW (6) */
	uint64_t words[2];
	uint32_t i;
	words[0] = miptbp1;
	words[1] = miptbp2;
	upload[0] = 0;
	upload[1] = 0;
	for (i = 1; i < levels && i < 7; i++)
	{
		const uint32_t reg = (i - 1) / 3, shift = ((i - 1) % 3) * 20;
		upload[reg] |= words[reg] & ((uint64_t)0xfffff << shift);
		level[2 * i + 0] = (uint32_t)(words[reg] >> shift) & 0x3fffu;
		level[2 * i + 1] = (uint32_t)(words[reg] >> (shift + 14)) & 0x3fu;
	}
}

/* GIF register addresses, four bits each in REGS */
#define PGS_GIF_RGBAQ 0x1u
#define PGS_GIF_ST    0x2u
#define PGS_GIF_UV    0x3u
#define PGS_GIF_XYZF2 0x4u
#define PGS_GIF_XYZ2  0x5u
#define PGS_GIF_A_D   0xeu
#define PGS_GIF_REGS3(a, b, c) ((a) | (b) << 4 | (c) << 8)

uint32_t pgs_gif_packed_handler(uint32_t flg, uint32_t nloop, uint32_t nreg, uint64_t regs, uint32_t prim_type)
{
	const uint32_t regs3 = (uint32_t)(regs & 0xfffu);
	const uint64_t stq_xyz2 = PGS_GIF_REGS3(PGS_GIF_ST, PGS_GIF_RGBAQ, PGS_GIF_XYZ2);
	const uint64_t stq_xyzf2 = PGS_GIF_REGS3(PGS_GIF_ST, PGS_GIF_RGBAQ, PGS_GIF_XYZF2);
	uint64_t reg_mask, ad_only;

	/* only PACKED */
	if (flg != 0 || nloop == 0)
		return PGS_GIF_HANDLER_NONE;

	if (nreg == 3)
	{
		/* STQ before RGBAQ, as Q has to be updated; XYZ last, the kick */
		if (regs3 == stq_xyz2)
			return PGS_GIF_HANDLER_STQ_XYZ2 + prim_type;
		if (regs3 == stq_xyzf2)
			return PGS_GIF_HANDLER_STQ_XYZF2 + prim_type;
		if (regs3 == PGS_GIF_REGS3(PGS_GIF_UV, PGS_GIF_RGBAQ, PGS_GIF_XYZ2))
			return PGS_GIF_HANDLER_UV_XYZ2 + prim_type;
		if (regs3 == PGS_GIF_REGS3(PGS_GIF_UV, PGS_GIF_RGBAQ, PGS_GIF_XYZF2))
			return PGS_GIF_HANDLER_UV_XYZF2 + prim_type;
	}
	else if (nreg == 5 && prim_type == 6)
	{
		/* sprites, RGBAQ given once (Legaia 2) */
		const uint32_t regs5 = (uint32_t)(regs & 0xfffffu);
		if (regs5 == (PGS_GIF_ST | PGS_GIF_XYZF2 << 4 | PGS_GIF_REGS3(PGS_GIF_ST, PGS_GIF_RGBAQ, PGS_GIF_XYZF2) << 8))
			return PGS_GIF_HANDLER_SPRITE_XYZF2;
		if (regs5 == (PGS_GIF_ST | PGS_GIF_XYZ2 << 4 | PGS_GIF_REGS3(PGS_GIF_ST, PGS_GIF_RGBAQ, PGS_GIF_XYZ2) << 8))
			return PGS_GIF_HANDLER_SPRITE_XYZ2;
	}
	else if (nreg == 6 && prim_type == 1)
	{
		const uint64_t regs6 = regs & 0xffffffu;
		if (regs6 == (stq_xyz2 | stq_xyz2 << 12))
			return PGS_GIF_HANDLER_LINES_XYZ2;
		if (regs6 == (stq_xyzf2 | stq_xyzf2 << 12))
			return PGS_GIF_HANDLER_LINES_XYZF2;
	}
	else if (nreg == 9 && prim_type == 3)
	{
		const uint64_t regs9 = regs & (((uint64_t)1 << 36) - 1);
		if (regs9 == (stq_xyz2 | stq_xyz2 << 12 | stq_xyz2 << 24))
			return PGS_GIF_HANDLER_TRIS_XYZ2;
		if (regs9 == (stq_xyzf2 | stq_xyzf2 << 12 | stq_xyzf2 << 24))
			return PGS_GIF_HANDLER_TRIS_XYZF2;
	}

	/* A+D only (NREG 0: all 16) */
	reg_mask = nreg == 0 ? ~(uint64_t)0 : (((uint64_t)1 << (nreg * 4)) - 1);
	ad_only = (uint64_t)PGS_GIF_A_D * ((~(uint64_t)0) / 15u);
	if ((regs & reg_mask) == (ad_only & reg_mask))
		return PGS_GIF_HANDLER_AD_ONLY + nreg;
	return PGS_GIF_HANDLER_NONE;
}

uint32_t pgs_transfer_upload_qwords(uint64_t trxreg, uint64_t bitbltbuf)
{
	const uint32_t rrw = (uint32_t)trxreg & 0xfffu, rrh = (uint32_t)(trxreg >> 32) & 0xfffu;
	return (rrw * rrh * get_bits_per_pixel((uint32_t)(bitbltbuf >> 56) & 63u) + 63) / 64;
}

uint32_t pgs_transfer_readback_bytes(uint64_t trxreg, uint64_t bitbltbuf, uint32_t vram_size)
{
	const uint64_t bytes = (uint64_t)((uint32_t)trxreg & 0xfffu) * (uint64_t)((uint32_t)(trxreg >> 32) & 0xfffu) *
	                       (uint64_t)get_bits_per_pixel((uint32_t)(bitbltbuf >> 24) & 63u) / 8;
	return bytes > (uint64_t)vram_size ? 0 : (uint32_t)bytes;
}

uint32_t pgs_copy_cache_hazard(int candidate, int same_page, uint32_t *current, uint32_t *max)
{
	uint32_t flags = 0;
	if (!candidate)
	{
		*current = 0;
		return 0;
	}

	if (same_page)
	{
		(*current)++;
		if (*max < PGS_COPY_CACHE_HAZARD_LIMIT && *current == PGS_COPY_CACHE_HAZARD_LIMIT)
			flags |= PGS_COPY_CACHE_HAZARD_SEEN;
		if (*current > *max)
			*max = *current;
	}
	else
		*current = 0;

	/* at least one run of the limit seen, and this one more than a few
	 * long (the barriers are not that bad on a first frame) */
	if (*max >= PGS_COPY_CACHE_HAZARD_LIMIT && *current > 4)
		flags |= PGS_COPY_CACHE_HAZARD_FORCE_WAIT;
	return flags;
}

uint32_t pgs_copy_workgroups(uint64_t trxreg)
{
	/* RRW 0:12, RRH 32:12 */
	return (((uint32_t)trxreg & 0xfffu) + 7) / 8 * ((((uint32_t)(trxreg >> 32) & 0xfffu) + 7) / 8);
}

uint32_t pgs_copy_work_items(uint64_t trxreg, uint32_t copy_index, uint32_t *cursor, uint32_t *items,
	uint32_t capacity)
{
	const uint32_t wgs_x = (((uint32_t)trxreg & 0xfffu) + 7) / 8;
	const uint32_t total = pgs_copy_workgroups(trxreg);
	uint32_t n = 0, i = *cursor, x, y;
	if (!wgs_x)
		return 0;
	x = i % wgs_x;
	y = i / wgs_x;
	for (; i < total && n < capacity; i++, n++)
	{
		items[4 * n + 0] = x;
		items[4 * n + 1] = y;
		items[4 * n + 2] = copy_index;
		items[4 * n + 3] = 0;
		if (++x == wgs_x)
		{
			x = 0;
			y++;
		}
	}
	*cursor = i;
	return n;
}

void pgs_transfer_descriptor(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg, uint32_t host_offset_qwords,
	uint32_t dispatch_order, uint64_t source_bda, uint32_t source_size, TransferDescriptor *out)
{
	/* BITBLTBUF: SBP 0:14, SBW 16:6, SPSM 24:6, DBP 32:14, DBW 48:6;
	 * TRXPOS: SSAX 0:11, SSAY 16:11, DSAX 32:11, DSAY 48:11; TRXREG: RRW
	 * 0:12, RRH 32:12 */
	out->source_addr = (uint32_t)bitbltbuf & 0x3fffu;
	out->source_stride = (uint32_t)(bitbltbuf >> 16) & 63u;
	out->dest_addr = (uint32_t)(bitbltbuf >> 32) & 0x3fffu;
	out->dest_stride = (uint32_t)(bitbltbuf >> 48) & 63u;
	out->source_x = (uint32_t)trxpos & 0x7ffu;
	out->source_y = (uint32_t)(trxpos >> 16) & 0x7ffu;
	out->dest_x = (uint32_t)(trxpos >> 32) & 0x7ffu;
	out->dest_y = (uint32_t)(trxpos >> 48) & 0x7ffu;
	out->width = (uint32_t)trxreg & 0xfffu;
	out->height = (uint32_t)(trxreg >> 32) & 0xfffu;
	out->host_offset_qwords = host_offset_qwords;
	out->dispatch_order = dispatch_order;
	out->source_bda = source_bda;
	out->source_size = source_size;
	out->source_psm = (uint32_t)(bitbltbuf >> 24) & 63u;
}

/* Whether copy @a goes before copy @b */
static int pgs_copy_before(const uint32_t *keys, const uint64_t *sources, uint32_t a, uint32_t b)
{
	if (keys[a] != keys[b] || !sources)
		return keys[a] < keys[b];
	return sources[a] < sources[b];
}

static int pgs_copy_same(const uint32_t *keys, const uint64_t *sources, uint32_t a, uint32_t b)
{
	return keys[a] == keys[b] && (!sources || sources[a] == sources[b]);
}

uint32_t pgs_copy_dispatches(const uint32_t *keys, const uint64_t *sources, uint32_t count, uint32_t *order,
	uint32_t *scratch, pgs_copy_range *ranges)
{
	uint32_t width, i, runs;
	uint32_t *from = order, *to = scratch, *swap;

	if (!count)
		return 0;
	for (i = 0; i < count; i++)
		order[i] = i;

	/* bottom-up merge sort, stable: copies sharing a key keep their order */
	for (width = 1; width < count; width *= 2)
	{
		for (i = 0; i < count; i += 2 * width)
		{
			const uint32_t mid = i + width < count ? i + width : count;
			const uint32_t end = i + 2 * width < count ? i + 2 * width : count;
			uint32_t l = i, r = mid, o = i;
			while (l < mid && r < end)
				to[o++] = pgs_copy_before(keys, sources, from[r], from[l]) ? from[r++] : from[l++];
			while (l < mid)
				to[o++] = from[l++];
			while (r < end)
				to[o++] = from[r++];
		}
		swap = from;
		from = to;
		to = swap;
	}
	if (from != order)
		for (i = 0; i < count; i++)
			order[i] = from[i];

	ranges[0].offset = 0;
	ranges[0].range = 1;
	runs = 1;
	for (i = 1; i < count; i++)
	{
		if (pgs_copy_same(keys, sources, order[i], order[i - 1]))
			ranges[runs - 1].range++;
		else
		{
			ranges[runs].offset = i;
			ranges[runs].range = 1;
			runs++;
		}
	}
	return runs;
}

/* CLAMP: WMS 0:2, WMT 2:2, MINU 4:10, MAXU 14:10, MINV 24:10, MAXV 34:10 */
#define PGS_UPLOAD_REGION_REPEAT 3u

void pgs_upload_info_init(uint32_t off_x, uint32_t off_y, uint64_t tex0, uint64_t texa, uint64_t clamp, uint32_t bank,
	pgs_upload_info *info)
{
	info->off_x = off_x;
	info->off_y = off_y;
	info->width = info->height = 0;
	info->addr_block = info->stride_block = 0;
	info->clut_offset = (uint32_t)(tex0 >> 56) & 31u;
	/* TEXA: TA0 0:8, AEM 15, TA1 32:8 */
	info->aem = (uint32_t)(texa >> 15) & 1u;
	info->ta0 = (uint32_t)texa & 0xffu;
	info->ta1 = (uint32_t)(texa >> 32) & 0xffu;
	info->instance = bank;
	info->umsk = UINT32_MAX;
	info->ufix = 0;
	info->vmsk = UINT32_MAX;
	info->vfix = 0;
	if (((uint32_t)clamp & 3u) == PGS_UPLOAD_REGION_REPEAT)
	{
		info->umsk = (uint32_t)(clamp >> 4) & 0x3ffu;
		info->ufix = (uint32_t)(clamp >> 14) & 0x3ffu;
	}
	if (((uint32_t)(clamp >> 2) & 3u) == PGS_UPLOAD_REGION_REPEAT)
	{
		info->vmsk = (uint32_t)(clamp >> 24) & 0x3ffu;
		info->vfix = (uint32_t)(clamp >> 34) & 0x3ffu;
	}
}

void pgs_upload_level_source(uint32_t level, uint32_t base0, uint64_t tex0, uint64_t miptbp1, uint64_t miptbp2,
	uint32_t *addr_block, uint32_t *stride_block)
{
	if (level == 0)
	{
		*addr_block = base0;
		*stride_block = (uint32_t)(tex0 >> 14) & 63u;
	}
	else
	{
		/* three levels to a register: TBP 14 bits, TBW 6, at 20-bit steps */
		const uint64_t reg = level <= 3 ? miptbp1 : miptbp2;
		const uint32_t shift = ((level - 1) % 3) * 20;
		*addr_block = (uint32_t)(reg >> shift) & 0x3fffu;
		*stride_block = (uint32_t)(reg >> (shift + 14)) & 63u;
	}
}

void pgs_upload_info_next_level(pgs_upload_info *info, uint64_t clamp)
{
	if (((uint32_t)clamp & 3u) == PGS_UPLOAD_REGION_REPEAT)
	{
		info->ufix >>= 1;
		info->umsk >>= 1;
	}
	if (((uint32_t)(clamp >> 2) & 3u) == PGS_UPLOAD_REGION_REPEAT)
	{
		info->vfix >>= 1;
		info->vmsk >>= 1;
	}
	info->off_x >>= 1;
	info->off_y >>= 1;
}

unsigned pgs_bits_lowest_run(uint32_t bits, unsigned *first)
{
	const unsigned bit = (unsigned)compat_ctz(bits);
	const uint32_t run = ~(bits >> bit);
	*first = bit;
	/* (the shift brings zeros in from the top, so the run ends below bit
	 * 32 unless the word is all ones, the one way @run is 0) */
	return run ? (unsigned)compat_ctz(run) : 32u;
}

size_t pgs_mask_first_set_word(const uint32_t *masks, size_t num_words)
{
	size_t i;
	for (i = 0; i < num_words; i++)
		if (masks[i])
			break;
	return i;
}

void pgs_range_merger_init(pgs_range_merger *m)
{
	m->merged_offset = 0;
	m->merged_range = 0;
}

int pgs_range_merger_push(pgs_range_merger *m, uint64_t offset, uint64_t range, uint64_t *out_offset,
	uint64_t *out_range)
{
	if (!m->merged_range)
	{
		m->merged_offset = offset;
		m->merged_range = range;
		return 0;
	}
	if (m->merged_offset + m->merged_range == offset)
	{
		m->merged_range += range;
		return 0;
	}
	*out_offset = m->merged_offset;
	*out_range = m->merged_range;
	m->merged_offset = offset;
	m->merged_range = range;
	return 1;
}

int pgs_range_merger_flush(pgs_range_merger *m, uint64_t *out_offset, uint64_t *out_range)
{
	if (!m->merged_range)
		return 0;
	*out_offset = m->merged_offset;
	*out_range = m->merged_range;
	m->merged_range = 0;
	return 1;
}

const char *pgs_psm_name(uint32_t psm)
{
	switch (psm)
	{
	case PSMCT32: return "PSMCT32";
	case PSMCT24: return "PSMCT24";
	case PSMCT16: return "PSMCT16";
	case PSMCT16S: return "PSMCT16S";
	case PSMT8: return "PSMT8";
	case PSMT4: return "PSMT4";
	case PSMT8H: return "PSMT8H";
	case PSMT4HL: return "PSMT4HL";
	case PSMT4HH: return "PSMT4HH";
	case PSMZ32: return "PSMTZ32";
	case PSMZ24: return "PSMTZ24";
	case PSMZ16: return "PSMTZ16";
	case PSMZ16S: return "PSMTZ16S";
	default: return "?";
	}
}
