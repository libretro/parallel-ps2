/* SPDX-License-Identifier: LGPL-3.0+ */

#include <string.h>

#include "GSMetalPrograms.h"

void gs_mtl_tfx_class_of(u32 index, gs_mtl_tfx_class* c)
{
	const u32 i = index % GS_MTL_TFX_PER_READ;
	memset(c, 0, sizeof(*c));
	c->read = (u8)(index / GS_MTL_TFX_PER_READ);
	if (i == GS_MTL_TFX_PER_READ - 1)
	{
		c->depth_write = 1;
		c->may_discard = 1;
		c->tex         = GS_MTL_TEX_ANY;
		return;
	}
	c->may_discard = (u8)(i / GS_MTL_TEX_COUNT);
	c->tex         = (u8)(i % GS_MTL_TEX_COUNT);
}

u32 gs_mtl_tfx_index(const gs_mtl_tfx_class* c)
{
	const u32 first = (u32)c->read * GS_MTL_TFX_PER_READ;
	if (c->depth_write)
		return first + GS_MTL_TFX_PER_READ - 1;
	return first + (u32)c->may_discard * GS_MTL_TEX_COUNT + (u32)c->tex;
}

/* (GS_MTL_READ_NONE's, then GS_MTL_READ_TEXTURE's) */
u32 gs_mtl_one_colour_of(u32 program)
{
	const u32 first = GS_MTL_VS_COUNT + GS_MTL_PS_TFX;
	const u32 i     = program - first;
	if (program < first || i / GS_MTL_TFX_PER_READ == GS_MTL_READ_FETCH)
		return program;
	return GS_MTL_PROGRAMS + (i < GS_MTL_TFX_PER_READ ? i : i - GS_MTL_TFX_PER_READ);
}

u32 gs_mtl_program_of(u32 function)
{
	const u32 i = function - GS_MTL_PROGRAMS;
	if (function < GS_MTL_PROGRAMS)
		return function;
	return GS_MTL_VS_COUNT + GS_MTL_PS_TFX + (i < GS_MTL_TFX_PER_READ ? i : i + GS_MTL_TFX_PER_READ);
}

bool gs_mtl_ps_may_discard(const gs_hw_ps_selector* ps)
{
	/* the scan mask, the destination alpha test by the target, and an
	 * alpha test that keeps nothing of what fails */
	return (ps->scanmsk & 2) || ps->date >= 5 || (ps->atst != 0 && ps->afail == 0);
}

bool gs_mtl_ps_reads_target(const gs_hw_ps_selector* ps)
{
	/* (NEEDS_RT, tfx_fs.glsl) */
	const u32 abd       = ps->blend_a | ps->blend_b | ps->blend_d;
	const bool sw_blend = abd != 0;
	const bool of_rt    = ps->blend_a == 1 || ps->blend_b == 1 || ps->blend_c == 1 || ps->blend_d == 1;
	return ps->tex_is_fb || ps->date >= 5 || ps->fbmask || (sw_blend && of_rt) || (ps->blend_c == 1 && ps->a_masked);
}

u32 gs_mtl_ps_tex(const gs_hw_ps_selector* ps)
{
	/* A shuffle works on the texel whatever the texture function; so do
	 * the rest on how it is read */
	if (ps->shuffle)
		return GS_MTL_TEX_ANY;
	if (ps->tfx == 4)
		return GS_MTL_TEX_NONE;
	if (ps->channel || ps->depth_fmt || ps->sample_map || ps->native_taps || ps->urban_chaos_hle
		|| ps->tales_of_abyss_hle)
		return GS_MTL_TEX_ANY;
	if (ps->pal_fmt)
		return GS_MTL_TEX_PALETTE;
	/* (sample_color's one read: what is repeated or clamped by the sampler
	 * and filtered there, or not at all) */
	return (ps->ltf || ps->aem_fmt || ps->region_rect || ps->wms >= 2 || ps->wmt >= 2) ? GS_MTL_TEX_COLOR
	                                                                                  : GS_MTL_TEX_PLAIN;
}

u32 gs_mtl_tfx_ps(const gs_hw_ps_selector* ps, u32 read)
{
	gs_mtl_tfx_class c;
	c.read        = (u8)(gs_mtl_ps_reads_target(ps) ? read : GS_MTL_READ_NONE);
	c.depth_write = (u8)ps->zclamp;
	c.may_discard = (u8)gs_mtl_ps_may_discard(ps);
	c.tex         = (u8)gs_mtl_ps_tex(ps);
	return GS_MTL_PS_TFX + gs_mtl_tfx_index(&c);
}

u32 gs_mtl_tfx_ps_any(u32 ps)
{
	gs_mtl_tfx_class c;
	gs_mtl_tfx_class_of(ps - GS_MTL_PS_TFX, &c);
	c.may_discard = 1;
	c.tex         = GS_MTL_TEX_ANY;
	return GS_MTL_PS_TFX + gs_mtl_tfx_index(&c);
}
