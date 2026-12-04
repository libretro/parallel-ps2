/* SPDX-License-Identifier: LGPL-3.0+ */
/* The texture cache's page translation and surface offset before
 * GSTCTranslate.c, as GSTextureCache.cpp had them (reference.cpp), with
 * what they read: the psm table, as GSLocalMemory::m_psm (RefLM here). */
#pragma once

#include <vector>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSOffset.h"
#include "GS/Renderers/HW/GSSurfaceSearch.h"
#include "GS/GSRegs.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/Common/GSDirtyRect.h"

struct RefLM
{
	struct psm_t
	{
		GSVector2i pgs, bs;
		u32 bpp;
		u32 depth;
		gs_swizzle_info info;
	};
	static psm_t m_psm[64];
};

struct RefDirty
{
	GSVector4i r;
	u32 psm, bw;
};

struct RefTarget
{
	GIFRegTEX0 m_TEX0;
	u32 m_end_block;
	GSVector4i m_valid;
	std::vector<RefDirty> m_dirty;
	u32 UnwrappedEndBlock() const { return m_end_block + (m_end_block < m_TEX0.TBP0 ? GS_MAX_BLOCKS : 0); }
};

/* What DirtyRectByPage marked dirty, in order */
struct RefAdded
{
	GSVector4i r;
	u32 psm, bw, rgba;
};
extern std::vector<RefAdded> g_ref_added;

struct RefTC
{
	struct SurfaceOffsetKeyElem
	{
		u32 psm;
		u32 bp;
		u32 bw;
		GSVector4i rect;
	};
	struct SurfaceOffsetKey
	{
		SurfaceOffsetKeyElem elems[2];
	};
	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;
	};
	static constexpr bool CheckOverlap(u32 a_bp, u32 a_bp_end, u32 b_bp, u32 b_bp_end)
	{
		return a_bp <= a_bp_end && b_bp <= b_bp_end && a_bp <= b_bp_end && a_bp_end >= b_bp;
	}
	static bool CanTranslate(u32 bp, u32 bw, u32 spsm, GSVector4i r, u32 dbp, u32 dpsm, u32 dbw);
	static GSVector4i TranslateAlignedRectByPage(u32 tbp, u32 tebp, u32 tbw, u32 tpsm, u32 sbp, u32 spsm, u32 sbw, GSVector4i src_r, bool is_invalidation);
	static SurfaceOffset ComputeSurfaceOffset(const SurfaceOffsetKey& sok);
	static SurfaceOffset ComputeSurfaceOffset(u32 bp, u32 bw, u32 psm, const GSVector4i& r, const RefTarget* t);
	static void AddDirtyRectTarget(RefTarget* t, GSVector4i rect, u32 psm, u32 bw, RGBAMask rgba)
	{
		(void)t;
		if (!rect.rempty())
			g_ref_added.push_back({rect, psm, bw, rgba._u32});
	}
	static void DirtyRectByPage(u32 sbp, u32 spsm, u32 sbw, RefTarget* t, GSVector4i src_r);
};
