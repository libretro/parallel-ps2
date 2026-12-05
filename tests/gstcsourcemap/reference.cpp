/* SPDX-License-Identifier: LGPL-3.0+ */
/* The source map as the texture cache had it in C++, kept as it was but
 * for the names the test gives its sources and what it reaches. */
#include "reference.h"

RefSourceMap::RefSourceMap()
{
	if (gs_fast_list_heap_init(&m_heap, PAGE_LIST_HEAP_SIZE))
		for (u32 i = 0; i < GS_MAX_PAGES; i++)
			m_map[i].use_heap(&m_heap);
}

RefSourceMap::~RefSourceMap()
{
	/* (the lists' arrays given back before the heap goes) */
	for (u32 i = 0; i < GS_MAX_PAGES; i++)
		m_map[i].clear();
	gs_fast_list_heap_free(&m_heap);
}

void RefSourceMap::Add(RefSource* s, const GIFRegTEX0& TEX0)
{
	/* (every source is the pool's: there is room for it) */
	s->m_surface_index             = m_surfaces_count;
	m_surfaces[m_surfaces_count++] = s;

	// The source pointer will be stored/duplicated in all m_map[array of pages]
	GSOffset::PageLooper(s->m_pages).loopPages([this, s](u32 page)
	{
		s->m_erase_it[page] = m_map[page].InsertFront(s);
	});
}

void RefSourceMap::SwapTexture(GSTexture* old_tex, GSTexture* new_tex)
{
	for (u32 i = 0; i < m_surfaces_count; i++)
	{
		if (m_surfaces[i]->m_texture == old_tex)
			m_surfaces[i]->m_texture = new_tex;
	}
}

void RefSourceMap::RemoveAll()
{
	for (u32 i = 0; i < m_surfaces_count; i++)
	{
		RefSource* const s = m_surfaces[i];
		if (s->m_from_hash_cache)
		{
			RefHashRelease(s->m_from_hash_cache);
		}

		RefDestroy(s);
	}

	m_surfaces_count = 0;

	for (FastList<RefSource*>& item : m_map)
	{
		item.clear();
	}
}

/* Takes s out of m_surfaces, the last one into its place. Its index
 * is checked against the list before it is believed: a source already
 * destroyed has none to trust, and is looked for instead. */
void RefSourceMap::Unlist(RefSource* s)
{
	u32 i = s->m_surface_index;
	if (i >= m_surfaces_count || m_surfaces[i] != s)
	{
		for (i = 0; i < m_surfaces_count && m_surfaces[i] != s; i++)
			;
		if (i == m_surfaces_count)
			return;
	}
	m_surfaces[i]                   = m_surfaces[--m_surfaces_count];
	m_surfaces[i]->m_surface_index = i;
}

void RefSourceMap::RemoveAt(RefSource* s)
{
	/* A source that has already been destroyed is taken out of the
	 * structures and left alone. Freeing it again would put its pool slot
	 * on the free list twice, and the log that led here was the same
	 * address destroyed over and over until the game stopped. */
	if (s->m_alive != GS_TC_SOURCE_ALIVE)
	{
		Unlist(s);
		return;
	}

	Unlist(s);

	GSOffset::PageLooper(s->m_pages).loopPages([this, s](u32 page)
	{
		m_map[page].EraseIndex(s->m_erase_it[page]);
	});

	if (s->m_from_hash_cache)
	{
		RefHashRelease(s->m_from_hash_cache);
	}

	RefDestroy(s);
}

void RefSourceMap::Age(int preloading)
{
	static constexpr int max_age = 3;
	static constexpr int max_preload_age = 30;

	// You can't use m_map[page] because Source* are duplicated on several pages.
	for (u32 i = m_surfaces_count; i-- > 0;)
	{
		RefSource* s = m_surfaces[i];

		if (++s->m_age > ((!s->m_from_hash_cache && gs_tc_can_preload_size(s->m_TEX0.TW, s->m_TEX0.TH, preloading)) ? max_preload_age : max_age))
			RemoveAt(s);
	}
}

void RefSourceMap::Trim(u32 SOURCE_KEEP)
{
	unsigned by_age[GS_SOURCE_AGES];
	u32 i;
	int over;

	if (m_surfaces_count <= SOURCE_KEEP)
		return;
	memset(by_age, 0, sizeof(by_age));
	for (i = 0; i < m_surfaces_count; i++)
		by_age[pcsx2_min_i(m_surfaces[i]->m_age, GS_SOURCE_AGES - 1)]++;
	over = static_cast<int>(gs_source_trim_age(by_age, GS_SOURCE_AGES, m_surfaces_count, SOURCE_KEEP));
	for (i = m_surfaces_count; i-- > 0;)
	{
		RefSource* const s = m_surfaces[i];
		if (pcsx2_min_i(s->m_age, GS_SOURCE_AGES - 1) >= over)
			RemoveAt(s);
	}
}
