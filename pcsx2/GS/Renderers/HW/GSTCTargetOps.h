/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* GPU work on the texture cache's targets that needs nothing but the
 * targets and the device: alpha scaled in and out of a render target,
 * pages copied between targets, a depth buffer's RGB taken into a colour
 * target, and the conversions of a value between colour and depth. C89. */

#ifndef GS_TC_TARGET_OPS_H
#define GS_TC_TARGET_OPS_H

#include "GSTCSurface.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The pages one copy can take (63 pages by 64 rows of them, and some) */
#define GS_TC_COPY_PAGES_MAX 4096u

/* The scratch the page copies are listed in, made once and kept */
void gs_tc_target_ops_init(void);
void gs_tc_target_ops_free(void);

/* A size at a scale, rounded up */
void gs_tc_scale_size(int out[2], int w, int h, float scale);

/* A colour as the depth a conversion (gs_shader_convert, one of the
 * RGB*_TO_FLOAT ones) reads it as; clip_control: 32-bit depth, else 24 */
float gs_tc_colour_to_depth(u32 c, int convert, bool clip_control);

/* A render target's alpha into the range draws see (scale) or back (not),
 * over its valid area; a no-op for depth, a target already so, or one
 * never drawn with alpha. */
void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale);

/* num_pages pages from src (as if bw sbw, from page src_offset) to dst
 * (dbw, dst_offset), in one batch through shader */
void gs_tc_copy_pages(const gs_tc_target* src, u32 sbw, u32 src_offset, gs_tc_target* dst, u32 dbw, u32 dst_offset,
	u32 num_pages, int shader);

/* depth_src's depth as dst's RGB, dst grown to depth_src's valid size if
 * smaller (its alpha kept, its new size remembered in heights and its
 * texture's bytes in *target_memory), dst's dirty RGB there dropped;
 * update brings depth_src up to date first. False when no texture. */
bool gs_tc_copy_rgb_from_depth(gs_tc_target* dst, gs_tc_target* depth_src, void (*update)(gs_tc_target* t),
	u64* target_memory, gs_fast_list* heights);

#ifdef __cplusplus
}
#endif

#endif
