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
#include "../../GSAlphaRange.h"
#include "../../GSOffset.h"
#include "../../GSLocalMemoryMaps.h"
#include "../../GSLocalMemory.h"

#ifdef __cplusplus
class GSTexture;
class GSTCTarget;
struct GSTCSourceRegion;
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

/* --- a source's region ----------------------------------------------------
 * The part of a texture a source holds when the clamp narrows it: x as
 * [min, max) in the low 32 bits and y in the high, s16 each; 0 when that
 * axis is the whole texture. */
typedef struct gs_tc_region
{
	u64 bits;
} gs_tc_region;

static INLINE bool gs_tc_region_has_x(gs_tc_region r) { return (u32)r.bits != 0; }
static INLINE bool gs_tc_region_has_y(gs_tc_region r) { return (u32)(r.bits >> 32) != 0; }
static INLINE int gs_tc_region_min_x(gs_tc_region r) { return (s16)(u16)r.bits; }
static INLINE int gs_tc_region_max_x(gs_tc_region r) { return (s16)(u16)(r.bits >> 16); }
static INLINE int gs_tc_region_min_y(gs_tc_region r) { return (s16)(u16)(r.bits >> 32); }
static INLINE int gs_tc_region_max_y(gs_tc_region r) { return (s16)(u16)(r.bits >> 48); }
/* (max is shifted as an int, as it always was: a max of 0x8000 or more
 * sign-extends into y) */
static INLINE void gs_tc_region_set_x(gs_tc_region* r, int min, int max)
{
	r->bits |= (u64)(u16)min | (u64)(s64)(s32)((u32)(u16)max << 16);
}
static INLINE void gs_tc_region_set_y(gs_tc_region* r, int min, int max)
{
	r->bits |= ((u64)(u16)min << 32) | ((u64)(u16)max << 48);
}

/* Whether the region reaches past tw (th), so TW/TH were "fixed" */
static INLINE bool gs_tc_region_fixed_w(gs_tc_region r, int tw) { return gs_tc_region_max_x(r) > tw; }
static INLINE bool gs_tc_region_fixed_h(gs_tc_region r, int th) { return gs_tc_region_max_y(r) > th; }
static INLINE bool gs_tc_region_fixed(gs_tc_region r, int tw, int th)
{
	return gs_tc_region_fixed_w(r, tw) || gs_tc_region_fixed_h(r, th);
}
/* Its size, its rect from the texture's base, and the offset a fixed
 * one moves coordinates by, for a tw x th texture */
void gs_tc_region_size(gs_tc_region r, int tw, int th, int out[2]);
void gs_tc_region_rect(gs_tc_region r, int tw, int th, int out[4]);
void gs_tc_region_offset(gs_tc_region r, int tw, int th, int out[4]);
/* The region of mip level; TEX0's base moved to the region's corner */
gs_tc_region gs_tc_region_for_mip(gs_tc_region r, u32 level);
void gs_tc_region_adjust_tex0(gs_tc_region r, GIFRegTEX0* TEX0);
/* The region the clamp makes of TEX0 */
gs_tc_region gs_tc_region_create(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP);

#ifdef __cplusplus
/* ... as C++ has it */
struct GSTCSourceRegion : gs_tc_region
{
	bool HasX() const { return gs_tc_region_has_x(*this); }
	bool HasY() const { return gs_tc_region_has_y(*this); }
	bool HasEither() const { return (bits != 0); }

	void SetX(s32 min, s32 max) { gs_tc_region_set_x(this, min, max); }
	void SetY(s32 min, s32 max) { gs_tc_region_set_y(this, min, max); }

	s32 GetMinX() const { return gs_tc_region_min_x(*this); }
	s32 GetMaxX() const { return gs_tc_region_max_x(*this); }
	s32 GetMinY() const { return gs_tc_region_min_y(*this); }
	s32 GetMaxY() const { return gs_tc_region_max_y(*this); }

	s32 GetWidth() const { return (GetMaxX() - GetMinX()); }
	s32 GetHeight() const { return (GetMaxY() - GetMinY()); }

	/// Returns true if the area of the region exceeds the TW/TH size (i.e. "fixed tex0").
	bool IsFixedTEX0(GIFRegTEX0 TEX0) const { return IsFixedTEX0(1 << TEX0.TW, 1 << TEX0.TH); }
	bool IsFixedTEX0(int tw, int th) const { return gs_tc_region_fixed(*this, tw, th); }
	bool IsFixedTEX0W(int tw) const { return gs_tc_region_fixed_w(*this, tw); }
	bool IsFixedTEX0H(int th) const { return gs_tc_region_fixed_h(*this, th); }

