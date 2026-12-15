/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* Whether a draw's texture is its frame or depth buffer
 * (pgs_feedback.h). */

#include <string.h>

#include "pgs_feedback.h"
#include "pgs_util.h"
#include "shaders/swizzle_utils.h"
#include "../../GSDepthAddress.h"

#define PGS_FB_REG(bits, shift, width) ((uint32_t)(((bits) >> (shift)) & ((1u << (width)) - 1u)))

#define PGS_FB_PRIM_TME(r)   PGS_FB_REG(r, 4, 1)
#define PGS_FB_TEX0_TBW(r)   PGS_FB_REG(r, 14, 6)
#define PGS_FB_TEX0_PSM(r)   PGS_FB_REG(r, 20, 6)
#define PGS_FB_TEX1_MXL(r)   PGS_FB_REG(r, 2, 3)
#define PGS_FB_TEX1_MMIN(r)  PGS_FB_REG(r, 6, 3)
#define PGS_FB_CLAMP_WMS(r)  PGS_FB_REG(r, 0, 2)
#define PGS_FB_CLAMP_WMT(r)  PGS_FB_REG(r, 2, 2)
#define PGS_FB_CLAMP_MINU(r) PGS_FB_REG(r, 4, 10)
#define PGS_FB_CLAMP_MINV(r) PGS_FB_REG(r, 24, 10)
#define PGS_FB_FRAME_FBW(r)  PGS_FB_REG(r, 16, 6)
#define PGS_FB_FRAME_PSM(r)  PGS_FB_REG(r, 24, 6)
#define PGS_FB_ZBUF_PSM(r)   PGS_FB_REG(r, 24, 4)
#define PGS_FB_ZBUF_ZMSK(r)  PGS_FB_REG(r, 32, 1)
#define PGS_FB_ZBUF_PSM_MSB  (3u << 4)

#define PGS_FB_REGION_CLAMP  2u
#define PGS_FB_REGION_REPEAT 3u

/* TEX1's MMIN: a mipmapped filter, and levels past the first */
static int pgs_fb_has_mipmap(uint64_t tex1)
{
	const uint32_t mmin = PGS_FB_TEX1_MMIN(tex1);
	return mmin > 1u && mmin <= 5u && PGS_FB_TEX1_MXL(tex1) != 0;
}

