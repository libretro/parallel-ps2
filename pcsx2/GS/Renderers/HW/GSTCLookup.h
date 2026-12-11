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

/* A draw's target looked up: the one at its base pointer (relaid out to
 * the draw's width, rescaled, its RGB pulled from depth), a frame's
 * holding the display, or one made from a target of the other kind at
 * the base pointer (a depth buffer read as colour, or the other way).
 * C89. */

#ifndef GS_TC_LOOKUP_H
#define GS_TC_LOOKUP_H

#include "GSTCCreate.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What looking up takes from the cache and the settings */
typedef struct gs_tc_lookup_env
{
	const gs_tc_create_env* create; /* the lists, pool, park, uploads */
	gs_fast_list* heights;          /* the heights remembered */
	void (*update_target)(gs_tc_target* t); /* (no context: the copy from depth's) */
	bool native_palette_draw; /* textures of a native scale are kept */
	bool hpo_native;          /* half pixel offset at native: no clears */
	bool clip_control;        /* depth 0..1 */
} gs_tc_lookup_env;

/* The draw's: what it draws and how */
typedef struct gs_tc_lookup_args
{
	GIFRegTEX0 TEX0;
	u32 base_block; /* physical identity; never encoded through TBP0 */
	u32 vm_bytes;
	int size[2];
	float scale;
	int type;
	bool used;
	u32 fbmask;
	bool is_frame;
	bool preload;
	bool preserve_rgb;
	bool preserve_alpha;
	int draw_rect[4];
	bool is_shuffle;
	bool possible_clear;
	bool preserve_scale;
	const gs_tc_target* keep;   /* a target not to drop (the caller holds it) */
	const gs_tc_target* in_use; /* the draw's texture's target: not relaid out */
} gs_tc_lookup_args;

/* The target, or NULL: none there, or no texture for it */
gs_tc_target* gs_tc_find_target(const gs_tc_lookup_env* e, const gs_tc_lookup_args* a);

#ifdef __cplusplus
}
#endif

#endif
