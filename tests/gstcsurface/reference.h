/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the texture cache did to a surface and a target before
 * GSTCSurface.c, as it was in Renderers/HW/GSTextureCache.cpp and
 * Common/GSDirtyRect.h: kept as the reference the C is held to. The
 * fields are GSTextureCache::Surface's and Target's; the psm attributes
 * and block numbers come from the tables the old code read them from. */
#pragma once

#include "GS/GSVector.h"
#include "GS/Renderers/Common/GSDirtyRect.h"
#include "GS/GSPsm.h"
#include "GS/GSOffset.h"
#include "GS/GSUtil.h"

class RefDirtyList
{
	enum { INLINE_COUNT = 16 };

	GSDirtyRect* m_items;
	size_t m_count;
	size_t m_capacity;
	/* (bytes, not GSDirtyRects: nothing to construct) */
	alignas(16) unsigned char m_inline[INLINE_COUNT * sizeof(GSDirtyRect)];

	__fi GSDirtyRect* inline_items() { return reinterpret_cast<GSDirtyRect*>(m_inline); }
	__fi bool on_heap() const { return m_items != reinterpret_cast<const GSDirtyRect*>(m_inline); }
	void reserve(size_t n)
	{
		size_t capacity = m_capacity;
		GSDirtyRect* grown;
		if (n <= capacity)
			return;
		while (capacity < n)
			capacity *= 2;
		grown = static_cast<GSDirtyRect*>(malloc(capacity * sizeof(GSDirtyRect)));
		if (!grown)
			abort();
		memcpy(static_cast<void*>(grown), m_items, m_count * sizeof(GSDirtyRect));
		if (on_heap())
			free(m_items);
		m_items = grown;
		m_capacity = capacity;
	}
	__fi void reset()
	{
		m_items = inline_items();
		m_count = 0;
		m_capacity = INLINE_COUNT;
	}

public:
	RefDirtyList() { reset(); }
	~RefDirtyList()
	{
		if (on_heap())
			free(m_items);
	}
	/* (a target's clone, for a snapshot, keeps its own copy) */
	RefDirtyList(const RefDirtyList& other)
	{
		reset();
		copy(other);
	}
	RefDirtyList& operator=(const RefDirtyList& other)
	{
		if (this != &other)
			copy(other);
		return *this;
	}

	__fi size_t size() const { return m_count; }
	__fi bool empty() const { return m_count == 0; }
	__fi void clear() { m_count = 0; }
	__fi GSDirtyRect* begin() { return m_items; }
	__fi GSDirtyRect* end() { return m_items + m_count; }
	__fi const GSDirtyRect* begin() const { return m_items; }
	__fi const GSDirtyRect* end() const { return m_items + m_count; }
	__fi GSDirtyRect& operator[](size_t i) { return m_items[i]; }
	__fi const GSDirtyRect& operator[](size_t i) const { return m_items[i]; }
	__fi void push_back(const GSDirtyRect& r)
	{
		if (m_count == m_capacity)
			reserve(m_count + 1);
		m_items[m_count++] = r;
	}
	__fi void erase(size_t i)
	{
		memmove(static_cast<void*>(m_items + i), m_items + i + 1, (m_count - i - 1) * sizeof(GSDirtyRect));
		m_count--;
	}
	void copy(const RefDirtyList& other)
	{
		reserve(other.m_count);
		if (other.m_count)
			memcpy(static_cast<void*>(m_items), other.m_items, other.m_count * sizeof(GSDirtyRect));
		m_count = other.m_count;
	}
	/* This list takes the other's rectangles; the other is left empty. A
	 * heap block moves across rather than being copied, and this list's
	 * own goes to the other. */
	void take(RefDirtyList& other)
	{
		if (!other.on_heap())
		{
			copy(other);
			other.m_count = 0;
			return;
		}
		GSDirtyRect* const theirs = other.m_items;
		const size_t theirs_count = other.m_count;
		const size_t theirs_capacity = other.m_capacity;
		if (on_heap())
		{
			other.m_items = m_items;
			other.m_capacity = m_capacity;
		}
		else
			other.reset();
		other.m_count = 0;
		m_items = theirs;
		m_count = theirs_count;
		m_capacity = theirs_capacity;
	}

	GSVector4i GetTotalRect(GIFRegTEX0 TEX0, const GSVector2i& size) const
	{
		return GSVector4i(gs_dirty_total_rect(begin(), m_count, TEX0.PSM, size.x, size.y));
	}
	u32 GetDirtyChannels() const { return gs_dirty_channels(begin(), m_count); }
	GSVector4i GetDirtyRect(size_t index, GIFRegTEX0 TEX0, const GSVector4i& clamp, bool align) const
	{
		return GSVector4i(gs_dirty_rect_clamped(&(*this)[index], TEX0.PSM, clamp, align));
	}
};

struct RefTarget
{
	static constexpr u32 MAX_BP = 0x3fff;
	static constexpr bool CheckOverlap(const u32 a_bp, const u32 a_bp_end, const u32 b_bp, const u32 b_bp_end) noexcept
	{
		const bool valid = a_bp <= a_bp_end && b_bp <= b_bp_end;
		const bool overlap = a_bp <= b_bp_end && a_bp_end >= b_bp;
		return valid && overlap;
	}

	GIFRegTEX0 m_TEX0 = {};
	GSVector2i m_unscaled_size = {};
	int m_age = 0;
	u32 m_end_block = MAX_BP;
	bool m_valid_alpha_low = false;
	bool m_valid_alpha_high = false;
	bool m_valid_rgb = false;
	RefDirtyList m_dirty;
	GSVector4i m_valid = GSVector4i::zero();
	GSVector4i m_drawn_since_read{};

	bool Wraps() const { return (m_end_block < m_TEX0.TBP0); }
	u32 UnwrappedEndBlock() const { return (m_end_block + (Wraps() ? GS_MAX_BLOCKS : 0)); }

	bool Inside(u32 bp, u32 bw, u32 psm, const GSVector4i& rect);
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& rect);
	void UpdateValidChannels(u32 psm, u32 fbmsk);
	bool HasValidBitsForFormat(u32 psm, bool req_color, bool req_alpha);
	void ResizeDrawn(const GSVector4i& rect);
	void UpdateDrawn(const GSVector4i& rect, bool can_update_size);
	void ResizeValidity(const GSVector4i& rect);
	void UpdateValidity(const GSVector4i& rect, bool can_resize);
	static void AddDirtyRectTarget(RefTarget* target, GSVector4i rect, u32 psm, u32 bw, RGBAMask rgba);
};
