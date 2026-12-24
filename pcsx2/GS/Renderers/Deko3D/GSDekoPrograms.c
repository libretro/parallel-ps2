/* SPDX-License-Identifier: LGPL-3.0+ */

#include <string.h>

#include "GSDekoPrograms.h"

void gs_dk_tfx_class_of(u32 index, gs_dk_tfx_class* c)
{
	u32 i;
	memset(c, 0, sizeof(*c));
	c->smooth = (u8)(index / GS_DK_TFX_PER_COLOR);
	i         = index % GS_DK_TFX_PER_COLOR;
	if (i < 2)
	{
		/* (the first pass writes no depth, only tests it) */
		c->date         = (u8)(GS_DK_DATE_FIND + i);
		c->depth_write  = (u8)i;
		c->may_discard  = 1;
		c->reads_target = 1;
		c->tex          = GS_DK_TEX_ANY;
		return;
	}
	i -= 2;
	c->tex          = (u8)(i % GS_DK_TEX_COUNT);
	i /= GS_DK_TEX_COUNT;
	c->reads_target = (u8)(i & 1);
	c->may_discard  = (u8)((i >> 1) & 1);
	c->depth_write  = (u8)((i >> 2) & 1);
}

u32 gs_dk_tfx_index(const gs_dk_tfx_class* c)
{
	const u32 color = (u32)c->smooth * GS_DK_TFX_PER_COLOR;
	if (c->date != GS_DK_DATE_NONE)
		return color + (u32)c->date - GS_DK_DATE_FIND;
	return color + 2
		+ (((((u32)c->depth_write << 1) | (u32)c->may_discard) << 1) | (u32)c->reads_target) * GS_DK_TEX_COUNT
		+ (u32)c->tex;
}

bool gs_dk_ps_may_discard(const gs_hw_ps_selector* ps)
{
	/* the scan mask, the destination alpha test (by the target or by
	 * primitive), and an alpha test that keeps nothing of what fails */
	return (ps->scanmsk & 2) || ps->date >= 3 || (ps->atst != 0 && ps->afail == 0);
}

bool gs_dk_ps_reads_target(const gs_hw_ps_selector* ps)
{
	/* (NEEDS_RT, tfx_fs.glsl) */
	const u32 abd       = ps->blend_a | ps->blend_b | ps->blend_d;
	const bool sw_blend = abd != 0;
	const bool of_rt    = ps->blend_a == 1 || ps->blend_b == 1 || ps->blend_c == 1 || ps->blend_d == 1;
	return ps->tex_is_fb || ps->date >= 5 || ps->fbmask || (sw_blend && of_rt) || (ps->blend_c == 1 && ps->a_masked);
}

u32 gs_dk_ps_tex(const gs_hw_ps_selector* ps)
{
	/* A shuffle works on the texel whatever the texture function; so do
	 * the rest on how it is read */
	if (ps->shuffle)
		return GS_DK_TEX_ANY;
	if (ps->tfx == 4)
		return GS_DK_TEX_NONE;
	if (ps->channel || ps->depth_fmt || ps->sample_map || ps->native_taps || ps->urban_chaos_hle
		|| ps->tales_of_abyss_hle)
		return GS_DK_TEX_ANY;
	if (ps->pal_fmt)
		return GS_DK_TEX_PALETTE;
	/* (sample_color's one read: what is repeated or clamped by the sampler
	 * and filtered there, or not at all) */
	return (ps->ltf || ps->aem_fmt || ps->region_rect || ps->wms >= 2 || ps->wmt >= 2) ? GS_DK_TEX_COLOR
	                                                                                  : GS_DK_TEX_PLAIN;
}

u32 gs_dk_tfx_vs(gs_hw_vs_selector vs)
{
	return GS_DK_VS_TFX + (u32)vs.iip * 4 + (u32)vs.expand;
}

u32 gs_dk_tfx_ps(const gs_hw_ps_selector* ps)
{
	gs_dk_tfx_class c;
	memset(&c, 0, sizeof(c));
	c.smooth = (u8)ps->iip;
	if (ps->date >= 1 && ps->date <= 3)
		c.date = (u8)(ps->date == 3 ? GS_DK_DATE_TEST : GS_DK_DATE_FIND);
	else
	{
		c.depth_write  = (u8)ps->zclamp;
		c.may_discard  = (u8)gs_dk_ps_may_discard(ps);
		c.reads_target = (u8)gs_dk_ps_reads_target(ps);
		c.tex          = (u8)gs_dk_ps_tex(ps);
	}
	return GS_DK_PS_TFX + gs_dk_tfx_index(&c);
}
