/* SPDX-License-Identifier: LGPL-3.0+ */

#include <string.h>

#include "GSMetalPipelineKey.h"

#define MTL_NO_BLEND_C (GS_MTL_BLEND(GS_HW_BLEND_OP_ADD, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO, 0, 0) & 0x000FFF00u)
#define MTL_NO_BLEND_A (GS_MTL_BLEND(0, 0, 0, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO) & 0x0FF00000u)

void gs_mtl_pipeline_key_make_bits(gs_mtl_pipeline_key* k, u32 ps, u32 target, bool depth, u32 mask, u32 blend)
{
	mask &= 15u;
	if (target == GS_MTL_TARGET_NONE)
		mask = 0;
	if (blend & 1u)
	{
		/* an alpha that stays what it was is one not written */
		if (GS_MTL_BLEND_SRC_A(blend) == GS_HW_BLEND_CONST_ZERO && GS_MTL_BLEND_DST_A(blend) == GS_HW_BLEND_CONST_ONE)
			mask &= 7u;
		if (!(mask & 8u))
			blend = (blend & ~0x0FF00000u) | MTL_NO_BLEND_A;
		if (!(mask & 7u))
			blend = (blend & ~0x000FFF00u) | MTL_NO_BLEND_C;
	}
	if (!(blend & 1u) || (blend & 0x0FFFFF00u) == (MTL_NO_BLEND_A | MTL_NO_BLEND_C))
		blend = 0;
	k->ps     = (u8)ps;
	k->target = (u8)target;
	k->depth  = (u8)(depth ? 1 : 0);
	k->mask   = (u8)mask;
	k->blend  = blend;
}

void gs_mtl_pipeline_key_make(gs_mtl_pipeline_key* k, u32 ps, u32 target, bool depth, u32 mask,
	const gs_hw_blend_state* blend)
{
	const u32 bits = blend && blend->enable ? GS_MTL_BLEND(blend->op, blend->src_factor, blend->dst_factor,
		blend->src_factor_alpha, blend->dst_factor_alpha) : 0u;
	gs_mtl_pipeline_key_make_bits(k, ps, target, depth, mask, bits);
}

bool gs_mtl_blend_in_shader(gs_hw_ps_selector* ps, const gs_hw_blend_state* blend)
{
	/* Each equation (A - B) * C + D that is Cs or Cd by C or by what C
	 * leaves of one: source and target factor, A, B and D. 0 is the source,
	 * 1 the target, 2 nothing. */
	enum { ZERO, BY_C, BY_REST, TARGET };
	static const u8 of[][5] = {
		{BY_C, ZERO, 0, 2, 2}, {BY_REST, ZERO, 2, 0, 0}, {ZERO, BY_C, 1, 2, 2}, {TARGET, BY_C, 1, 2, 2},
		{ZERO, BY_REST, 2, 1, 1}, {BY_C, BY_REST, 0, 1, 1}, {BY_REST, BY_C, 1, 0, 0}};
	/* (the factors that are C, by what C is) */
	static const u8 is_c[3] = {GS_HW_BLEND_SRC1_COLOR, GS_HW_BLEND_DST_ALPHA, GS_HW_BLEND_CONST_COLOR};
	u32 i, c, k, kind[2];
	if (!blend->enable || blend->op != GS_HW_BLEND_OP_ADD || ps->blend_c > 2 || !gs_mtl_ps_reads_target(ps)
		|| ps->blend_a || ps->blend_b || ps->blend_d)
		return false;
	c = is_c[ps->blend_c == 1 && ps->a_masked ? 0 : ps->blend_c];
	for (i = 0; i < 2; i++)
	{
		const u32 f = i ? blend->dst_factor : blend->src_factor;
		kind[i] = f == c ? BY_C : f == c + 1 ? BY_REST : f == GS_HW_BLEND_CONST_ZERO ? ZERO
		        : f == GS_HW_BLEND_DST_COLOR && !i ? TARGET : 255u;
	}
	for (k = 0; k < sizeof(of) / sizeof(of[0]); k++)
		if (kind[0] == of[k][0] && kind[1] == of[k][1])
		{
			ps->blend_a   = of[k][2];
			ps->blend_b   = of[k][3];
			ps->blend_d   = of[k][4];
			ps->blend_hw  = 0;
			ps->blend_mix = 0;
			ps->no_color1 = 1;
			return true;
		}
	return false;
}

bool gs_mtl_pipeline_key_covered(gs_mtl_pipeline_key* k)
{
	const u32 colors = k->mask & 7u;
	k->ps = (u8)gs_mtl_tfx_ps_any(k->ps);
	if (!k->blend || colors == 7u || !colors)
		return false;
	k->mask |= 7u;
	return true;
}

