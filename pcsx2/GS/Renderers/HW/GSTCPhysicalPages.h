/* SPDX-License-Identifier: LGPL-3.0+ */
/* Exact physical-page membership for expanded GS memory. C89. */
#ifndef GS_TC_PHYSICAL_PAGES_H
#define GS_TC_PHYSICAL_PAGES_H
#include <stdint.h>
#include <string.h>
#include <retro_inline.h>
#include <compat/intrinsics.h>
#define GS_TC_PHYSICAL_PAGES 1024u
#define GS_TC_PHYSICAL_WORDS 32u
#define GS_TC_PHYSICAL_SOURCE_WORDS 12u
#define GS_TC_PHYSICAL_SOURCES 384u
typedef struct gs_tc_physical_index
{
	uint32_t page_sources[GS_TC_PHYSICAL_PAGES][GS_TC_PHYSICAL_SOURCE_WORDS];
	uint32_t footprint[GS_TC_PHYSICAL_SOURCES][GS_TC_PHYSICAL_WORDS];
	uint32_t occupied[GS_TC_PHYSICAL_WORDS];
	uint16_t references[GS_TC_PHYSICAL_PAGES];
	unsigned char lower_only[GS_TC_PHYSICAL_SOURCES];
} gs_tc_physical_index;
static INLINE unsigned gs_tc_physical_high_bit(uint32_t v)
{
	/* All callers pass a nonzero word. Use the platform bit scan. */
	return 31u - compat_clz_u32(v);
}
/* Unwrapped half-open range, preserving the original 1024-page modulo. */
static INLINE void gs_tc_physical_range(uint32_t bits[GS_TC_PHYSICAL_WORDS], uint32_t start, uint32_t end)
{
	uint32_t count, page, take, mask;
	if (end <= start)
		return;
	count = end - start;
	if (count >= GS_TC_PHYSICAL_PAGES)
	{
		memset(bits, 255, GS_TC_PHYSICAL_WORDS * sizeof(*bits));
		return;
	}
	while (count)
	{
		page = start & 1023u;
		take = 32u - (page & 31u);
		if (take > count)
			take = count;
		mask = (0xFFFFFFFFu >> (32u - take)) << (page & 31u);
		bits[page >> 5] |= mask;
		start += take;
		count -= take;
	}
}
static INLINE void gs_tc_physical_insert(gs_tc_physical_index* p, unsigned slot,
	const uint32_t bits[GS_TC_PHYSICAL_WORDS], int lower_only)
{
	unsigned w, b, page;
	uint32_t v, bit = 1u << (slot & 31u);
	if (bits != p->footprint[slot])
		memcpy(p->footprint[slot], bits, sizeof(p->footprint[slot]));
	p->lower_only[slot] = (unsigned char)(lower_only != 0);
	for (w = 0; w < GS_TC_PHYSICAL_WORDS; w++)
	{
		v = bits[w];
		while (v)
		{
			b = gs_tc_physical_high_bit(v);
			v &= ~(1u << b);
			page = w * 32u + b;
			p->page_sources[page][slot >> 5] |= bit;
			if (p->references[page]++ == 0)
				p->occupied[w] |= 1u << b;
		}
	}
}
/* Removal moves the last dense source into the vacated slot. The copied
 * 128-byte footprint is owned by the index, independent of source lifetime. */
static INLINE void gs_tc_physical_remove(gs_tc_physical_index* p, unsigned slot, unsigned last)
{
	unsigned w, b, page;
	uint32_t v, bit = 1u << (slot & 31u), tail = 1u << (last & 31u);
	for (w = 0; w < GS_TC_PHYSICAL_WORDS; w++)
	{
		v = p->footprint[slot][w];
		while (v)
		{
			b = gs_tc_physical_high_bit(v);
			v &= ~(1u << b);
			page = w * 32u + b;
			p->page_sources[page][slot >> 5] &= ~bit;
			if (--p->references[page] == 0)
				p->occupied[w] &= ~(1u << b);
		}
	}
	if (slot != last)
	{
		for (w = 0; w < GS_TC_PHYSICAL_WORDS; w++)
		{
			v = p->footprint[last][w];
			while (v)
			{
				b = gs_tc_physical_high_bit(v);
				v &= ~(1u << b);
				page = w * 32u + b;
				p->page_sources[page][last >> 5] &= ~tail;
				p->page_sources[page][slot >> 5] |= bit;
			}
		}
		memcpy(p->footprint[slot], p->footprint[last], sizeof(p->footprint[slot]));
		p->lower_only[slot] = p->lower_only[last];
	}
	memset(p->footprint[last], 0, sizeof(p->footprint[last]));
	p->lower_only[last] = 1;
}
static INLINE int gs_tc_physical_query(const gs_tc_physical_index* p,
	const uint32_t written[GS_TC_PHYSICAL_WORDS], uint32_t candidates[GS_TC_PHYSICAL_SOURCE_WORDS])
{
	unsigned w, b, page, j;
	uint32_t v, any = 0;
	memset(candidates, 0, GS_TC_PHYSICAL_SOURCE_WORDS * sizeof(*candidates));
	for (w = 0; w < GS_TC_PHYSICAL_WORDS; w++)
	{
		v = written[w] & p->occupied[w];
		while (v)
		{
			b = gs_tc_physical_high_bit(v);
			v &= ~(1u << b);
			page = w * 32u + b;
			for (j = 0; j < GS_TC_PHYSICAL_SOURCE_WORDS; j++)
				candidates[j] |= p->page_sources[page][j];
		}
	}
	for (j = 0; j < GS_TC_PHYSICAL_SOURCE_WORDS; j++)
		any |= candidates[j];
	return any != 0;
}
/* Descending snapshot order matches the original removal walk. A moved
 * tail source has already been processed; never process it a second time. */
static INLINE uint32_t gs_tc_physical_next(uint32_t candidates[GS_TC_PHYSICAL_SOURCE_WORDS], unsigned* cursor)
{
	unsigned b;
	uint32_t v;
	while (*cursor)
	{
		v = candidates[*cursor - 1u];
		if (v)
		{
			b = gs_tc_physical_high_bit(v);
			candidates[*cursor - 1u] = v & ~(1u << b);
			return (*cursor - 1u) * 32u + b;
		}
		--*cursor;
	}
	return 0xFFFFFFFFu;
}
#endif