void pgs_feedback_check(const pgs_feedback_input *in, pgs_feedback_result *out, pgs_potential_feedback *potential)
{
	const uint32_t tex_psm = PGS_FB_TEX0_PSM(in->tex0);
	const uint32_t frame_psm = PGS_FB_FRAME_PSM(in->frame);
	const uint32_t frame_page = gs_frame_page_decode((uint32_t)in->frame, in->vram_size);
	const uint32_t zbuf_page = gs_depth_page_decode((uint32_t)in->zbuf, in->vram_size);
	const uint32_t pages_in_vram = in->vram_size / PGS_PAGE_ALIGNMENT_BYTES;
	uint32_t tbp0 = in->texture_base;
	int equal_color, equal_depth;

	memset(out, 0, sizeof(*out));

	if (!PGS_FB_PRIM_TME(in->prim))
		return;
	/* mipmapping is too weird to deal with */
	if (pgs_fb_has_mipmap(in->tex1) && !in->disable_mipmaps)
		return;

	if (frame_psm == tex_psm &&
	    (tex_psm == PSMCT16 || tex_psm == PSMCT16S || tex_psm == PSMZ16 || tex_psm == PSMZ16S))
		out->potential_channel_shuffle = 1;

	/* REGION_CLAMP may align the texture's effective base to the frame
	 * buffer */
	if (!is_palette_format(tex_psm))
	{
		const LocalDataStructure layout = get_data_structure(tex_psm);
		if (PGS_FB_CLAMP_WMS(in->clamp) == PGS_FB_REGION_CLAMP && PGS_FB_CLAMP_MINU(in->clamp) != 0)
			tbp0 += PGS_BLOCKS_PER_PAGE * (PGS_FB_CLAMP_MINU(in->clamp) >> layout.page_width_log2);
		if (PGS_FB_CLAMP_WMT(in->clamp) == PGS_FB_REGION_CLAMP && PGS_FB_CLAMP_MINV(in->clamp) != 0)
			tbp0 += PGS_BLOCKS_PER_PAGE * PGS_FB_TEX0_TBW(in->tex0) *
			        (PGS_FB_CLAMP_MINV(in->clamp) >> layout.page_height_log2);
	}

	equal_color = tbp0 == frame_page * PGS_BLOCKS_PER_PAGE;
	/* depth only where there is depth to read */
	equal_depth = tbp0 == zbuf_page * PGS_BLOCKS_PER_PAGE && (in->pass_z_sensitive || in->z_sensitive);

	/* the frame buffer swizzled otherwise: mayhem, no caching at all */
	if (equal_color && (swizzle_compat_key(tex_psm) != swizzle_compat_key(frame_psm) ||
	                    PGS_FB_TEX0_TBW(in->tex0) != PGS_FB_FRAME_FBW(in->frame)))
	{
		out->color = 1;
		out->awkward = 1;
		return;
	}

	/* the depth buffer swizzled otherwise: left alone (the width compared
	 * is the frame buffer's, as it always was) */
	if (equal_depth && (swizzle_compat_key(tex_psm) != swizzle_compat_key(PGS_FB_ZBUF_PSM(in->zbuf) | PGS_FB_ZBUF_PSM_MSB) ||
	                    PGS_FB_TEX0_TBW(in->tex0) != PGS_FB_FRAME_FBW(in->frame)))
		return;

	/* anything REGION_REPEAT is too messy */
	if (PGS_FB_CLAMP_WMS(in->clamp) == PGS_FB_REGION_REPEAT || PGS_FB_CLAMP_WMT(in->clamp) == PGS_FB_REGION_REPEAT)
		return;

	if (!equal_color && !equal_depth)
	{
		/* A texture below the frame buffer can still straddle into it
		 * with an oversized TW/TH and no REGION_CLAMP. The pages that
		 * can be read safely are found, so a draw that never reaches
		 * the buffer is no hazard. */
		int color_feedback = 0, depth_feedback = 0, z_write = in->pass_z_write;
		uint32_t safe = UINT32_MAX;

		pgs_compute_has_potential_feedback(in->tex0, in->clamp, in->frame, in->zbuf, pages_in_vram,
			&color_feedback, &depth_feedback, in->texture_base);

		/* the pass's depth writes count while it keeps appending to the
		 * same buffers; this one's own may not be committed yet */
		if (z_write)
			z_write = gs_frame_compatible_decode((uint32_t)in->pass_frame, (uint32_t)in->frame, in->vram_size) &&
			          gs_depth_compatible_decode((uint32_t)in->pass_zbuf, (uint32_t)in->zbuf, in->vram_size);
		z_write = z_write || (in->z_sensitive && PGS_FB_ZBUF_ZMSK(in->zbuf) == 0);

		/* (8H and 24 alias without touching each other) */
		if ((pgs_psm_word_write_mask(tex_psm) & pgs_psm_word_write_mask(PGS_FB_FRAME_PSM(in->pass_frame))) == 0)
			color_feedback = 0;
		if ((pgs_psm_word_write_mask(tex_psm) & pgs_psm_word_write_mask(PGS_FB_ZBUF_PSM(in->pass_zbuf))) == 0 || !z_write)
			depth_feedback = 0;

		out->potential = color_feedback || depth_feedback;
		if (!out->potential)
			return;

		{
			const LocalDataStructure layout = get_data_structure(tex_psm);
			potential->base_page = in->texture_base / PGS_BLOCKS_PER_PAGE;
			potential->page_width_log2 = layout.page_width_log2;
			potential->page_height_log2 = layout.page_height_log2;
			potential->page_stride = PGS_FB_TEX0_TBW(in->tex0);
			if (tex_psm == PSMT4 || tex_psm == PSMT8)
				potential->page_stride >>= 1;
			/* a base that is not page aligned straddles one more */
			potential->width_bias = (in->texture_base & (PGS_BLOCKS_PER_PAGE - 1)) != 0 ? 1 : 0;
		}

		if (color_feedback)
		{
			const uint32_t pages = (frame_page - potential->base_page) & (pages_in_vram - 1);
			if (pages < safe)
				safe = pages;
		}
		if (depth_feedback)
		{
			const uint32_t pages = (zbuf_page - potential->base_page) & (pages_in_vram - 1);
			if (pages < safe)
				safe = pages;
		}

		if (potential->width_bias >= safe)
			out->potential = 0;
		else
			potential->max_safe_page = safe - 1u - potential->width_bias;
		return;
	}

	/* true feedback: the state depends on each primitive's UVs */
	out->color = equal_color &&
	             (pgs_psm_word_write_mask(tex_psm) & pgs_psm_word_write_mask(frame_psm)) != 0;
	out->depth = equal_depth &&
	             (pgs_psm_word_write_mask(tex_psm) & pgs_psm_word_write_mask(PGS_FB_ZBUF_PSM(in->zbuf))) != 0;
	out->recheck_every_draw = 1;
}