static u32 add_blend(u32* out, u32 count, u32 op, u32 src, u32 dst)
{
	const u32 b = GS_MTL_BLEND(op, src, dst, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO);
	u32 i;
	if ((b & 0x000FFF00u) == MTL_NO_BLEND_C)
		return count;
	for (i = 0; i < count; i++)
		if (out[i] == b)
			return count;
	if (count < GS_MTL_MAX_BLENDS)
		out[count++] = b;
	return count;
}

u32 gs_mtl_cover_blends(u32* out)
{
	/* What gs_hw_emulate_blending (GSRendererHWBlend.c) makes of the
	 * equations beside the table's: what the shader's part is added to or
	 * taken from, with and without PABE; the mixes; and the passes of
	 * the devices with no texture barriers */
	static const u8 others[][3] = {
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ONE},
		{GS_HW_BLEND_OP_SUBTRACT, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ONE},
		{GS_HW_BLEND_OP_REV_SUBTRACT, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ONE},
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_SRC1_COLOR},
		{GS_HW_BLEND_OP_SUBTRACT, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_SRC1_COLOR},
		{GS_HW_BLEND_OP_REV_SUBTRACT, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_SRC1_COLOR},
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_COLOR},
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_SRC1_COLOR},
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE},
		{GS_HW_BLEND_OP_SUBTRACT, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE},
		{GS_HW_BLEND_OP_REV_SUBTRACT, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_CONST_ONE},
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_DST_ALPHA},
		{GS_HW_BLEND_OP_SUBTRACT, GS_HW_BLEND_DST_COLOR, GS_HW_BLEND_DST_ALPHA},
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_CONST_COLOR, GS_HW_BLEND_DST_ALPHA},
		{GS_HW_BLEND_OP_SUBTRACT, GS_HW_BLEND_CONST_COLOR, GS_HW_BLEND_DST_ALPHA},
		{GS_HW_BLEND_OP_ADD, GS_HW_BLEND_DST_ALPHA, GS_HW_BLEND_CONST_ONE},
		{GS_HW_BLEND_OP_REV_SUBTRACT, GS_HW_BLEND_DST_ALPHA, GS_HW_BLEND_CONST_ONE}};
	const u32 mixes = GS_HW_BLEND_FLAG_MIX1 | GS_HW_BLEND_FLAG_MIX2 | GS_HW_BLEND_FLAG_MIX3;
	u32 count = 0, i;
	for (i = 0; i < sizeof(others) / sizeof(others[0]); i++)
		count = add_blend(out, count, others[i][0], others[i][1], others[i][2]);
	for (i = 0; i < 81; i++)
	{
		const gs_hw_blend* b = &gs_hw_blend_map[i];
		if (b->flags & GS_HW_BLEND_FLAG_CD)
			continue; /* nothing is written */
		if (b->flags & mixes)
			count = add_blend(out, count, b->op, GS_HW_BLEND_CONST_ONE, b->dst);
		count = add_blend(out, count, b->op, b->src, b->dst);
	}
	return count;
}

typedef struct cover_list
{
	gs_mtl_pipeline_key* keys;
	u32 count, max;
} cover_list;

static void add_key(cover_list* l, u32 ps, u32 target, bool depth, u32 mask, u32 blend)
{
	gs_mtl_pipeline_key k;
	u32 i;
	gs_mtl_pipeline_key_make_bits(&k, ps, target, depth, mask, blend);
	/* (few are listed twice, all of them just before) */
	for (i = l->count > 64 ? l->count - 64 : 0; i < l->count && i < l->max; i++)
		if (!memcmp(&l->keys[i], &k, sizeof(k)))
			return;
	if (l->count < l->max)
		l->keys[l->count] = k;
	l->count++;
}

static void add_utility(cover_list* l)
{
	u32 i, m;
	for (i = 0; i < GS_SHADER_CONVERT_COUNT; i++)
	{
		const u32 ps = GS_MTL_PS_CONVERT + i;
		if (i >= GS_SHADER_CONVERT_DATM_1 && i <= GS_SHADER_CONVERT_DATM_0_RTA_CORRECTION)
		{
			add_key(l, ps, GS_MTL_TARGET_NONE, true, 0, 0); /* the stencil's */
			continue;
		}
		if (gs_shader_convert_has_depth_output((int)i))
		{
			add_key(l, ps, GS_MTL_TARGET_NONE, true, 0, 0);
			continue;
		}
		if (i == GS_SHADER_CONVERT_RGBA8_TO_16_BITS || i == GS_SHADER_CONVERT_FLOAT32_TO_16_BITS
			|| i == GS_SHADER_CONVERT_FLOAT32_TO_32_BITS)
		{
			add_key(l, ps, GS_MTL_TARGET_R16UI, false, 15, 0);
			add_key(l, ps, GS_MTL_TARGET_R32UI, false, 15, 0);
			continue;
		}
		if (i == GS_SHADER_CONVERT_COPY)
		{
			for (m = 1; m < 16; m++)
			{
				add_key(l, ps, GS_MTL_TARGET_RGBA8, false, m, 0);
				add_key(l, ps, GS_MTL_TARGET_RGBA16, false, m, 0);
			}
			add_key(l, ps, GS_MTL_TARGET_R8, false, 15, 0);
			continue;
		}
		if (i == GS_SHADER_CONVERT_RGBA_TO_8I)
		{
			add_key(l, ps, GS_MTL_TARGET_R8, false, 15, 0);
			continue;
		}
		if (i == GS_SHADER_CONVERT_COLCLIP_INIT)
			add_key(l, ps, GS_MTL_TARGET_RGBA16, false, 15, 0);
		add_key(l, ps, GS_MTL_TARGET_RGBA8, false, 15, 0);
		add_key(l, ps, GS_MTL_TARGET_RGBA8, false, 7, 0);
		add_key(l, ps, GS_MTL_TARGET_RGBA8, false, 8, 0);
		add_key(l, ps, GS_MTL_TARGET_RGBA8, false, gs_shader_convert_write_mask((int)i), 0);
	}
	for (i = 0; i < 2; i++)
		add_key(l, GS_MTL_PS_MERGE + i, GS_MTL_TARGET_RGBA8, false, 15, GS_MTL_BLEND_OVER);
	for (i = GS_MTL_PS_INTERLACE; i < GS_MTL_PS_FETCH; i++)
		add_key(l, i, GS_MTL_TARGET_RGBA8, false, 15, 0);
}

