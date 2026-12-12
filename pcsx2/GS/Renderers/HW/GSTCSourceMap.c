/* See GSTCSourceMap.h. C89. */
#include <string.h>
#include <stdlib.h>

#include "GSTCSourceMap.h"
#include "GSTCHashCache.h"
#include "GSTargetBudget.h"
#include "../../GSOffset.h"

void gs_tc_source_map_init(gs_tc_source_map* m)
{
	u32 i;
	m->count = 0;
	m->physical = NULL;
	for (i = 0; i < GS_MAX_PAGES; i++)
		gs_fast_list_init(&m->map[i], sizeof(gs_tc_source*));
	if (gs_fast_list_heap_init(&m->heap, GS_TC_SOURCE_MAP_HEAP))
		for (i = 0; i < GS_MAX_PAGES; i++)
			gs_fast_list_use_heap(&m->map[i], &m->heap);
}

int gs_tc_source_map_init_physical(gs_tc_source_map* m)
{
	if (m->physical)
		return 1;
	if (m->count)
		return 0;
	m->physical = (gs_tc_physical_index*)calloc(1, sizeof(*m->physical));
	return m->physical != NULL;
}

void gs_tc_source_map_free(gs_tc_source_map* m)
{
	u32 i;
	/* (the lists' arrays given back before the heap goes) */
	for (i = 0; i < GS_MAX_PAGES; i++)
		gs_fast_list_clear(&m->map[i]);
	gs_fast_list_heap_free(&m->heap);
	free(m->physical);
	m->physical = NULL;
}

/* Each page of s's once: insert, or erase */
static void tc_pages(gs_tc_source_map* m, gs_tc_source* s, int insert)
{
	gs_page_rows rows;
	u32 start, end, pos, touched[GS_MAX_PAGES / 32];
	const int slow = s->m_pages.slow;

	if (slow)
		memset(touched, 0, sizeof(touched));
	gs_page_rows_init(&rows, &s->m_pages);
	while (gs_page_rows_next(&rows, &start, &end))
		for (pos = start; pos < end; pos++)
		{
			const u32 page = pos % GS_MAX_PAGES;
			if (slow)
			{
				const u32 bit = 1u << (page % 32);
				if (touched[page / 32] & bit)
					continue;
				touched[page / 32] |= bit;
			}
			if (insert)
				s->m_erase_it[page] = gs_fast_list_insert_front(&m->map[page], &s);
			else
				gs_fast_list_erase(&m->map[page], s->m_erase_it[page]);
		}
}

/* Build from every unwrapped row, before the legacy modulo-512 lists
 * suppress aliases. The high bank must not disappear behind the low one. */
static void physical_add(gs_tc_source_map* m, gs_tc_source* s)
{
	gs_page_rows rows;
	u32 start, end;
	u32* const bits = m->physical->footprint[s->m_surface_index];
	int lower_only = 1;
	memset(bits, 0, GS_TC_PHYSICAL_WORDS * sizeof(*bits));
	gs_page_rows_init(&rows, &s->m_pages);
	while (gs_page_rows_next(&rows, &start, &end))
	{
		if (end > GS_MAX_PAGES)
			lower_only = 0;
		gs_tc_physical_range(bits, start, end);
	}
	gs_tc_physical_insert(m->physical, s->m_surface_index, bits, lower_only);
}

void gs_tc_source_map_add(gs_tc_source_map* m, gs_tc_source* s)
{
	/* (every source is the pool's: there is room for it) */
	s->m_surface_index = m->count;
	m->surfaces[m->count++] = s;
	if (m->physical)
		physical_add(m, s);
	tc_pages(m, s, 1);
}

void gs_tc_source_map_swap_texture(gs_tc_source_map* m, GS_TC_TEX* old_tex, GS_TC_TEX* new_tex)
{
	u32 i;
	for (i = 0; i < m->count; i++)
		if (m->surfaces[i]->m_texture == old_tex)
			m->surfaces[i]->m_texture = new_tex;
}

void gs_tc_source_map_unlist(gs_tc_source_map* m, gs_tc_source* s)
{
	/* (its index checked against the list before it is believed: a
	 * source already destroyed has none to trust) */
	u32 i = s->m_surface_index;
	if (i >= m->count || m->surfaces[i] != s)
	{
		for (i = 0; i < m->count && m->surfaces[i] != s; i++)
			;
		if (i == m->count)
			return;
	}
	if (m->physical)
		gs_tc_physical_remove(m->physical, i, m->count - 1u);
	m->surfaces[i] = m->surfaces[--m->count];
	m->surfaces[i]->m_surface_index = i;
}

void gs_tc_source_map_remove_at(gs_tc_source_map* m, gs_tc_source* s, gs_tc_source_destroy_fn destroy)
{
	/* One already destroyed is only taken out of the lists: freed again,
	 * its pool slot would go on the free list twice (the same address
	 * destroyed over and over until the game stopped). */
	gs_tc_source_map_unlist(m, s);
	if (s->m_alive != GS_TC_SOURCE_ALIVE)
		return;
	tc_pages(m, s, 0);
	if (s->m_from_hash_cache)
		gs_tc_hash_release(s->m_from_hash_cache);
	destroy(s);
}

void gs_tc_source_map_remove_all(gs_tc_source_map* m, gs_tc_source_destroy_fn destroy)
{
	u32 i;
	for (i = 0; i < m->count; i++)
	{
		gs_tc_source* const s = m->surfaces[i];
		if (s->m_from_hash_cache)
			gs_tc_hash_release(s->m_from_hash_cache);
		destroy(s);
	}
	m->count = 0;
	if (m->physical)
		memset(m->physical, 0, sizeof(*m->physical));
	for (i = 0; i < GS_MAX_PAGES; i++)
		gs_fast_list_clear(&m->map[i]);
}

void gs_tc_source_map_age(gs_tc_source_map* m, int preloading, gs_tc_source_destroy_fn destroy)
{
	u32 i;
	/* (the flat list: a source is in several page lists) */
	for (i = m->count; i-- > 0;)
	{
		gs_tc_source* const s = m->surfaces[i];
		const int max_age = (!s->m_from_hash_cache && gs_tc_can_preload_size(s->m_TEX0.TW, s->m_TEX0.TH, preloading)) ? 30 : 3;
		if (++s->m_age > max_age)
			gs_tc_source_map_remove_at(m, s, destroy);
	}
}

void gs_tc_source_map_trim(gs_tc_source_map* m, u32 keep, gs_tc_source_destroy_fn destroy)
{
	unsigned by_age[GS_SOURCE_AGES];
	u32 i;
	int over;

	if (m->count <= keep)
		return;
	memset(by_age, 0, sizeof(by_age));
	for (i = 0; i < m->count; i++)
		by_age[m->surfaces[i]->m_age < GS_SOURCE_AGES - 1 ? m->surfaces[i]->m_age : GS_SOURCE_AGES - 1]++;
	over = (int)gs_source_trim_age(by_age, GS_SOURCE_AGES, m->count, keep);
	for (i = m->count; i-- > 0;)
	{
		gs_tc_source* const s = m->surfaces[i];
		if ((s->m_age < GS_SOURCE_AGES - 1 ? s->m_age : GS_SOURCE_AGES - 1) >= over)
			gs_tc_source_map_remove_at(m, s, destroy);
	}
}
