/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the move remaps (reference.cpp) read and build: targets, the
 * device's textures and the scratch, as the test gives them. */
#pragma once

#include <cmath>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSOffset.h"
#include "GS/GSRegs.h"
#include "GS/Renderers/Common/GSArray.h"

struct RefTex
{
	int w, h;
	u64 sum;
	int recycled;
};
RefTex* ref_create(int w, int h);
void ref_update(RefTex* t, int w, int h, const void* data, int pitch);
void ref_recycle(RefTex* t);
void* ref_scratch(int which, size_t bytes);
extern u64* g_ref_marks;

struct RefTarget
{
	GIFRegTEX0 m_TEX0;
	GSVector4i m_valid;
	GSVector2i m_unscaled_size;
	void* m_texture;
	float m_scale;
	int m_type;
};

struct MoveRecord
{
	u16 dx, dy, sx, sy;
	u8 slot, sn;
};

namespace RefMove
{
	struct MoveElementLayout
	{
		u8 nibbles;
		u8 addr_shift;
		s8 fixed;
	};
	bool GetMoveElementLayout(u32 psm, MoveElementLayout& l);
	bool IsWordTarget(const RefTarget* t);
}

struct RefMoves
{
	struct MoveRemap
	{
		GSVector4i dst_rect;         // destination target pixels it rebuilds
		GSVector4i src_rect;         // source target pixels it reads
		RefTex* texture;          // one 32-bit entry per destination element, RGBA8
		u32 move[12];                // SBP SBW SPSM sx sy DBP DBW DPSM dx dy w h
		u32 src_tex0[3];             // the source target's TBP0 TBW PSM
		u32 dst_tex0[3];             // the destination target's
		u32 last_use;
		u8 src_type;
		u8 nibbles;                  // of a destination element
		u8 entries;                  // destination elements per word
		bool has_old;                // some words keep bits the move leaves
		bool writes_rgb;
		bool writes_alpha;
	};
	static constexpr size_t MAX_MOVE_REMAPS = 256;
	gs_array_t m_move_remaps;
	u32 m_move_remap_clock = 0;
	void ClearMoveRemaps();
	MoveRemap* BuildMoveRemap(const u32 move[12], RefTarget* src, RefTarget* dst);
};
