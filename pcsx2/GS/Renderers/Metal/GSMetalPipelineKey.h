/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_METAL_PIPELINE_KEY_H
#define GS_METAL_PIPELINE_KEY_H

/* What a Metal pipeline state is made of, and the cover: the pipelines
 * made before the first frame, so that nothing is made at a draw. Nothing
 * here needs Metal (tests/mtlprograms).
 *
 * A pipeline state holds the two functions, the target's format, whether
 * there is a depth buffer, the blend and the colour mask. There are far too
 * many of those with the pixel functions' classes to make them all, but
 * few with only the functions that take any selector (gs_mtl_tfx_ps_any):
 * the hardware blends a GS blend can become are some fifty
 * (gs_mtl_cover_blends). So the cover is these functions with each of
 * them, and any draw has a pipeline that draws exactly what its own would:
 *
 *  - its function's place is taken by the one for any selector, which is
 *    the same GLSL with nothing taken out;
 *  - a blend with some but not all of the colours masked is drawn whole
 *    into a copy, of which the channels it writes are then copied back
 *    (GSDeviceMTL.c): with a mask of the colours, of everything, or, not
 *    blended, of anything, it is in the cover as it is.
 *
 * Its own pipeline is made on a worker thread meanwhile. */

#include <boolean.h>

#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSHWDrawConfig.h"
#include "GSMetalPrograms.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The formats drawn into */
#define GS_MTL_TARGET_NONE   0
#define GS_MTL_TARGET_RGBA8  1
#define GS_MTL_TARGET_RGBA16 2
#define GS_MTL_TARGET_R8     3
#define GS_MTL_TARGET_R16UI  4
#define GS_MTL_TARGET_R32UI  5

typedef struct gs_mtl_pipeline_key
{
	u8 ps;     /* GS_MTL_PS_* (which says the vertex function) */
	u8 target; /* GS_MTL_TARGET_* */
	u8 depth;  /* a depth and stencil buffer is attached */
	u8 mask;   /* as gs_hw_color_mask */
	u32 blend; /* 0: none; else 1 and, from bit 8 on, the operation and the
	              factors (GS_HW_BLEND_*), 4 bits each: colour and alpha */
} gs_mtl_pipeline_key;

#define GS_MTL_BLEND(op, src, dst, src_a, dst_a) \
	(1u | ((u32)(op) << 8) | ((u32)(src) << 12) | ((u32)(dst) << 16) | ((u32)(src_a) << 20) | ((u32)(dst_a) << 24))
#define GS_MTL_BLEND_OP(b)    (((b) >> 8) & 15u)
#define GS_MTL_BLEND_SRC(b)   (((b) >> 12) & 15u)
#define GS_MTL_BLEND_DST(b)   (((b) >> 16) & 15u)
#define GS_MTL_BLEND_SRC_A(b) (((b) >> 20) & 15u)
#define GS_MTL_BLEND_DST_A(b) (((b) >> 24) & 15u)

/* The utility passes' only blend: over, the target's alpha replaced */
#define GS_MTL_BLEND_OVER \
	GS_MTL_BLEND(GS_HW_BLEND_OP_ADD, GS_HW_BLEND_SRC_ALPHA, GS_HW_BLEND_INV_SRC_ALPHA, GS_HW_BLEND_CONST_ONE, \
		GS_HW_BLEND_CONST_ZERO)

/* The key of a draw or a pass, with what does nothing left out: blends
 * alike in all they do are one, and so are masks. blend may be NULL. */
void gs_mtl_pipeline_key_make(gs_mtl_pipeline_key* k, u32 ps, u32 target, bool depth, u32 mask,
	const gs_hw_blend_state* blend);
void gs_mtl_pipeline_key_make_bits(gs_mtl_pipeline_key* k, u32 ps, u32 target, bool depth, u32 mask, u32 blend);
/* A function that reads the colour attachment has no second colour to give
 * the blend unit. The renderer has such a draw blended in the shader, but
 * for some whose colours are not clamped and cannot pass one. True if ps
 * and blend are such a draw: ps then blends, by the blend's constant where
 * it has one, and nothing is left for the hardware. */
bool gs_mtl_blend_in_shader(gs_hw_ps_selector* ps, const gs_hw_blend_state* blend);
/* The cover's for a TFX key: the function that takes any selector. True
 * if the mask has to be done by a copy as well (the key then has the
 * mask to draw with). */
bool gs_mtl_pipeline_key_covered(gs_mtl_pipeline_key* k);

/* Every hardware blend of colours a draw can ask for (as keys with an
 * alpha of ONE, ZERO), at most GS_MTL_MAX_BLENDS of them: at any accuracy
 * of the blending, which may change in play */
#define GS_MTL_MAX_BLENDS 96
u32 gs_mtl_cover_blends(u32* out);

/* The cover: the utility passes', then if tfx the draws', on a device that
 * reads the target as read says, and has a second colour to blend by or
 * has not (no draw asks for one then: gs_device_features). Their number, all of them in keys; or 0
 * where max is not room for them. */
#define GS_MTL_MAX_COVER 4096
u32 gs_mtl_cover(bool tfx, u32 read, bool two_colours, gs_mtl_pipeline_key* keys, u32 max);

#ifdef __cplusplus
}
#endif

#endif
