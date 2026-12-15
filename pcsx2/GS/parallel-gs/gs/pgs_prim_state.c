/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a draw's registers make of its primitives (pgs_prim_state.h). */

#include "pgs_prim_state.h"

#define PGS_PS_REG(bits, shift, width) ((uint32_t)(((bits) >> (shift)) & ((1u << (width)) - 1u)))

/* PRIM */
#define PGS_PS_PRIM_PRIM(r) PGS_PS_REG(r, 0, 3)
#define PGS_PS_PRIM_IIP(r)  PGS_PS_REG(r, 3, 1)
#define PGS_PS_PRIM_TME(r)  PGS_PS_REG(r, 4, 1)
#define PGS_PS_PRIM_FGE(r)  PGS_PS_REG(r, 5, 1)
#define PGS_PS_PRIM_ABE(r)  PGS_PS_REG(r, 6, 1)
#define PGS_PS_PRIM_AA1(r)  PGS_PS_REG(r, 7, 1)
#define PGS_PS_PRIM_FST(r)  PGS_PS_REG(r, 8, 1)
#define PGS_PS_PRIM_FIX(r)  PGS_PS_REG(r, 10, 1)
/* TEST */
#define PGS_PS_ATE(r)   PGS_PS_REG(r, 0, 1)
#define PGS_PS_ATST(r)  PGS_PS_REG(r, 1, 3)
#define PGS_PS_AREF(r)  PGS_PS_REG(r, 4, 8)
#define PGS_PS_AFAIL(r) PGS_PS_REG(r, 12, 2)
#define PGS_PS_DATE(r)  PGS_PS_REG(r, 14, 1)
#define PGS_PS_DATM(r)  PGS_PS_REG(r, 15, 1)
#define PGS_PS_ZTE(r)   PGS_PS_REG(r, 16, 1)
#define PGS_PS_ZTST(r)  PGS_PS_REG(r, 17, 2)
/* ALPHA */
#define PGS_PS_ALPHA_A(r)   PGS_PS_REG(r, 0, 2)
#define PGS_PS_ALPHA_B(r)   PGS_PS_REG(r, 2, 2)
#define PGS_PS_ALPHA_C(r)   PGS_PS_REG(r, 4, 2)
#define PGS_PS_ALPHA_D(r)   PGS_PS_REG(r, 6, 2)
#define PGS_PS_ALPHA_FIX(r) PGS_PS_REG(r, 32, 8)
/* TEX0, TEX1, CLAMP, TEXA */
#define PGS_PS_TCC(r)  PGS_PS_REG(r, 34, 1)
#define PGS_PS_TFX(r)  PGS_PS_REG(r, 35, 2)
#define PGS_PS_LCM(r)  PGS_PS_REG(r, 0, 1)
#define PGS_PS_MXL(r)  PGS_PS_REG(r, 2, 3)
#define PGS_PS_MMAG(r) PGS_PS_REG(r, 5, 1)
#define PGS_PS_MMIN(r) PGS_PS_REG(r, 6, 3)
#define PGS_PS_L(r)    PGS_PS_REG(r, 19, 2)
#define PGS_PS_K(r)    PGS_PS_REG(r, 32, 12)
#define PGS_PS_WMS(r)  PGS_PS_REG(r, 0, 2)
#define PGS_PS_WMT(r)  PGS_PS_REG(r, 2, 2)
#define PGS_PS_TA0(r)  PGS_PS_REG(r, 0, 8)
#define PGS_PS_AEM(r)  PGS_PS_REG(r, 15, 1)
#define PGS_PS_TA1(r)  PGS_PS_REG(r, 32, 8)

/* GS values */
#define PGS_PS_PRIM_POINT  0u
#define PGS_PS_PRIM_SPRITE 6u
#define PGS_PS_ZTST_ALWAYS  1u
#define PGS_PS_ZTST_GREATER 3u
#define PGS_PS_WM_CLAMP        1u
#define PGS_PS_WM_REGION_CLAMP 2u
#define PGS_PS_MMIN_LINEAR                1u
#define PGS_PS_MMIN_NEAREST_MIPMAP_LINEAR 3u
#define PGS_PS_MMIN_LINEAR_MIPMAP_NEAREST 4u
#define PGS_PS_MMIN_LINEAR_MIPMAP_LINEAR  5u
#define PGS_PS_MSK_SKIP_EVEN 2u

