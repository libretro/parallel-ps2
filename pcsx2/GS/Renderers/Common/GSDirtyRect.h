/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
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

#ifndef GS_DIRTY_RECT_H
#define GS_DIRTY_RECT_H

#include <stdlib.h>
#include <string.h>

#include "../../GSRegs.h"
#include "../../GSPsm.h"
#include "../../gs_vector.h"

typedef union RGBAMask
{
	u32 _u32;
	struct
	{
		u32 r : 1;
		u32 g : 1;
		u32 b : 1;
		u32 a : 1;
	} c;
} RGBAMask;

/* A rectangle of a target that local memory has newer data for, in the
 * format and width it was written with, and the channels written. The
 * rectangle is the same 16 bytes either way; C++ takes it as GSVector4i. */
typedef struct gs_dirty_rect
{
#ifdef __cplusplus
	GSVector4i r;
#else
	gs_vec4i r;
#endif
	u32 psm;
	u32 bw;
	RGBAMask rgba;
} gs_dirty_rect;

#ifdef __cplusplus
extern "C" {
#endif

/* The rectangle in tex_psm's pixels, aligned out to its blocks if asked */
gs_vec4i gs_dirty_rect_get(const gs_dirty_rect* d, u32 tex_psm, int align);
/* The block-aligned union of n of them, within w x h */
gs_vec4i gs_dirty_total_rect(const gs_dirty_rect* d, size_t n, u32 tex_psm, int w, int h);
/* The channels any of n of them wrote */
u32 gs_dirty_channels(const gs_dirty_rect* d, size_t n);
/* One, aligned out to tex_psm's blocks if asked, within clamp */
gs_vec4i gs_dirty_rect_clamped(const gs_dirty_rect* d, u32 tex_psm, gs_vec4i clamp, int align);

/* The rectangles of a target that local memory has newer data for, in
 * the order they were marked, walked and indexed by the texture cache.
 * The first GS_DIRTY_INLINE_COUNT live in the list itself (targets come
 * from a pool, so a new one marked dirty allocates nothing); past them
 * they move to the heap. items points into the list while they are
 * inline, so a list is never copied bytewise: gs_dirty_rect_list_copy. */
#define GS_DIRTY_INLINE_COUNT 16
typedef struct gs_dirty_rect_list
{
	gs_dirty_rect* items;
	size_t count;
	size_t capacity;
	gs_dirty_rect inl[GS_DIRTY_INLINE_COUNT];
} gs_dirty_rect_list;

void gs_dirty_rect_list_init(gs_dirty_rect_list* l);
void gs_dirty_rect_list_free(gs_dirty_rect_list* l);
/* Room for n; out of memory aborts */
void gs_dirty_rect_list_reserve(gs_dirty_rect_list* l, size_t n);
void gs_dirty_rect_list_push(gs_dirty_rect_list* l, const gs_dirty_rect* r);
void gs_dirty_rect_list_erase(gs_dirty_rect_list* l, size_t i);
/* l holds what other does */
void gs_dirty_rect_list_copy(gs_dirty_rect_list* l, const gs_dirty_rect_list* other);
/* l takes other's rectangles and other is left empty: a heap block
 * moves across rather than being copied, and l's own goes to other */
void gs_dirty_rect_list_take(gs_dirty_rect_list* l, gs_dirty_rect_list* other);

#ifdef __cplusplus
}

#include "GSArray.h"

struct GSDirtyRect : gs_dirty_rect
{
	GSDirtyRect()
	{
		r = GSVector4i(gs_v4i_zero());
		psm = PSMCT32;
		bw = 1;
		rgba._u32 = 0;
	}
	GSDirtyRect(const GSVector4i& r_, u32 psm_, u32 bw_, RGBAMask rgba_)
	{
		r = r_;
		psm = psm_;
		bw = bw_;
		rgba = rgba_;
	}
	GSVector4i GetDirtyRect(GIFRegTEX0 TEX0, bool align) const
	{
		return GSVector4i(gs_dirty_rect_get(this, TEX0.PSM, align));
	}
};

/* gs_dirty_rect_list, walked and indexed as GSDirtyRects */
class GSDirtyRectList : public gs_dirty_rect_list
{
public:
	GSDirtyRectList() { gs_dirty_rect_list_init(this); }
	~GSDirtyRectList() { gs_dirty_rect_list_free(this); }
	/* (a target's clone, for a snapshot, keeps its own copy) */
	GSDirtyRectList(const GSDirtyRectList& other)
	{
		gs_dirty_rect_list_init(this);
		gs_dirty_rect_list_copy(this, &other);
	}
	GSDirtyRectList& operator=(const GSDirtyRectList& other)
	{
		if (this != &other)
			gs_dirty_rect_list_copy(this, &other);
		return *this;
	}

	__fi size_t size() const { return count; }
	__fi bool empty() const { return count == 0; }
	__fi void clear() { count = 0; }
	__fi GSDirtyRect* begin() { return static_cast<GSDirtyRect*>(items); }
	__fi GSDirtyRect* end() { return begin() + count; }
	__fi const GSDirtyRect* begin() const { return static_cast<const GSDirtyRect*>(items); }
	__fi const GSDirtyRect* end() const { return begin() + count; }
	__fi GSDirtyRect& operator[](size_t i) { return begin()[i]; }
	__fi const GSDirtyRect& operator[](size_t i) const { return begin()[i]; }
	__fi void push_back(const GSDirtyRect& r) { gs_dirty_rect_list_push(this, &r); }
	__fi void erase(size_t i) { gs_dirty_rect_list_erase(this, i); }
	void copy(const GSDirtyRectList& other) { gs_dirty_rect_list_copy(this, &other); }
	void take(GSDirtyRectList& other) { gs_dirty_rect_list_take(this, &other); }

	GSVector4i GetTotalRect(GIFRegTEX0 TEX0, const GSVector2i& size) const
	{
		return GSVector4i(gs_dirty_total_rect(items, count, TEX0.PSM, size.x, size.y));
	}
	u32 GetDirtyChannels() const { return gs_dirty_channels(items, count); }
	GSVector4i GetDirtyRect(size_t index, GIFRegTEX0 TEX0, const GSVector4i& clamp, bool align) const
	{
		return GSVector4i(gs_dirty_rect_clamped(&(*this)[index], TEX0.PSM, clamp, align));
	}
};

#endif

#endif
