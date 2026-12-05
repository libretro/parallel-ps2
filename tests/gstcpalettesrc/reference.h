/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the palette lookups (reference.cpp) reach: targets and sources as
 * the cache's C part lays them out seen from C++, the palette map, the
 * device, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "GS/GSOptionEnums.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCPaletteMap.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"

extern int g_ref_hpo;
extern const u32* g_ref_clut;

struct RefTarget : gs_tc_target
{
	int id;
	u32 UnwrappedEndBlock() const { return gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(this)); }
	bool HasValidAlpha() const { return (m_valid_alpha_low | m_valid_alpha_high); }
	void UnscaleRTAlpha();
};
struct RefSource : gs_tc_source
{
};
static inline RefTarget* RefFrom(RefSource* s) { return reinterpret_cast<RefTarget*>(s->m_from_target); }

struct RefTC
{
	FastList<RefTarget*> m_rts;
	gs_tc_palette_map m_palette_map;
	static float NativeSample(const RefTarget* t);
	GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, float* sample, const GSVector2i& size);
	void AttachPaletteToSource(RefSource* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax);
	void AttachPaletteToSource(RefSource* s, GSTexture* gpu_clut);
};