void pgs_state_vector_build(const pgs_prim_regs *regs, StateVector *state)
{
	const uint64_t prim = regs->prim, test = regs->test, alpha = regs->alpha;
	uint32_t blend = 0, combiner = 0;

	state->dimx.x = 0;
	state->dimx.y = 0;

	if (regs->dthe & 1u)
	{
		blend |= BLEND_MODE_DTHE_BIT;
		state->dimx.x = (uint32_t)regs->dimx;
		state->dimx.y = (uint32_t)(regs->dimx >> 32);
	}

	/* (ALWAYS passes: nothing to test) */
	if (PGS_PS_ATE(test) && PGS_PS_ATST(test) != ATST_ALWAYS)
	{
		/* NEVER keeping the frame only is a depth write mask: no test */
		if (!(PGS_PS_ATST(test) == ATST_NEVER && PGS_PS_AFAIL(test) == AFAIL_FB_ONLY))
			blend |= BLEND_MODE_ATE_BIT | PGS_PS_ATST(test) << BLEND_MODE_ATE_MODE_OFFSET |
			         PGS_PS_AFAIL(test) << BLEND_MODE_AFAIL_MODE_OFFSET;
	}

	blend |= PGS_PS_DATE(test) ? BLEND_MODE_DATE_BIT : 0;
	blend |= PGS_PS_DATM(test) ? BLEND_MODE_DATM_BIT : 0;

	/* (AA1 blends) */
	if (PGS_PS_PRIM_ABE(prim) || PGS_PS_PRIM_AA1(prim))
		blend |= PGS_PS_ALPHA_A(alpha) << BLEND_MODE_A_MODE_OFFSET | PGS_PS_ALPHA_B(alpha) << BLEND_MODE_B_MODE_OFFSET |
		         PGS_PS_ALPHA_C(alpha) << BLEND_MODE_C_MODE_OFFSET | PGS_PS_ALPHA_D(alpha) << BLEND_MODE_D_MODE_OFFSET;

	if (PGS_PS_PRIM_ABE(prim))
	{
		blend |= BLEND_MODE_ABE_BIT;
		blend |= (regs->pabe & 1u) ? BLEND_MODE_PABE_BIT : 0;
	}

	blend |= (regs->colclamp & 1u) ? BLEND_MODE_COLCLAMP_BIT : 0;
	blend |= (regs->fba & 1u) ? BLEND_MODE_FB_ALPHA_BIT : 0;

	if (PGS_PS_PRIM_TME(prim))
	{
		combiner |= COMBINER_TME_BIT;
		combiner |= PGS_PS_TCC(regs->tex0) ? COMBINER_TCC_BIT : 0;
		combiner |= PGS_PS_TFX(regs->tex0) << COMBINER_MODE_OFFSET;
	}
	combiner |= PGS_PS_PRIM_FGE(prim) ? COMBINER_FOG_BIT : 0;

	state->combiner = combiner;
	state->blend_mode = blend;
}

void pgs_prim_texture_words(const pgs_prim_regs *regs, uint32_t tex_index, int per_sample, int force_sample_mapping,
	int disable_mipmaps, uint32_t *tex_out, uint32_t *tex2_out)
{
	const uint64_t tex1 = regs->tex1, clamp = regs->clamp;
	const uint32_t mmin = PGS_PS_MMIN(tex1);
	uint32_t tex, tex2;

	tex = tex_index << TEX_TEXTURE_INDEX_OFFSET;
	tex |= PGS_PS_MMAG(tex1) == 1u ? TEX_SAMPLER_MAG_LINEAR_BIT : 0;
	tex |= (PGS_PS_WMS(clamp) == PGS_PS_WM_CLAMP || PGS_PS_WMS(clamp) == PGS_PS_WM_REGION_CLAMP) ? TEX_SAMPLER_CLAMP_S_BIT : 0;
	tex |= (PGS_PS_WMT(clamp) == PGS_PS_WM_CLAMP || PGS_PS_WMT(clamp) == PGS_PS_WM_REGION_CLAMP) ? TEX_SAMPLER_CLAMP_T_BIT : 0;

	if (per_sample)
	{
		tex |= TEX_PER_SAMPLE_BIT;
		if (force_sample_mapping)
			tex |= TEX_SAMPLE_MAPPING_BIT;
	}

	/* a mipmapped minification filter */
	if (mmin > PGS_PS_MMIN_LINEAR && mmin <= PGS_PS_MMIN_LINEAR_MIPMAP_LINEAR && !disable_mipmaps)
	{
		tex2 = PGS_PS_LCM(tex1) << TEX2_FIXED_LOD_OFFSET | PGS_PS_L(tex1) << TEX2_L_OFFSET | PGS_PS_K(tex1) << TEX2_K_OFFSET;
		tex |= PGS_PS_MXL(tex1) << TEX_MAX_MIP_LEVEL_OFFSET;
		switch (mmin)
		{
		case PGS_PS_MMIN_NEAREST_MIPMAP_LINEAR:
			tex |= TEX_SAMPLER_MIPMAP_LINEAR_BIT;
			break;
		case PGS_PS_MMIN_LINEAR_MIPMAP_NEAREST:
			tex |= TEX_SAMPLER_MIN_LINEAR_BIT;
			break;
		case PGS_PS_MMIN_LINEAR_MIPMAP_LINEAR:
			tex |= TEX_SAMPLER_MIN_LINEAR_BIT | TEX_SAMPLER_MIPMAP_LINEAR_BIT;
			break;
		default:
			break;
		}
	}
	else
		/* always a fixed LOD: an early perspective divide */
		tex2 = 1u << TEX2_FIXED_LOD_OFFSET;

	/* the feedback texture index: TEXA for the shader to expand with */
	if (tex & (1u << (TEX_TEXTURE_INDEX_BITS - 1)))
		tex2 |= PGS_PS_AEM(regs->texa) << TEX2_FEEDBACK_AEM_OFFSET | PGS_PS_TA0(regs->texa) << TEX2_FEEDBACK_TA0_OFFSET |
		        PGS_PS_TA1(regs->texa) << TEX2_FEEDBACK_TA1_OFFSET;

	*tex_out = tex;
	*tex2_out = tex2;
}

