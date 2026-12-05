/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the target list queries (reference.cpp) reach: targets as the
 * cache's C part lays them out seen from C++, in the test's lists. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"

struct RefTarget : gs_tc_target
{
	int id;
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	bool HasValidAlpha() const { return (m_valid_alpha_low | m_valid_alpha_high); }
};

struct RefTC
{
	enum { RenderTarget = 0, DepthStencil = 1 };
	FastList<RefTarget*> m_dst[2];
	RefTarget* GetExactTarget(u32 BP, u32 BW, int type, u32 end_bp);
	bool HasTargetAt(u32 BP, u32 BW) const;
	RefTarget* GetTargetWithSharedBits(u32 BP, u32 PSM) const;
	RefTarget* FindDepthTarget(u32 BP) const;
	RefTarget* FindOverlappingTarget(RefTarget* target) const;
	RefTarget* FindOverlappingTarget(u32 BP, u32 end_bp) const;
	RefTarget* FindOverlappingTarget(u32 BP, u32 BW, u32 PSM, GSVector4i rc) const;
	RefTarget* FindTargetOverlap(RefTarget* target, int type, int psm);
};
