/* SPDX-License-Identifier: LGPL-3.0+ */
/* What dropping and parking (reference.cpp) reach: targets as the cache's
 * C part lays them out seen from C++, the cache's lists and read stamps,
 * and its readbacks and destruction, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTargetBudget.h"
#include "GS/Renderers/Common/GSTexture.h"
#include <libretro.h>
extern "C" retro_log_printf_t log_cb;

extern bool g_ref_download;

struct RefTarget : gs_tc_target
{
	int id;
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
};
static inline GSVector2i RefPgs(u32 psm) { return GSVector2i(gs_psm[psm].pgs.x, gs_psm[psm].pgs.y); }

void RefReadInit();
void RefReadQueue(RefTarget* t, const GSVector4i& r, u32 channels);
void RefReadStore();
void RefDestroy(RefTarget* t);
void RefInvalidate(RefTarget* t);

struct RefTC
{
	static constexpr u32 TARGET_POOL_SIZE = 384;
	enum { DROP_BATCH_MAX = 32 };
	struct DropBatch
	{
		RefTarget* target[DROP_BATCH_MAX];
		int page_draw[4][GS_MAX_PAGES];
		u32 count;
	};
	FastList<RefTarget*> m_dst[2];
	int m_page_read_draw[4][GS_MAX_PAGES];
	DropBatch m_drop;
	bool m_drop_busy = false;
	RefTarget* m_parked[TARGET_POOL_SIZE];
	u32 m_parked_count = 0;
	u64 m_target_memory_usage = 0;
	u64 m_budget_warned_mb = 0;
	/* (GSTCTargetFind.c's, held to its own C++ elsewhere) */
	RefTarget* FindOverlappingTarget(RefTarget* t)
	{
		gs_fast_list* const lists[2] = {m_dst[0].C(), m_dst[1].C()};
		return static_cast<RefTarget*>(gs_tc_find_overlapping(lists, t));
	}
	void AgeTargets(int max_rt_age);
	void EnforceTargetBudget(u64 budget);

	u32 DropKeepsPage(DropBatch* d, const RefTarget* t, int px, int py)
	{
		gs_fast_list* const lists[2] = {m_dst[0].C(), m_dst[1].C()};
		return gs_tc_drop_keeps_page(lists, t, px, py, d->page_draw, m_page_read_draw);
	}
	static bool FullRectDirty(RefTarget* target, u32 rgba_mask);
	static bool FullRectDirty(RefTarget* target);
	DropBatch* DropBegin();
	void DropEnd(DropBatch* d);
	void DropInit(DropBatch* d);
	void DropQueue(DropBatch* d, RefTarget* t);
	void DropTarget(DropBatch* d, RefTarget* t);
	void DropFlush(DropBatch* d);
	void ParkTarget(RefTarget* t);
	void FlushParked(u32 bp, u32 end_bp);
	void FlushParkedRect(const GSOffset& off, const GSVector4i& r);
	void RetireParked(const GSOffset& off, const GSVector4i& r);
	void DeleteParked();
};