uint32_t pgs_prim_state_word(const pgs_prim_regs *regs, uint32_t state_index, int pixel_feedback, const int32_t *bb,
	int *aa1, int *scanmsk, int *tall_scanmsk)
{
	const uint64_t prim = regs->prim, test = regs->test, alpha = regs->alpha;
	uint32_t state = state_index << STATE_INDEX_BIT_OFFSET;
	int needs_previous = 0;

	*aa1 = 0;
	*scanmsk = 0;
	*tall_scanmsk = 0;

	if (PGS_PS_ZTE(test))
	{
		if (PGS_PS_ZTST(test) > PGS_PS_ZTST_ALWAYS)
		{
			state |= 1u << STATE_BIT_Z_TEST;
			state |= PGS_PS_ZTST(test) == PGS_PS_ZTST_GREATER ? 1u << STATE_BIT_Z_TEST_GREATER : 0;
		}
		/* an alpha test that never passes and keeps depth only masks
		 * depth writes */
		if (!(PGS_PS_ATE(test) && PGS_PS_ATST(test) == ATST_NEVER && PGS_PS_AFAIL(test) != AFAIL_ZB_ONLY) &&
		    !(uint32_t)((regs->zbuf >> 32) & 1u))
			state |= 1u << STATE_BIT_Z_WRITE;
	}

	/* blend factors reading the frame (AA1 blends) */
	if ((PGS_PS_PRIM_ABE(prim) || PGS_PS_PRIM_AA1(prim)) &&
	    (PGS_PS_ALPHA_A(alpha) == BLEND_RGB_DEST || PGS_PS_ALPHA_B(alpha) == BLEND_RGB_DEST ||
	     PGS_PS_ALPHA_C(alpha) == BLEND_ALPHA_DEST || PGS_PS_ALPHA_D(alpha) == BLEND_RGB_DEST))
		needs_previous = 1;

	if (PGS_PS_DATE(test))
		needs_previous = 1;
	else if (PGS_PS_ATE(test) && PGS_PS_ATST(test) != ATST_ALWAYS)
	{
		/* a failing test masking colour, or depth where it writes it */
		const int can_write_z = (state & (1u << STATE_BIT_Z_WRITE)) != 0;
		if (PGS_PS_AFAIL(test) != AFAIL_FB_ONLY || (can_write_z && PGS_PS_AFAIL(test) != AFAIL_ZB_ONLY))
			needs_previous = 1;
	}

	/* sampling its own buffer per pixel is blending too */
	if (pixel_feedback)
		needs_previous = 1;
	if (!needs_previous)
		state |= 1u << STATE_BIT_OPAQUE;

	/* AA1, but not for points and sprites */
	if (PGS_PS_PRIM_AA1(prim) && PGS_PS_PRIM_PRIM(prim) != PGS_PS_PRIM_SPRITE && PGS_PS_PRIM_PRIM(prim) != PGS_PS_PRIM_POINT)
	{
		state |= 1u << STATE_BIT_MULTISAMPLE;
		*aa1 = 1;
	}

	if ((uint32_t)(regs->scanmsk & 3u) >= PGS_PS_MSK_SKIP_EVEN)
	{
		state |= 1u << (STATE_BIT_SCANMSK_EVEN + (uint32_t)(regs->scanmsk & 3u) - PGS_PS_MSK_SKIP_EVEN);
		*scanmsk = 1;
		/* a tall scan-masked draw: progressive no longer holds */
		if (bb[1] + 400 < bb[3])
			*tall_scanmsk = 1;
	}

	if (!PGS_PS_PRIM_FST(prim))
		state |= 1u << STATE_BIT_PERSPECTIVE;
	if (PGS_PS_PRIM_IIP(prim))
		state |= 1u << STATE_BIT_IIP;
	if (PGS_PS_PRIM_FIX(prim))
		state |= 1u << STATE_BIT_FIX;
	return state;
}

void pgs_prim_attribute_base(const pgs_prim_regs *regs, uint32_t tex, uint32_t tex2, uint32_t state,
	PrimitiveAttribute *base)
{
	base->tex = tex;
	base->tex2 = tex2;
	base->state = state;
	base->fbmsk = (uint32_t)(regs->frame >> 32);
	base->fogcol = (uint32_t)regs->fogcol;
	base->alpha = PGS_PS_ALPHA_FIX(regs->alpha) << ALPHA_AFIX_OFFSET | PGS_PS_AREF(regs->test) << ALPHA_AREF_OFFSET;
}
