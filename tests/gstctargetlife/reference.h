/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the target lifecycle (reference.cpp) reaches: targets as the
 * cache's C part lays them out seen from C++, the cache's lists, parked
 * targets and snapshots, its pool, and the device, the test's. */
#pragma once

#include <cmath>
#include <new>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCDrop.h"
#include "GS/Renderers/HW/GSObjectPool.h"

extern GSDevice* g_ref_device;
extern gs_object_pool_t g_ref_pool;
extern float g_ref_upscale;

struct RefTarget : gs_tc_target
{
	static void* operator new(size_t size) = delete;
	static void operator delete(void* p);
	RefTarget(GIFRegTEX0 TEX0, int type, const GSVector2i& unscaled_size, float scale, GSTexture* texture);
	RefTarget(const RefTarget& o) : gs_tc_target(o) {}
	~RefTarget();
	static RefTarget* Create(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear);
	RefTarget* Clone() const;
};

struct RefTC
{
	enum { TARGET_SNAPSHOTS = 2 };
	FastList<RefTarget*> m_dst[2];
	FastList<RefTarget*> m_snap[TARGET_SNAPSHOTS][2];
	u64 m_snap_key[TARGET_SNAPSHOTS] = {};
	bool m_snap_used[TARGET_SNAPSHOTS] = {};
	u32 m_snap_next = 0;
	bool m_snap_keep = false;
	u64 m_target_memory_usage = 0;
	gs_tc_park m_park;
	gs_tc_drop m_drop;
	gs_tc_drop_env m_env;
	/* (GSTCDrop.c's, held to its own C++ elsewhere) */
	void FlushParked(u32 bp, u32 end_bp) { gs_tc_park_flush(&m_park, &m_drop, bp, end_bp, &m_env); }
	void RemoveAll(bool sources, bool targets, bool hash_cache);
	void* TargetSlot(bool for_snapshot);
	void DiscardSnapshot(u32 slot);
	void SnapshotTargets(u64 key);
	bool RestoreTargets(u64 key);
};
extern RefTC* g_ref_tc;
