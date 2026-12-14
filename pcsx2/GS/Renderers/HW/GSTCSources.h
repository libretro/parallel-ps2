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

/* The texture cache's sources as objects - made in a pool slot, destroyed
 * with their texture and palette - found in the source map, and looked
 * up for a draw: a depth buffer's, one sharing a target's texture, and a
 * texture's, in the map or from a target holding it. C89. */

#ifndef GS_TC_SOURCES_H
#define GS_TC_SOURCES_H

#include "GSTCSourceMap.h"
#include "GSTCPaletteMap.h"
#include "GSTCHashCache.h"
#include "GSTCDrop.h"
#include "GSTCReadback.h"
#include "../Common/GSArray.h"
#include "../Common/GSFlatMap.h"
#include "../Common/GSFastList.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The sources' pool, of size-byte slots, made once */
void gs_tc_source_pool_init(size_t size, unsigned count);
/* A source for TEX0, TEXA in a slot of the pool, or NULL with none left */
gs_tc_source* gs_tc_source_new(const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA);
/* s destroyed and its slot given back: its texture recycled and out of
 * memory's count (unless shared), its palette and tile map given back.
 * One not a live source frees nothing. */
void gs_tc_source_delete(gs_tc_source* s, u64* memory);

/* The source in l for TEX0 (its base, width, format and size), front of
 * l when found: one from a target, else one converted the same way (the
 * CLUT, a GPU CLUT, TEXA for 16/24-bit formats), of the same region when
 * either has one (fixed, a TEX0 its region reaches past) and lod */
gs_tc_source* gs_tc_find_source(gs_fast_list* l, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA, const u32* clut,
	const void* gpu_clut, const int lod[2], gs_tc_region region, bool fixed);
/* A private upload descriptor can carry physical identity separately from
 * TEX0's fourteen hardware address bits. Legacy callers keep their lookup. */
gs_tc_source* gs_tc_find_source_at(gs_fast_list* l, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA, const u32* clut,
	const void* gpu_clut, const int lod[2], gs_tc_region region, bool fixed, u32 base_block);


struct gs_tc_source_args;

/* What looking up sources takes from the cache and the draw */
typedef struct gs_tc_sources_env
{
	gs_tc_source_map* src;
	gs_tc_source_destroy_fn src_destroy;
	const gs_tc_drop_env* drop_env; /* a target dropped */
	gs_fast_list* lists[2];   /* render targets, depth stencils */
	gs_tc_palette_map* palettes;
	const u32* clut;          /* the CLUT */
	void* gpu_clut;           /* the GPU's CLUT texture, or NULL */
	const gs_tc_hash_read* rd;
	gs_tc_source** temporary; /* the draw's source kept out of the map */
	u64* source_memory;
	u64* target_memory;
	gs_fast_list* heights;    /* the heights remembered */
	void (*update_target)(gs_tc_target* t);
	gs_flat_map_t* offsets;   /* surface offsets found */
	gs_tc_hash_cache* hash;
	gs_tc_park* park;         /* targets parked: what they drew is read first */
	gs_tc_drop* drop;
	gs_tc_readback* rb;
	gs_array_t* transfers;    /* the draws' gs_upload_queue, the newest last */
	bool no_depth;            /* depth emulation off */
	int tex_in_rt;            /* GSTextureInRtMode */
	bool cpu_fb_conversion;   /* 4 and 8-bit reads of targets on the CPU */
	bool indexed4;            /* the device converts a 4-bit view of a target */
	bool gpu_palette;         /* palettes converted on the GPU */
	bool preload_frame;       /* pages no target holds loaded from local memory */
	/* Whether a TBP is the draw's frame or depth buffer */
	bool (*frame_or_z)(void* ctx, u32 tbp);
	/* The draw's frame's base block, its depth buffer's and its frame
	 * mask, and the draw moved by pages and pixels */
	u32 (*frame_block)(void* ctx);
	u32 (*zbuf_block)(void* ctx);
	u32 (*frame_fbmsk)(void* ctx);
	void (*offset_draw)(void* ctx, s32 fbp_offset, s32 zbp_offset, s32 x, s32 y);
	/* Whether a TBP is the draw's frame and the texture and frame share
	 * channels; whether the draw shuffles the channels of t (the
	 * renderer's to remember) */
	bool (*frame_shares_texture)(void* ctx, u32 tbp);
	bool (*channel_shuffle)(void* ctx, gs_tc_target* t);
	/* The draw, for the hash cache */
	void (*draw_query)(void* ctx, struct gs_draw_query* q);
	void* ctx;
} gs_tc_sources_env;

