/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_DEKO_PROGRAMS_H
#define GS_DEKO_PROGRAMS_H

/* The deko3d renderer's programs. A console has no shader compiler, so
 * every program is compiled ahead (tools/deko3d) and built into the core;
 * this lists them, and says which one a draw takes. Nothing here needs the
 * SDK: the generator and the tests build it on the host.
 *
 * The pixel selector is far too large to compile each value of. The TFX
 * programs are tfx_fs.glsl's dynamic shader, which reads the selector from
 * a uniform block, built once whole for each way a draw can shape the
 * hardware's work, and again with what that way rules out taken out:
 *
 *  - the interface: a flat or smooth colour, the primitive ID test;
 *  - no discard and no depth written, which lets the depth test run
 *    before the shader;
 *  - no read of the target;
 *  - how the texture is read: not at all, once through the sampler, as a
 *    colour filtered or wrapped in the shader, through a palette, or in
 *    every other way (depth, channels, shuffles, the hacks).
 *
 * The last class of each takes any selector, so there is a program for
 * every draw, and a draw takes the narrowest that covers it
 * (gs_dk_tfx_ps). tests/dkprograms holds the choice to both. */

#include <boolean.h>

#include "common/Pcsx2Defs.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSHWDrawConfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The vertex programs: the utility passes', then the TFX ones by flat (0)
 * or smooth (1) colour and GS_HW_VS_EXPAND_* */
#define GS_DK_VS_CONVERT 0
#define GS_DK_VS_TFX     1
#define GS_DK_VS_COUNT   (GS_DK_VS_TFX + 2 * 4)

/* The pixel programs: GS_SHADER_CONVERT_*, the primitive ID test's first
 * image by SetDATM, the merge's two, GS_SHADER_INTERLACE_*, VR's range
 * and eye, then TFX's */
#define GS_DK_PS_CONVERT   0
#define GS_DK_PS_PRIMID    (GS_DK_PS_CONVERT + GS_SHADER_CONVERT_COUNT)
#define GS_DK_PS_MERGE     (GS_DK_PS_PRIMID + 4)
#define GS_DK_PS_INTERLACE (GS_DK_PS_MERGE + 2)
#define GS_DK_PS_VR        (GS_DK_PS_INTERLACE + GS_SHADER_INTERLACE_COUNT)
#define GS_DK_PS_TFX       (GS_DK_PS_VR + 2)

/* A TFX pixel program's class: how it reads its texture... */
#define GS_DK_TEX_NONE    0
#define GS_DK_TEX_PLAIN   1
#define GS_DK_TEX_COLOR   2
#define GS_DK_TEX_PALETTE 3
#define GS_DK_TEX_ANY     4
#define GS_DK_TEX_COUNT   5
/* ...and which primitive ID pass it is of: neither, the one that finds
 * the last primitive let through (ps.date 1 and 2), the test (3) */
#define GS_DK_DATE_NONE   0
#define GS_DK_DATE_FIND   1
#define GS_DK_DATE_TEST   2

typedef struct gs_dk_tfx_class
{
	u8 smooth;       /* the colour interpolated */
	u8 date;         /* GS_DK_DATE_* */
	u8 depth_write;  /* the depth clamped in the shader */
	u8 may_discard;
	u8 reads_target;
	u8 tex;          /* GS_DK_TEX_* */
} gs_dk_tfx_class;

/* By colour: the primitive ID passes', which take any selector, then
 * depth write, discard, target read and texture */
#define GS_DK_TFX_PER_COLOR (2 + 2 * 2 * 2 * GS_DK_TEX_COUNT)
#define GS_DK_PS_COUNT      (GS_DK_PS_TFX + 2 * GS_DK_TFX_PER_COLOR)
#define GS_DK_PROGRAMS      (GS_DK_VS_COUNT + GS_DK_PS_COUNT)

/* The class of the TFX pixel program index (from GS_DK_PS_TFX), and the
 * program of a class */
void gs_dk_tfx_class_of(u32 index, gs_dk_tfx_class* c);
u32 gs_dk_tfx_index(const gs_dk_tfx_class* c);

/* What a selector can do, as tfx_fs.glsl does it */
bool gs_dk_ps_may_discard(const gs_hw_ps_selector* ps);
bool gs_dk_ps_reads_target(const gs_hw_ps_selector* ps);
u32 gs_dk_ps_tex(const gs_hw_ps_selector* ps);

/* The programs a draw takes */
u32 gs_dk_tfx_vs(gs_hw_vs_selector vs);
u32 gs_dk_tfx_ps(const gs_hw_ps_selector* ps);

#ifdef __cplusplus
}
#endif

#endif