	/// Returns the size that the region occupies.
	GSVector2i GetSize(int tw, int th) const
	{
		int sz[2];
		gs_tc_region_size(*this, tw, th, sz);
		return GSVector2i(sz[0], sz[1]);
	}

	/// Returns the rectangle relative to the texture base pointer that the region occupies.
	GSVector4i GetRect(int tw, int th) const
	{
		GSVector4i r;
		gs_tc_region_rect(*this, tw, th, r.v);
		return r;
	}

	/// When TW/TH is less than the extents covered by the region ("fixed tex0"), returns the offset
	/// which should be applied to any coordinates to relocate them to the actual region.
	GSVector4i GetOffset(int tw, int th) const
	{
		GSVector4i r;
		gs_tc_region_offset(*this, tw, th, r.v);
		return r;
	}

	/// Reduces the range of texels relative to the specified mipmap level.
	GSTCSourceRegion AdjustForMipmap(u32 level) const
	{
		GSTCSourceRegion r;
		r.bits = gs_tc_region_for_mip(*this, level).bits;
		return r;
	}

	/// Adjusts the texture base pointer and block width relative to the region.
	void AdjustTEX0(GIFRegTEX0* TEX0) const { gs_tc_region_adjust_tex0(*this, TEX0); }

	/// Creates a new source region based on the CLAMP register.
	static GSTCSourceRegion Create(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP)
	{
		GSTCSourceRegion r;
		r.bits = gs_tc_region_create(TEX0, CLAMP).bits;
		return r;
	}
};
#endif

/* A texture the hash cache holds */
typedef struct gs_tc_hash_entry
{
	GS_TC_TEX* texture;
	u32 refcount;
	u16 age;
	GSAlphaMinMax alpha_minmax;
	bool valid_alpha_minmax;
} gs_tc_hash_entry;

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
	bool m_shared_texture; \
	u8 m_block_shift; /* 14 or 15, using existing prefix padding */ \
	u32 m_base_block; /* physical base, independent of TEX0 field width */

typedef struct gs_tc_surface
{
	GS_TC_SURFACE_FIELDS
} gs_tc_surface;

static INLINE u32 gs_tc_surface_block_count(const gs_tc_surface* s)
{
	return s->m_block_shift == 15 ? 2u * GS_MAX_BLOCKS : GS_MAX_BLOCKS;
}

static INLINE bool gs_tc_surface_address_valid(const GIFRegTEX0* reg, u32 bp, u32 bytes)
{
	return reg && (bytes == VM_SIZE || bytes == 2u * VM_SIZE) && bp < (bytes >> 8) &&
		(bp & (GS_MAX_BLOCKS - 1u)) == reg->TBP0;
}

/* A raw TEX0 remains a hardware register. Its physical address is
 * published separately, only after the backing and low bits agree. */
static INLINE bool gs_tc_surface_set_backing(gs_tc_surface* s, u32 bp, u32 bytes)
{
	if (!s || !gs_tc_surface_address_valid(&s->m_TEX0, bp, bytes))
		return false;
	s->m_base_block = bp;
	s->m_block_shift = bytes == 2u * VM_SIZE ? 15 : 14;
	return true;
}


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

/* A CLUT a source reads, made once per CLUT and shared by reference. The
 * entries are first and the palette 64-byte aligned: two are compared
 * as aligned vectors. */
#define GS_TC_PALETTE_ALIVE 0x4c415021u /* 'PAL!' */
typedef struct PCSX2_ALIGN(64) gs_tc_palette
{
	/* sixteen or two hundred and fifty-six, in the object */
	u32 m_clut[256];
	GS_TC_TEX* m_tex_palette;
	u32 m_alive;
	/* the sources using it; the map drops the ones nobody uses */
	u32 m_refs;
	u16 m_pal;
	GSAlphaMinMax m_alpha_minmax;
} gs_tc_palette;