/* A function that takes any selector, for a target of a kind: every mask,
 * and every blend of the colours with and without the alpha */
static void add_draws(cover_list* l, u32 ps, u32 target, bool depth, const u32* blends, u32 count,
	bool two_colours)
{
	/* the alpha test's verdict on the alpha, by the second colour */
	const u32 verdict = GS_MTL_BLEND(GS_HW_BLEND_OP_ADD, GS_HW_BLEND_CONST_ONE, GS_HW_BLEND_CONST_ZERO,
		GS_HW_BLEND_SRC1_ALPHA, GS_HW_BLEND_INV_SRC1_ALPHA);
	u32 i, m;
	for (m = 0; m < 16; m++)
		add_key(l, ps, target, depth, m, 0);
	if (!count)
		return;
	if (two_colours)
		for (m = 8; m < 16; m++)
			add_key(l, ps, target, depth, m, verdict);
	for (i = 0; i < count; i++)
	{
		if (!two_colours && (GS_HW_BLEND_IS_DUAL_SOURCE(GS_MTL_BLEND_SRC(blends[i]))
			|| GS_HW_BLEND_IS_DUAL_SOURCE(GS_MTL_BLEND_DST(blends[i]))))
			continue;
		add_key(l, ps, target, depth, 7, blends[i]);
		add_key(l, ps, target, depth, 15, blends[i]);
		if (!two_colours)
			continue;
		add_key(l, ps, target, depth, 15, (blends[i] & ~0x0FF00000u) | (verdict & 0x0FF00000u));
	}
}

u32 gs_mtl_cover(bool tfx, u32 read, bool two_colours, gs_mtl_pipeline_key* keys, u32 max)
{
	cover_list l;
	u32 blends[GS_MTL_MAX_BLENDS];
	u32 count, r, t, z;
	l.keys  = keys;
	l.max   = max;
	l.count = 0;
	add_utility(&l);
	if (tfx)
	{
		count = gs_mtl_cover_blends(blends);
		/* (where the attachment is read, the target of the colour clip is
		 * never made: the shader clips) */
		for (t = GS_MTL_TARGET_RGBA8; t <= (u32)(read == GS_MTL_READ_FETCH ? GS_MTL_TARGET_RGBA8 : GS_MTL_TARGET_RGBA16); t++)
			for (r = 0; r < 2; r++)
			{
				gs_mtl_tfx_class c;
				memset(&c, 0, sizeof(c));
				c.read        = (u8)(r ? read : GS_MTL_READ_NONE);
				c.may_discard = 1;
				c.tex         = GS_MTL_TEX_ANY;
				for (z = 0; z < 2; z++)
				{
					/* (what reads the attachment blends for itself) */
					const u32 n = c.read == GS_MTL_READ_FETCH ? 0 : count;
					c.depth_write = (u8)z;
					if (!z)
						add_draws(&l, GS_MTL_PS_TFX + gs_mtl_tfx_index(&c), t, false, blends, n, two_colours);
					add_draws(&l, GS_MTL_PS_TFX + gs_mtl_tfx_index(&c), t, true, blends, n, two_colours);
				}
			}
		/* depth alone */
		for (z = 0; z < 2; z++)
		{
			gs_mtl_tfx_class c;
			memset(&c, 0, sizeof(c));
			c.may_discard = 1;
			c.tex         = GS_MTL_TEX_ANY;
			c.depth_write = (u8)z;
			add_key(&l, GS_MTL_PS_TFX + gs_mtl_tfx_index(&c), GS_MTL_TARGET_NONE, true, 0, 0);
		}
	}
	return l.count <= l.max ? l.count : 0;
}
