/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DYNAMIC_KEY_H
#define GS_DYNAMIC_KEY_H

/* The dynamic TFX shaders' key: tfx_fs.glsl and tfx_vs.glsl built with
 * PS_DYNAMIC and VS_DYNAMIC read the selectors from a uniform block
 * (cb_key) rather than having them compiled in. The OpenGL renderer draws
 * with them while a program of a selector's own is compiled; the deko3d
 * renderer, whose programs are all compiled ahead, draws with them alone. */

#include <string.h>

#include <retro_inline.h>

#include "common/Pcsx2Defs.h"
#include "GSHWDrawConfig.h"

/* The pixel selector's fields as tfx_fs.glsl's macros, each in the bits
 * after the last and none across a word: PsKey (gs_dynamic_key_place) */
#define GS_DYNAMIC_PS_FIELDS(X) \
	X(PS_FST, fst, 1) X(PS_WMS, wms, 2) X(PS_WMT, wmt, 2) X(PS_ADJS, adjs, 1) X(PS_ADJT, adjt, 1) \
	X(PS_AEM_FMT, aem_fmt, 2) X(PS_PAL_FMT, pal_fmt, 2) X(PS_DST_FMT, dst_fmt, 2) X(PS_DEPTH_FMT, depth_fmt, 2) \
	X(PS_CHANNEL_FETCH, channel, 3) X(PS_URBAN_CHAOS_HLE, urban_chaos_hle, 1) \
	X(PS_TALES_OF_ABYSS_HLE, tales_of_abyss_hle, 1) X(PS_TEX_IS_FB, tex_is_fb, 1) X(PS_AEM, aem, 1) \
	X(PS_TFX, tfx, 3) X(PS_TCC, tcc, 1) X(PS_ATST, atst, 3) X(PS_AFAIL, afail, 3) X(PS_FOG, fog, 1) \
	X(PS_BLEND_HW, blend_hw, 3) X(PS_A_MASKED, a_masked, 1) X(PS_FBA, fba, 1) X(PS_LTF, ltf, 1) \
	X(PS_AUTOMATIC_LOD, automatic_lod, 1) X(PS_MANUAL_LOD, manual_lod, 1) X(PS_COLCLIP, colclip, 1) \
	X(PS_DATE, date, 3) X(PS_TCOFFSETHACK, tcoffsethack, 1) X(PS_REGION_RECT, region_rect, 1) \
	X(PS_SAMPLE_MAP, sample_map, 1) X(PS_NATIVE_TAPS, native_taps, 1) X(PS_BLEND_A, blend_a, 2) \
	X(PS_BLEND_B, blend_b, 2) X(PS_BLEND_C, blend_c, 2) X(PS_BLEND_D, blend_d, 2) X(PS_IIP, iip, 1) \
	X(PS_SHUFFLE, shuffle, 1) X(PS_SHUFFLE_SAME, shuffle_same, 1) X(PS_PROCESS_BA, process_ba, 2) \
	X(PS_PROCESS_RG, process_rg, 2) X(PS_SHUFFLE_ACROSS, shuffle_across, 1) X(PS_READ16_SRC, real16src, 1) \
	X(PS_WRITE_RG, write_rg, 1) X(PS_FBMASK, fbmask, 1) X(PS_COLCLIP_HW, colclip_hw, 1) \
	X(PS_RTA_CORRECTION, rta_correction, 1) X(PS_RTA_SRC_CORRECTION, rta_source_correction, 1) \
	X(PS_DITHER, dither, 2) X(PS_DITHER_ADJUST, dither_adjust, 1) X(PS_ZCLAMP, zclamp, 1) \
	X(PS_BLEND_MIX, blend_mix, 2) X(PS_ROUND_INV, round_inv, 1) X(PS_FIXED_ONE_A, fixed_one_a, 1) \
	X(PS_PABE, pabe, 1) X(PS_SCANMSK, scanmsk, 2) X(PS_NO_COLOR, no_color, 1) X(PS_NO_COLOR1, no_color1, 1)

/* The next field's place: in the word it starts in, else the next */
static INLINE u32 gs_dynamic_key_place(u32* at, u32 bits)
{
	u32 place;
	if ((*at & 31u) + bits > 32u)
		*at = (*at + 31u) & ~31u;
	place = *at;
	*at += bits;
	return place;
}

/* The key's eight words: the pixel selector packed as PsKey, then the
 * vertex selector's texture coordinates and point size (VsKey) */
static INLINE void gs_dynamic_key_pack(const gs_hw_ps_selector* sel, gs_hw_vs_selector vs, u32 key[8])
{
	u32 at = 0, place;
	memset(key, 0, 8 * sizeof(u32));
#define GS_DYNAMIC_PACK(name, field, bits) \
	place = gs_dynamic_key_place(&at, bits); \
	key[place >> 5] |= ((u32)sel->field & ((1u << bits) - 1u)) << (place & 31u);
	GS_DYNAMIC_PS_FIELDS(GS_DYNAMIC_PACK)
#undef GS_DYNAMIC_PACK
	key[4] = (u32)vs.fst | ((u32)vs.point_size << 1);
}

#endif
