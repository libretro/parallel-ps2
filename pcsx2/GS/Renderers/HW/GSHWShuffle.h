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

/* The hardware renderer's texture and channel shuffle tests: what kind of
 * shuffle a draw is, whether the next draw goes on with it, and the
 * rectangles a shuffle covers. C89. */

#ifndef GS_HW_SHUFFLE_H
#define GS_HW_SHUFFLE_H

#include "GSRendererHWState.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How a texture shuffle draws (gs_hw_shuffle_info.type; C++:
 * GSHWTextureShuffleType, in this order) */
enum
{
	GS_HW_TS_NONE,
	GS_HW_TS_COPY,
	GS_HW_TS_OFFSET,
	GS_HW_TS_REGION_REPEAT8,
	GS_HW_TS_REGION_REPEAT16,
	GS_HW_TS_REVERSE,
	GS_HW_TS_SWIZZLE,
	GS_HW_TS_SWIZZLE_TEX32,
	GS_HW_TS_TWO_PIXEL,
	GS_HW_TS_GAPPED_SWIZZLE,
	GS_HW_TS_HACK_SHUFFLE
};

/* The channels it reads and writes (gs_hw_shuffle_info.channels; C++:
 * GSHWTextureShuffleChannels) */
#define GS_HW_TSC_RED_TO_BLUE 0x1u
#define GS_HW_TSC_BLUE_TO_RED 0x2u
#define GS_HW_TSC_GREEN_TO_ALPHA 0x4u
#define GS_HW_TSC_ALPHA_TO_GREEN 0x8u
#define GS_HW_TSC_RED_COPY 0x10u
#define GS_HW_TSC_GREEN_COPY 0x20u
#define GS_HW_TSC_BLUE_COPY 0x40u
#define GS_HW_TSC_ALPHA_COPY 0x80u
#define GS_HW_TSC_BLUE_TO_ALPHA 0x100u
#define GS_HW_TSC_WRITE_RED (GS_HW_TSC_BLUE_TO_RED | GS_HW_TSC_RED_COPY)
#define GS_HW_TSC_WRITE_GREEN (GS_HW_TSC_ALPHA_TO_GREEN | GS_HW_TSC_GREEN_COPY)
#define GS_HW_TSC_WRITE_BLUE (GS_HW_TSC_RED_TO_BLUE | GS_HW_TSC_BLUE_COPY)
#define GS_HW_TSC_WRITE_ALPHA (GS_HW_TSC_GREEN_TO_ALPHA | GS_HW_TSC_ALPHA_COPY | GS_HW_TSC_BLUE_TO_ALPHA)

/* A 32-bit frame mask as the 16-bit one it is in a 16-bit frame */
u32 gs_hw_mask_32_to_16(u32 m);
/* The texture shuffle the draw is, if any (m_texture_shuffle_info) */
void gs_hw_detect_texture_shuffle(gs_renderer_hw* r);
/* That again with the target and texture found: a 16-bit source that
 * really is one, or a 32-bit source and target read as 16 bits */
void gs_hw_detect_texture_shuffle_second_pass(gs_renderer_hw* r, const gs_tc_target* rt, const gs_tc_source* tex);
/* Whether the next draw is the same shuffle on the next pages: counted
 * into m_split_texture_shuffle_* when it is */
bool gs_hw_is_split_texture_shuffle(gs_renderer_hw* r, const gs_tc_target* rt);
/* The rect a split shuffle covers so far, page aligned */
void gs_hw_split_texture_shuffle_draw_rect(const gs_renderer_hw* r, int out[4]);
/* The channels a 16-bit frame's mask keeps, as a 32-bit mask */
u32 gs_hw_texture_shuffle_fbmsk(const gs_renderer_hw* r);
/* The shuffle's sprites redrawn as one quad over what it reads and
 * writes, as 32-bit pixels (m_r, the vertices, the scissor, the bounds) */
void gs_hw_convert_sprite_texture_shuffle(gs_renderer_hw* r, gs_tc_target* rt, const gs_tc_source* tex);
/* The draw config for a texture shuffle (converted as above) or for the
 * frame mask of any other draw */
