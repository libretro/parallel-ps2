/* SPDX-License-Identifier: LGPL-3.0+ */
/* The old texture cache's source region, palette keys and source pages
 * (reference_source.cpp) */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSRegs.h"
#include "GS/GSPsm.h"
#include "GS/GSOffset.h"
#include "GS/GSLocalMemoryMaps.h"
#include "GS/GSOptionEnums.h"
#include "common/MathUtils.h"
#include <encodings/xxh3.h>

namespace RefTC
{
/* GSOffset as the old code used it: the same C underneath */
struct RefOffset
{
	gs_offset o;
	RefOffset(u32 bp, u32 bw, u32 psm) : o(gs_offset_make(&gs_psm[psm].info, bp, bw, psm)) {}
	u32 bn(int x, int y) const { return gs_offset_bn(&o, x, y); }
	gs_page_looper pageLooperForRect(const GSVector4i& r) const
	{
		gs_page_looper l;
		gs_offset_page_looper(&l, &o, r.left, r.top, r.right, r.bottom);
		return l;
	}
};

/* What the old SetPages read of the renderer's local memory */
struct RefMem
{
	gs_p2t_cache* p2t;
	GSPage2TileMap* GetPage2TileMap(const GIFRegTEX0& TEX0) { return gs_page2tile_map_get(p2t, &TEX0); }
	RefOffset GetOffset(u32 bp, u32 bw, u32 psm) const { return RefOffset(bp, bw, psm); }
};
extern RefMem g_ref_mem;
extern int g_preloading; /* GSConfig.TexturePreloading */

struct SourceRegion
{
	u64 bits;

	bool HasX() const { return static_cast<u32>(bits) != 0; }
	bool HasY() const { return static_cast<u32>(bits >> 32) != 0; }
	bool HasEither() const { return (bits != 0); }

	void SetX(s32 min, s32 max) { bits |= (static_cast<u64>(static_cast<u16>(min)) | (static_cast<u64>(static_cast<u16>(max) << 16))); }
	void SetY(s32 min, s32 max) { bits |= ((static_cast<u64>(static_cast<u16>(min)) << 32) | (static_cast<u64>(static_cast<u16>(max)) << 48)); }

	s32 GetMinX() const { return static_cast<s16>(bits); }
	s32 GetMaxX() const { return static_cast<s16>((bits >> 16) & 0xFFFFu); }
	s32 GetMinY() const { return static_cast<s16>((bits >> 32) & 0xFFFFu); }
	s32 GetMaxY() const { return static_cast<s16>(bits >> 48); }

	s32 GetWidth() const { return (GetMaxX() - GetMinX()); }
	s32 GetHeight() const { return (GetMaxY() - GetMinY()); }

	/// Returns true if the area of the region exceeds the TW/TH size (i.e. "fixed tex0").
	bool IsFixedTEX0(GIFRegTEX0 TEX0) const;
	bool IsFixedTEX0(int tw, int th) const;
	bool IsFixedTEX0W(int tw) const;
	bool IsFixedTEX0H(int th) const;

	/// Returns the size that the region occupies.
	GSVector2i GetSize(int tw, int th) const;

	/// Returns the rectangle relative to the texture base pointer that the region occupies.
	GSVector4i GetRect(int tw, int th) const;

	/// When TW/TH is less than the extents covered by the region ("fixed tex0"), returns the offset
	/// which should be applied to any coordinates to relocate them to the actual region.
	GSVector4i GetOffset(int tw, int th) const;

	/// Reduces the range of texels relative to the specified mipmap level.
	SourceRegion AdjustForMipmap(u32 level) const;

	/// Adjusts the texture base pointer and block width relative to the region.
	void AdjustTEX0(GIFRegTEX0* TEX0) const;

	/// Creates a new source region based on the CLAMP register.
	static SourceRegion Create(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP);
};

struct PaletteKey
{
	const u32* clut;
	u16 pal;
};
struct PaletteKeyHash
{
	u64 operator()(const PaletteKey& key) const;
};
struct PaletteKeyEqual
{
	bool operator()(const PaletteKey& lhs, const PaletteKey& rhs) const;
};
struct Palette
{
	alignas(64) u32 m_clut[256];
	u16 m_pal;
	PaletteKey GetPaletteKey() { return {m_clut, m_pal}; }
};

static bool CanPreloadTextureSize(u32 tw, u32 th)
{
	static constexpr u32 MAXIMUM_SIZE_IN_ONE_DIRECTION = 10; // 1024
	static constexpr u32 MAXIMUM_SIZE_IN_OTHER_DIRECTION = 8; // 256
	static constexpr u32 MAXIMUM_SIZE_IN_BOTH_DIRECTIONS = 9; // 512

	if (g_preloading < GS_PRELOAD_PARTIAL)
		return false;

	// We use an area-based approach here. We want to hash long font maps,
	// like 128x1024 (used in FFX), but skip 1024x512 textures (e.g. Xenosaga).
	const u32 max_dimension = (tw > th) ? tw : th;
	const u32 min_dimension = (tw > th) ? th : tw;
	if (max_dimension <= MAXIMUM_SIZE_IN_BOTH_DIRECTIONS)
		return true;

	return (max_dimension <= MAXIMUM_SIZE_IN_ONE_DIRECTION &&
			min_dimension <= MAXIMUM_SIZE_IN_OTHER_DIRECTION);
}

struct Source
{
	GIFRegTEX0 m_TEX0 = {};
	GIFRegTEX0 m_from_target_TEX0 = {};
	void* m_from_hash_cache = nullptr;
	bool m_repeating = false;
	bool m_target = false;
	SourceRegion m_region = {};
	GSPage2TileMap* m_p2t = nullptr;
	gs_page_looper m_pages = {};
	Palette* m_palette_obj = nullptr;

	bool CanPreload() const { return CanPreloadTextureSize(m_TEX0.TW, m_TEX0.TH); }
	void SetPages();
	bool ClutMatch(const PaletteKey& palette_key);
};
}
