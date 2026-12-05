/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the source update (reference.cpp) reaches: sources as the cache's
 * C part lays them out seen from C++, local memory and the hash cache's
 * reads, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSAlphaRange.h"
#include "GS/GSExtra.h"
#include "GS/Renderers/Common/GSTexture.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCHashCache.h"

extern gs_tc_hash_read g_ref_rd;
extern u8* g_ref_scratch;

static inline gs_tc_hash_read RefHashRead() { return g_ref_rd; }
/* (the C local memory as the C++ transfers take it: they hand on its
 * C part alone) */
static inline GSLocalMemory& RefMem() { return *reinterpret_cast<GSLocalMemory*>(g_ref_rd.mem); }
static inline GSOffset RefGetOffset(u32 bp, u32 bw, u32 psm)
{
	return GSOffset(GSLocalMemory::m_psm[psm].info, bp, bw, psm);
}

struct RefSource : gs_tc_source
{
	bool CanPreload() const { return gs_tc_can_preload_size(m_TEX0.TW, m_TEX0.TH, g_ref_rd.preloading); }
	void PreloadLevel(int level);
	void Write(const GSVector4i& r, int layer, const GSOffset& off);
	void Flush(u32 count, int layer, const GSOffset& off);
	void Update(const GSVector4i& rect, int layer = 0);
	void UpdateLayer(const GIFRegTEX0& TEX0, const GSVector4i& rect, int layer = 0);
};