/* The draw's texture */
typedef struct gs_tc_source_args
{
	GIFRegTEX0 TEX0;
	/* Zero retains the hardware address; otherwise physical block plus one. */
	u32 physical_base_plus_one;
	GIFRegTEXA TEXA;
	GIFRegCLAMP CLAMP;
	int r[4];
	bool linear;
	const int* lod;        /* the mip levels' range, or NULL */
	bool possible_shuffle;
	u32 frame_fbp;         /* the draw's frame, or 0xFFFFFFFF */
	bool req_color;        /* the texture's colour is read */
	bool req_alpha;        /* ... its alpha */
} gs_tc_source_args;

static INLINE u32 gs_tc_source_args_base(const gs_tc_source_args* a)
{
	return a->physical_base_plus_one ? a->physical_base_plus_one - 1u : a->TEX0.TBP0;
}


/* A depth buffer's source (is_depth: read as depth) for a draw: the one
 * in the map, else one sharing the texture of the depth target there or
 * holding it, a colour target holding its alpha, or (as depth) a colour
 * target there; NULL when none. *as_colour: none, look the texture up as
 * colour (from local memory). palette: its palette attached. */
gs_tc_source* gs_tc_lookup_depth_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_depth,
	bool palette, bool* as_colour);

/* A source made for a draw's texture: from dst at an offset, its right
 * half or its pages gathered (sampled in place, copied or converted to
 * indices), else from local memory (the hash cache's, or a texture to
 * load); in the map unless kept for the draw. NULL when none can be. */
gs_tc_source* gs_tc_create_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, gs_tc_target* dst, bool half_right,
	int x_offset, int y_offset, int page_gather, gs_tc_region region, void* gpu_clut);

/* A source of the targets the texture spans, merged at scale, its pages
 * no target holds from local memory when preloading; NULL with none */
gs_tc_source* gs_tc_create_merged_source(const gs_tc_sources_env* e, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, gs_tc_region region,
	float scale);
gs_tc_source* gs_tc_create_merged_source_at(const gs_tc_sources_env* e, GIFRegTEX0 TEX0, GIFRegTEXA TEXA,
	gs_tc_region region, float scale, u32 base_block);

/* The merge's scratch, made with the cache */
void gs_tc_merged_init(void);
void gs_tc_merged_free(void);

/* A draw's texture's source (is_color: a colour texture, a depth buffer
 * holding it looked at too), brought up to date: the one in the map, one
 * made from a render target holding it - at an offset, a half, its pages
 * gathered or the targets merged - or from a depth buffer, else one made
 * from local memory. NULL when the texture is too big or none can be made. */
gs_tc_source* gs_tc_lookup_source(const gs_tc_sources_env* e, const gs_tc_source_args* a, bool is_color);

struct gs_tc;
/* The cache's own (GSTCSourceFind.c): a draw's texture arguments made, RR5's
 * texture base at its physical block; the source looked up for them, and
 * a depth buffer's (palette: its palette attached), looked up as colour
 * when none is held as depth */
void gs_tc_source_args_make(gs_tc_source_args* a, GIFRegTEX0 TEX0, GIFRegTEXA TEXA, GIFRegCLAMP CLAMP, const int r[4],
	const int* lod, bool possible_shuffle, bool linear, u32 frame_fbp, bool req_color, bool req_alpha);
gs_tc_source* gs_tc_draw_source(struct gs_tc* tc, const gs_tc_source_args* a, bool is_color);
gs_tc_source* gs_tc_draw_depth_source(struct gs_tc* tc, const gs_tc_source_args* a, bool is_depth, bool palette);

#ifdef __cplusplus
}
#endif

#endif
