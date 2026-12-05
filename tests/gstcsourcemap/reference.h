/* SPDX-License-Identifier: LGPL-3.0+ */
/* What the source map (reference.cpp) reaches: sources as the cache's C
 * part lays them out seen from C++, and how they are let go, the test's. */
#pragma once

#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTargetBudget.h"
#include <cstring>

struct RefSource : gs_tc_source
{
	int id;
};
void RefDestroy(RefSource* s);
void RefHashRelease(gs_tc_hash_entry* e);

class RefSourceMap
{
public:
	static constexpr u32 SOURCE_POOL_SIZE = 384;
	RefSource* m_surfaces[SOURCE_POOL_SIZE];
	u32 m_surfaces_count = 0;
	static constexpr size_t PAGE_LIST_HEAP_SIZE = 4 * 1024 * 1024;
	gs_fast_list_heap m_heap;
	FastList<RefSource*> m_map[GS_MAX_PAGES];

	RefSourceMap();
	~RefSourceMap();

	void Add(RefSource* s, const GIFRegTEX0& TEX0);
	void SwapTexture(GSTexture* old_tex, GSTexture* new_tex);
	void RemoveAll();
	void RemoveAt(RefSource* s);
	void Unlist(RefSource* s);
	void Age(int preloading);
	void Trim(u32 SOURCE_KEEP);
};
