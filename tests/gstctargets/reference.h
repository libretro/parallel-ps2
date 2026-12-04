/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the target queries (reference.cpp) read: targets as the cache's C
 * part lays them out, seen from C++, in the cache's FastLists. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "common/MathUtils.h"

struct RefLM
{
	struct psm_t
	{
		GSVector2i pgs, bs;
	};
	static psm_t m_psm[64];
};

struct RefTarget : gs_tc_target
{
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(static_cast<const gs_tc_target*>(this))); }
	bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& r) const
	{
		return gs_tc_surface_overlaps(reinterpret_cast<const gs_tc_surface*>(static_cast<const gs_tc_target*>(this)), bp, bw, psm, r.v);
	}
};

extern RefTarget* g_ref_dropped;

extern bool g_ref_clip_control;
enum class ShaderConvert { FLOAT32_TO_RGBA8, FLOAT16_TO_RGB5A1 };

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	struct TargetHeightElem
	{
		union
		{
			u32 bits;
			struct
			{
				u32 bp : 14;
				u32 fbw : 6;
				u32 psm : 6;
				u32 pad : 6;
			};
		};
		s32 width;
		s32 height;
		u32 age;
	};
	FastList<TargetHeightElem> m_target_heights;
	GSVector2i GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand = true);
	bool HasTargetInHeightCache(u32 bp, u32 fbw, u32 psm, u32 max_age = 0xFFFFFFFFu, bool move_front = true);
	void AgeHeights();
	static u32 ConvertDepthToColor(float d, ShaderConvert convert);
	struct DropBatch
	{
		int page_draw[4][GS_MAX_PAGES];
	};
	FastList<RefTarget*> m_dst[2];
	int m_page_read_draw[4][GS_MAX_PAGES];

	static GSVector4i relayout_rect(GSVector4i r, GSVector2i pgs, int old_tbw, int tbw);
	static int ReadEndX(u32 bw, u32 psm, const GSVector4i& r);
	static int PagesInTarget(const RefTarget* t, u32 bp, u32 bw, u32 psm, const GSVector4i& r);
	bool Has32BitTarget(u32 bp);
	RefTarget* FindColourUnderDepthWrite(u32 zbp, u32 bw, u32 zpsm, const GSVector4i& r);
	RefTarget* FindPageOwner(u32 BP, u32 BW, u32 PSM, int& x, int& y, int page_in_draw);
	u32 DropKeepsPage(DropBatch* d, const RefTarget* t, int px, int py);
};