void gs_hw_emulate_texture_shuffle_and_fbmask(gs_renderer_hw* r, gs_tc_target* rt, const gs_tc_source* tex);
/* Whether the draw is a channel shuffle of src the shaders can do (test
 * only), or the draw config set for it and the draw made one sprite over
 * what it covers; one that is not leaves m_channel_shuffle off */
bool gs_hw_emulate_channel_shuffle(gs_renderer_hw* r, gs_tc_target* src, bool test_only);
/* Whether the draw is a channel shuffle of src, into m_channel_shuffle */
bool gs_hw_test_channel_shuffle(gs_renderer_hw* r, gs_tc_target* src);
/* The rect num_pages pages of a buffer bw pages wide cover */
void gs_hw_draw_rect_for_pages(u32 bw, u32 psm, u32 num_pages, int out[4]);

/* Whether the next draw has the registers of this one, but for where it
 * reads and writes */
bool gs_hw_next_draw_matches_shuffle(const gs_renderer_hw* r);
/* Whether the next draw reads and writes the pages after this one's */
bool gs_hw_is_page_copy(const gs_renderer_hw* r);
/* Whether the next draw blends onto the same frame, colours unclamped */
bool gs_hw_next_draw_col_clip(const gs_renderer_hw* r);
/* Whether the draw is within one page of its frame */
bool gs_hw_is_single_page_draw(const gs_renderer_hw* r);
/* Whether the draw could be a channel shuffle: 8-bit sprites a page or a
 * strip in size */
bool gs_hw_is_possible_channel_shuffle(const gs_renderer_hw* r);
/* Whether each sprite reads one channel of the texels its pixels alias
 * (position: at the pixels themselves) */
bool gs_hw_is_channel_shuffle_identity(const gs_renderer_hw* r, bool position);
/* Two rects drawn one after the other as one: their union where one
 * holds the other or they lie side by side, else the later */
void gs_hw_joined_rect(const int a[4], const int b[4], int out[4]);
/* Whether the draw spreads its texels over more pixels than texels */
bool gs_hw_magnifies_texture(const gs_renderer_hw* r);
/* Whether the draw stays within one page of a buffer of psm */
bool gs_hw_draw_within_page(const gs_renderer_hw* r, u32 psm);
/* Whether a shuffle leaves its target's layout alone: within a page, and
 * no page copy */
bool gs_hw_shuffle_keeps_layout(const gs_renderer_hw* r);
/* Whether the draw lands within what the shuffle in progress has drawn */
bool gs_hw_channel_shuffle_covered(const gs_renderer_hw* r);

#ifdef __cplusplus
}
/* (the C++ names, the same values) */
static_assert(static_cast<int>(GSHWTextureShuffleType::Copy) == GS_HW_TS_COPY &&
	static_cast<int>(GSHWTextureShuffleType::RegionRepeat16) == GS_HW_TS_REGION_REPEAT16 &&
	static_cast<int>(GSHWTextureShuffleType::SwizzleTex32) == GS_HW_TS_SWIZZLE_TEX32 &&
	static_cast<int>(GSHWTextureShuffleType::HackShuffle) == GS_HW_TS_HACK_SHUFFLE, "the shuffle types");
static_assert(TextureShuffleChannels_WriteRed == GS_HW_TSC_WRITE_RED && TextureShuffleChannels_WriteGreen == GS_HW_TSC_WRITE_GREEN &&
	TextureShuffleChannels_WriteBlue == GS_HW_TSC_WRITE_BLUE && TextureShuffleChannels_WriteAlpha == GS_HW_TSC_WRITE_ALPHA &&
	TextureShuffleChannels_BlueToAlpha == GS_HW_TSC_BLUE_TO_ALPHA, "the shuffle channels");
static_assert(sizeof(GSHWTextureShuffleInfo) == sizeof(gs_hw_shuffle_info), "a shuffle is its C struct");
#endif

#endif
