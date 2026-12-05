/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the target update (reference.cpp) reaches: targets as the cache's
 * C part lays them out seen from C++, local memory, the cache's parked
 * targets and the device, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSAlphaRange.h"
#include "GS/GSExtra.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSScratch.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"

extern GSDevice* g_ref_device;
extern gs_local_memory* g_ref_mem;
extern bool g_ref_no_depth;
extern bool g_ref_partial;
extern u8* g_ref_scratch;
extern struct gs_scratch s_scratch_dirty;
#define GS_TC_SCRATCH_DIRTY 256

void RefFlushParked(u32 bp, u32 end_bp);

static inline GSOffset RefGetOffset(u32 bp, u32 bw, u32 psm)
{
	return GSOffset(GSLocalMemory::m_psm[psm].info, bp, bw, psm);
}
static inline void RefReadTexture(const GSOffset& off, const GSVector4i& r, u8* dst, int dstpitch, const GIFRegTEXA& TEXA)
{
	const int rc[4] = {r.left, r.top, r.right, r.bottom};
	gs_local_memory_read_texture(g_ref_mem, &off, rc, dst, dstpitch, &TEXA);
}
static inline bool RefAlphaMinMax(const GSOffset* off, const GSVector4i* r, u32 psm, const GIFRegTEXA* TEXA, u8* amin, u8* amax)
{
	const int rc[4] = {r->left, r->top, r->right, r->bottom};
	return gs_lm_alpha_minmax(g_ref_mem, off, rc, psm, TEXA, amin, amax) != 0;
}

struct RefTarget : gs_tc_target
{
	int id;
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	void UnscaleRTAlpha();
	void Update(bool cannot_scale = false);
	void UpdateIfDirtyIntersects(const GSVector4i& rc);
};
