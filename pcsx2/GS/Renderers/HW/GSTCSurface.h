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

/* The texture cache's surfaces as C sees them: what a surface, a source
 * or a target, has of its texture, and a target's validity and dirty
 * rectangles, with what is done to them on their own. C++ has them as
 * the bases of GSTextureCache::Surface and GSTextureCache::Target. */

#ifndef GS_TC_SURFACE_H
#define GS_TC_SURFACE_H

#include "common/Pcsx2Defs.h"
#include "../../GSRegs.h"
#include "../../gs_vector.h"
#include "../../gs_rect.h"
#include "../Common/GSDirtyRect.h"

#ifdef __cplusplus
class GSTexture;
#define GS_TC_TEX GSTexture
extern "C" {
#else
struct GSTexture;
#define GS_TC_TEX struct GSTexture
#endif

/* The last block a surface can end at, and the hint a new one has */
#define GS_TC_MAX_BP 0x3fff

/* A range of blocks [a_bp, a_end] against [b_bp, b_end]: both the right
 * way round, and overlapping */
static INLINE bool gs_tc_check_overlap(u32 a_bp, u32 a_end, u32 b_bp, u32 b_end)
{
	return a_bp <= a_end && b_bp <= b_end && a_bp <= b_end && a_end >= b_bp;
}

/* What every surface has */
#define GS_TC_SURFACE_FIELDS \
	GS_TC_TEX* m_texture; \
	GIFRegTEX0 m_TEX0; \
	GIFRegTEXA m_TEXA; \
	PCSX2_LANG_TYPE(GSVector2i, gs_point) m_unscaled_size; \
	float m_scale; \
	int m_age; \
	u32 m_end_block;         /* hint of the surface area */ \
	bool m_32_bits_fmt;      /* to detect 32 bits read as a 16 bits texture */ \
	bool m_was_dst_matched; \
	bool m_shared_texture;

typedef struct gs_tc_surface
{
	GS_TC_SURFACE_FIELDS
} gs_tc_surface;

/* A render target or depth buffer: a surface, then its own */
typedef struct gs_tc_target
{
	GS_TC_SURFACE_FIELDS
	int m_type; /* GS_TC_RENDER_TARGET or GS_TC_DEPTH_STENCIL */
	int m_alpha_max;
	int m_alpha_min;
	bool m_alpha_range;
	/* Valid alpha means "we have rendered to the alpha channel of this
	 * target"; false, the alpha in local memory is still up to date. */
	bool m_valid_alpha_low;
	bool m_valid_alpha_high;
	bool m_valid_rgb;
	bool m_rt_alpha_scale;
	bool m_downscaled;
	int m_last_draw;
	bool m_is_frame;
	bool m_used;
	/* The last draw wrote the target at its own width, pixel for pixel,
	 * so its texture holds the pages where that width puts them; a
	 * shuffle's emulation lays them out as the picture it moves. */
	bool m_drawn_at_width;
	/* Read as a texture at its own width: under the Normal half-pixel
	 * offset, a draw to it moves half a native pixel (see SetupIA). */
	bool m_half_pixel_shift;
	PCSX2_LANG_TYPE(GSDirtyRectList, gs_dirty_rect_list) m_dirty;
	PCSX2_LANG_TYPE(GSVector4i, gs_vec4i) m_valid;
	PCSX2_LANG_TYPE(GSVector4i, gs_vec4i) m_drawn_since_read;
	int readbacks_since_draw;
} gs_tc_target;

enum
{
	GS_TC_RENDER_TARGET,
	GS_TC_DEPTH_STENCIL
};

/* Whether the surface wraps past the end of local memory, and its end
 * block not wrapped at 0x3fff, for overlap tests */
static INLINE bool gs_tc_surface_wraps(const gs_tc_surface* s) { return s->m_end_block < s->m_TEX0.TBP0; }
static INLINE u32 gs_tc_surface_unwrapped_end(const gs_tc_surface* s)
{
	return s->m_end_block + (gs_tc_surface_wraps(s) ? GS_MAX_BLOCKS : 0);
}

/* Whether the surface holds the whole of r of a buffer at bp, bw, psm
 * (colour formats), and whether any of it */
bool gs_tc_surface_inside(const gs_tc_surface* s, u32 bp, u32 bw, u32 psm, const int r[4]);
bool gs_tc_surface_overlaps(const gs_tc_surface* s, u32 bp, u32 bw, u32 psm, const int r[4]);

/* A target as a surface */
#define GS_TC_TARGET_SURFACE(t) ((gs_tc_surface*)(void*)(t))

/* The channels a draw of psm writing all but fbmsk makes valid */
void gs_tc_target_update_valid_channels(gs_tc_target* t, u32 psm, u32 fbmsk);
/* Whether it has what a read as psm needs. A 24-bit target read as 32
 * for its alpha is made 32-bit, its alpha dirtied from local memory. */
bool gs_tc_target_has_valid_bits(gs_tc_target* t, u32 psm, bool req_color, bool req_alpha);
/* The area drawn since it was last read, or valid, cut to r or grown by
 * it (when the area is empty, or can_resize) */
void gs_tc_target_resize_drawn(gs_tc_target* t, const int r[4]);
void gs_tc_target_update_drawn(gs_tc_target* t, const int r[4], bool can_resize);
void gs_tc_target_resize_validity(gs_tc_target* t, const int r[4]);
void gs_tc_target_update_validity(gs_tc_target* t, const int r[4], bool can_resize);
/* r, written in psm at width bw on channels rgba, marked as newer in
 * local memory: merged with what it lines up with, or skipped where one
 * as written holds it */
void gs_tc_target_add_dirty(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba);

#ifdef __cplusplus
}
#endif

#endif
