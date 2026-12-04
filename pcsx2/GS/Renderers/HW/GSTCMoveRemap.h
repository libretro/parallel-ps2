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

/* Local-memory moves worked out on the targets.
 *
 * A move copies pixels of its source format to pixels of its destination
 * format, one at a time. Memory is 32-bit words, and every format's pixel
 * is a run of nibbles in one: all eight of a 32-bit pixel, the low six of
 * a 24-bit one, half a word, a byte, a nibble, or the top byte or nibbles
 * for the H formats. A 32-bit target holds a word per pixel, at the pixel
 * of its own format's layout, so a move between parts of such targets is
 * a remap: each destination element names the target pixel and nibble
 * its value comes from. Built at native resolution and applied to each
 * sample of the target on its own, a sample moves as its own memory
 * would, and what the move computes from a drawn buffer (bits of a depth
 * buffer moved into a colour one, say) keeps the resolution the buffer
 * was drawn at, agreeing sample for sample with anything else drawn from
 * that buffer, its depth test included.
 *
 * A game moves the same regions the same way every frame, so a remap is
 * kept for the move and the targets it was built for, and uploaded once.
 * C89. */

#ifndef GS_TC_MOVE_REMAP_H
#define GS_TC_MOVE_REMAP_H

#include "GSTCSurface.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gs_tc_move_remap
{
	int dst_rect[4];    /* destination target pixels it rebuilds */
	int src_rect[4];    /* source target pixels it reads */
	GS_TC_TEX* texture; /* one 32-bit entry per destination element, RGBA8 */
	u32 move[12];       /* SBP SBW SPSM sx sy DBP DBW DPSM dx dy w h */
	u32 src_tex0[3];    /* the source target's TBP0 TBW PSM */
	u32 dst_tex0[3];    /* the destination target's */
	u32 last_use;
	u8 src_type;
	u8 nibbles;         /* of a destination element */
	u8 entries;         /* destination elements per word */
	bool has_old;       /* some words keep bits the move leaves */
	bool writes_rgb;
	bool writes_alpha;
} gs_tc_move_remap;

#define GS_TC_MOVE_REMAPS_MAX 256
/* A move of up to a 640x512 frame's elements is remapped; a larger one is
 * left to local memory */
#define GS_TC_MOVE_ELEMENTS (640u * 512u)

typedef struct gs_tc_move_remaps
{
	gs_tc_move_remap items[GS_TC_MOVE_REMAPS_MAX];
	size_t count;
	u32 clock; /* a tick per move, for last_use */
} gs_tc_move_remaps;

/* The scratch building a remap takes, made once and kept. */
void gs_tc_move_scratch_init(void);
void gs_tc_move_scratch_free(void);

/* The nibbles of a pixel of psm, 0 for a format a move is not remapped in */
unsigned gs_tc_move_nibbles(u32 psm);
/* A target that holds a word per pixel, laid out from a page boundary */
bool gs_tc_move_word_target(const gs_tc_target* t);

/* The remap for move from src to dst, made and kept (the least recently
 * used dropped when full); NULL when the move is not one (an element out
 * of either target or not valid in the source, a move overwriting what it
 * has yet to read, bits kept from a destination that does not hold them,
 * too large, no texture). */
gs_tc_move_remap* gs_tc_move_remap_build(gs_tc_move_remaps* m, const u32 move[12], const gs_tc_target* src,
	const gs_tc_target* dst);
/* Every remap dropped, its texture recycled. */
void gs_tc_move_remaps_clear(gs_tc_move_remaps* m);

#ifdef __cplusplus
}
#endif

#endif