/* A texture as a draw samples it: a surface, then its own */
#define GS_TC_SOURCE_ALIVE 0x5253434eu /* 'SRCN' */
typedef struct gs_tc_source
{
	GS_TC_SURFACE_FIELDS
	/* GS_TC_SOURCE_ALIVE while it is one: set on construction, cleared on
	 * destruction, checked before the destructor touches the heap */
	u32 m_alive;
	/* the rectangles written and not yet flushed */
	struct
	{
		PCSX2_LANG_TYPE(GSVector4i, gs_vec4i) rect[3];
		u32 count;
	} m_write;
	gs_tc_hash_entry* m_from_hash_cache;
	/* a reference, taken and given back with the source */
	gs_tc_palette* m_palette_obj;
	/* one bit per block, 32 blocks to a page; cleared first when
	 * m_valid_init is set */
	u32 m_valid[GS_MAX_PAGES];
	bool m_valid_init;
	GS_TC_TEX* m_palette;
	PCSX2_LANG_TYPE(GSVector4i, gs_vec4i) m_valid_rect;
	PCSX2_LANG_TYPE(GSVector2i, gs_point) m_lod;
	PCSX2_LANG_TYPE(GSTCSourceRegion, gs_tc_region) m_region;
	u8 m_valid_hashes;
	u8 m_complete_layers;
	bool m_target;
	bool m_target_direct;
	/* an indexed view of a target, converted at the target's scale */
	bool m_scaled_indexed;
	bool m_repeating;
	bool m_valid_alpha_minmax;
	GSAlphaMinMax m_alpha_minmax;
	GSPage2TileMap* m_p2t;
	/* The target it was made from: valid when it was made, so it reaches
	 * the unconverted data for the draw that made it; no guarantee after. */
	PCSX2_LANG_TYPE(GSTCTarget*, gs_tc_target*) m_from_target;
	u32 m_from_target_base_block;
	GIFRegTEX0 m_from_target_TEX0; /* that target's TEX0, else the texture's */
	GIFRegTEX0 m_layer_TEX0[7];    /* what each level was loaded as */
	u64 m_layer_hash[7];
	/* its place in the source map's page lists, a page each; not cleared */
	u16 m_erase_it[GS_MAX_PAGES];
	gs_page_looper m_pages;
	/* its place in the source map's surfaces */
	u32 m_surface_index;
} gs_tc_source;

/* Whether its format has a palette */
bool gs_tc_source_is_palette_format(const gs_tc_source* s);

/* A palette's key, its entries and their count (16 or 256): the hash
 * the palette maps file it under, and whether two are the same CLUT */
u64 gs_tc_palette_key_hash(const u32* clut, u16 pal);
bool gs_tc_palette_key_equal(const u32* a_clut, u16 a_pal, const u32* b_clut, u16 b_pal);
/* Whether the source's palette is that CLUT (none is none) */
bool gs_tc_source_clut_match(const gs_tc_source* s, const u32* clut, u16 pal);
/* Whether a TW x TH texture (as registers have them) is small enough to
 * preload at that texture preloading level (GSTexturePreloadingLevel):
 * long font maps such as 128x1024 (FFX) are, 1024x512 (Xenosaga) not */
bool gs_tc_can_preload_size(u32 tw, u32 th, int preloading);
/* What the source covers: whether it repeats (and then the page map of a
 * repeating texture it reads, out of mem's), and its pages, from its
 * target's base when it is a region of a target */
void gs_tc_source_set_pages(gs_tc_source* s, gs_local_memory* mem, int preloading);

/* Whether the surface wraps past the end of local memory, and its end
 * block not wrapped at 0x3fff, for overlap tests */
static INLINE bool gs_tc_surface_wraps(const gs_tc_surface* s) { return s->m_end_block < s->m_base_block; }
static INLINE u32 gs_tc_surface_unwrapped_end(const gs_tc_surface* s)
{
	return s->m_end_block + (gs_tc_surface_wraps(s) ? gs_tc_surface_block_count(s) : 0);
}

/* Only the expanded backing uses circular range matching. Preserve the
 * legacy four-MiB nonwrapped comparison, including its conservative misses. */
static INLINE bool gs_tc_surface_range_overlaps(const gs_tc_surface* s, u32 bp, u32 end)
{
	const u32 count = gs_tc_surface_block_count(s);
	u64 a_size, b_size;
	u32 a, b;
	if (s->m_block_shift != 15)
		return gs_tc_check_overlap(s->m_base_block, s->m_end_block, bp, end);
	a = s->m_base_block;
	a_size = s->m_end_block >= a ? (u64)s->m_end_block - a + 1u : (u64)count - a + s->m_end_block + 1u;
	b = bp & (count - 1u);
	b_size = end >= bp ? (u64)end - bp + 1u : (u64)count - b + (end & (count - 1u)) + 1u;
	return a_size >= count || b_size >= count ||
		((b - a) & (count - 1u)) < a_size || ((a - b) & (count - 1u)) < b_size;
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
/* The texture cache's: t's dirty rects applied to its texture, the list
 * emptied (left as it is when the texture cannot be updated) */
void gs_tc_target_apply_dirty(gs_tc_target* t);

#ifdef __cplusplus
}
#endif

#endif
