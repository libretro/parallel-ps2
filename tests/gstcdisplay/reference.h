/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the display targets and their invalidation (reference.cpp) reach:
 * targets as the cache's C part lays them out seen from C++, the cache's
 * lists and heights, the renderer's transfers, and the device, the
 * test's. */
#pragma once

#include <cmath>

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSState.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/Common/GSArray.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargets.h"

extern GSDevice* g_ref_device;
#define REF_MAX_FRAMEBUFFER_HEIGHT 1280

struct RefTarget : gs_tc_target
{
	int id;
	void Update();
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
};
void RefInvalidateSources(const RefTarget* t);
void RefDestroy(RefTarget* t);

struct RefLM
{
	static u32 GetUnwrappedEndBlockAddress(u32 bp, u32 bw, u32 psm, GSVector4i r) { return gs_psm_end_block_unwrapped(bp, bw, psm, r.z, r.w); }
};

/* The renderer's transfers since the draws stopped preloading them */
struct RefHW
{
	gs_array_t* q;
	u32 DrawTransferCount() const { return static_cast<u32>(q->count); }
	gs_upload_queue* DrawTransfers() { return GS_ARRAY_ITEMS(q, gs_upload_queue); }
	gs_upload_queue& LastDrawTransfer() { return DrawTransfers()[q->count - 1]; }
	void EraseDrawTransfer(u32 i) { gs_array_erase(q, i); }
};
extern RefHW* g_ref_hw;

struct RefTC
{
	enum { RenderTarget, DepthStencil };
	FastList<RefTarget*> m_dst[2];
	FastList<gs_tc_target_height> m_target_heights;
	u64 m_target_memory_usage = 0;

	static void AddDirtyRectTarget(RefTarget* t, GSVector4i r, u32 psm, u32 bw, RGBAMask rgba) { gs_tc_target_add_dirty(t, r.v, psm, bw, rgba); }
	GSVector2i GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand = true)
	{
		int size[2];
		gs_tc_target_size(m_target_heights.C(), bp, fbw, psm, min_width, min_height, can_expand, size);
		return GSVector2i(size[0], size[1]);
	}
	/* (the test's: the frame never found, a target made) */
	RefTarget* LookupTarget(GIFRegTEX0, const GSVector2i&, float, int, bool, u32, bool) { return nullptr; }
	RefTarget* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid, float scale, int type, bool used, u32 fbmask, bool is_frame);

	void SeedSubTargetFromEnclosing(RefTarget* rt);
	void SyncSubTargetsForDisplay(RefTarget* rt);
	RefTarget* LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback);
	void ScaleTargetForDisplay(RefTarget* t, const GIFRegTEX0& dispfb, int real_w, int real_h);
	void InvalidateContainedTargets(u32 start_bp, u32 end_bp, u32 write_psm);
	void InvalidateVideoMemType(int type, u32 bp, u32 write_psm, u32 write_fbmsk, bool dirty_only, const RefTarget* keep);
};
