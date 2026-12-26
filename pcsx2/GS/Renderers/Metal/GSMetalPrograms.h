/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_METAL_PROGRAMS_H
#define GS_METAL_PROGRAMS_H

/* The Metal renderer's shader functions. They are AIR, compiled ahead
 * (tools/metal) and built into the core: nothing is compiled from source
 * at run time and there is no Metal source. This lists them, and says
 * which one a draw takes. Nothing here needs Metal: the generator and the
 * tests build it on any host.
 *
 * The pixel selector is far too large to compile each value of. The TFX
 * functions are the OpenGL renderer's dynamic shaders, which read the
 * selector from a constant block (GSDynamicKey.h). The pixel one is built
 * once for each way a draw can shape the hardware's work, with what that
 * way rules out taken out:
 *
 *  - how the target is read: not at all, as the colour attachment (a tile
 *    GPU has it at hand), or as a texture, which is a copy of it or, where
 *    there are texture barriers, the target itself;
 *  - no discard, which lets the depth test run before the shader;
 *  - how the texture is read: not at all, once through the sampler, as a
 *    colour filtered or wrapped in the shader, through a palette, or in
 *    every other way (depth, channels, shuffles, the hacks);
 *  - the depth clamped in the shader, seldom enough for one function that
 *    takes any selector.
 *
 * The vertex function is one: it loads its vertices itself, expands points,
 * lines and sprites as the key says, and gives the colour both flat and
 * smooth. The functions that take any selector are what a draw is drawn
 * with while the pipeline of its own class is built (GSMetalPipelines.h).
 * tests/mtlprograms holds the choice to all of this. */

#include <boolean.h>

#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSHWDrawConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The vertex functions */
#define GS_MTL_VS_CONVERT 0
#define GS_MTL_VS_TFX     1
#define GS_MTL_VS_COUNT   2

/* The pixel functions: GS_SHADER_CONVERT_*, the merge's two,
 * GS_SHADER_INTERLACE_*, VR's range and eye, what the device tries its
 * colour attachment reads with (GSDeviceMTL.c), then TFX's */
#define GS_MTL_PS_CONVERT   0
#define GS_MTL_PS_MERGE     (GS_MTL_PS_CONVERT + GS_SHADER_CONVERT_COUNT)
#define GS_MTL_PS_INTERLACE (GS_MTL_PS_MERGE + 2)
#define GS_MTL_PS_VR        (GS_MTL_PS_INTERLACE + GS_SHADER_INTERLACE_COUNT)
#define GS_MTL_PS_FETCH     (GS_MTL_PS_VR + 2)
#define GS_MTL_PS_TFX       (GS_MTL_PS_FETCH + 1)

/* How a TFX pixel function reads its texture... */
#define GS_MTL_TEX_NONE    0
#define GS_MTL_TEX_PLAIN   1
#define GS_MTL_TEX_COLOR   2
#define GS_MTL_TEX_PALETTE 3
#define GS_MTL_TEX_ANY     4
#define GS_MTL_TEX_COUNT   5
/* ...and the target */
#define GS_MTL_READ_NONE    0
#define GS_MTL_READ_FETCH   1
#define GS_MTL_READ_TEXTURE 2
#define GS_MTL_READ_COUNT   3

typedef struct gs_mtl_tfx_class
{
	u8 read;        /* GS_MTL_READ_* */
	u8 depth_write; /* the depth clamped in the shader: may_discard, GS_MTL_TEX_ANY */
	u8 may_discard;
	u8 tex;         /* GS_MTL_TEX_* */
} gs_mtl_tfx_class;

/* By how the target is read: discard and texture, then the depth write */
#define GS_MTL_TFX_PER_READ (2 * GS_MTL_TEX_COUNT + 1)
#define GS_MTL_TFX_COUNT    (GS_MTL_READ_COUNT * GS_MTL_TFX_PER_READ)
#define GS_MTL_PS_COUNT     (GS_MTL_PS_TFX + GS_MTL_TFX_COUNT)
#define GS_MTL_PROGRAMS     (GS_MTL_VS_COUNT + GS_MTL_PS_COUNT)

/* A TFX pixel function that does not read the attachment has a second
 * colour for the blend. Those are AIR 2.0, which macOS before 10.13 and iOS
 * and tvOS before 11 do not take, and a GPU's driver might refuse them. So
 * each is there again with the first colour alone, in AIR 1.8 as everything
 * else: after the programs, in their order. The device takes one kind or
 * the other (GSDeviceMTL.c); the programs' numbers stay. */
#define GS_MTL_ONE_COLOUR_COUNT (2 * GS_MTL_TFX_PER_READ)
#define GS_MTL_FUNCTIONS        (GS_MTL_PROGRAMS + GS_MTL_ONE_COLOUR_COUNT)

/* What the key has beside the selectors (the word after the vertex one's):
 * the source is an 8-bit texture, whose indices are its red (the other
 * renderers have the API give it as the alpha too, which Metal does only
 * from macOS 10.15 on) */
#define GS_MTL_KEY_SRC_RED 1u
/* The primitives are lines, a vertex and the one after it. A flat line's
 * colour is the GS's last vertex's and Metal's first one's: the vertex
 * function gives each vertex the next one's as its flat colour. (Drawn from
 * its end to its start, as the other primitives are turned round, a line
 * would be without its first pixel, not its last.) */
#define GS_MTL_KEY_LINES   2u

/* The constants' places (tools/metal/gen_air.py goes by the GLSL's
 * bindings): buffers of a vertex function, */
#define GS_MTL_VS_VERTICES 4
#define GS_MTL_VS_CB       1
/* of a pixel one, */
#define GS_MTL_PS_CB       0
#define GS_MTL_PS_UTIL     3
/* and of both */
#define GS_MTL_KEY_CB      2
/* A pixel function's textures: the source, the palette, the target */
#define GS_MTL_TEXTURES    3

/* The class of the TFX pixel function index (from GS_MTL_PS_TFX), and the
 * function of a class */
void gs_mtl_tfx_class_of(u32 index, gs_mtl_tfx_class* c);
u32 gs_mtl_tfx_index(const gs_mtl_tfx_class* c);

/* The function with one colour of a program, or the program itself if it
 * has no second one; and the program of a function */
u32 gs_mtl_one_colour_of(u32 program);
u32 gs_mtl_program_of(u32 function);

/* What a selector can do, as tfx_fs.glsl does it */
bool gs_mtl_ps_may_discard(const gs_hw_ps_selector* ps);
bool gs_mtl_ps_reads_target(const gs_hw_ps_selector* ps);
u32 gs_mtl_ps_tex(const gs_hw_ps_selector* ps);

/* The pixel function a draw takes, on a device that reads the target as
 * read says; and the one that takes any selector in its place */
u32 gs_mtl_tfx_ps(const gs_hw_ps_selector* ps, u32 read);
u32 gs_mtl_tfx_ps_any(u32 ps);

#ifdef __cplusplus
}
#endif

#endif
