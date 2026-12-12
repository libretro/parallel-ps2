#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pcsx2/GS/Renderers/HW/GSTCPhysicalPages.h"
static gs_tc_physical_index index_data;
static uint32_t model[384][32], rng = 111u;
static unsigned count;
static uint32_t random_word(void)
{
	rng = rng * 1664525u + 1013904223u;
	return rng;
}
static void check_query(const uint32_t written[32])
{
	uint32_t actual[12], expected[12], v;
	unsigned s, w, cursor = 12, previous = 384;
	int any = 0;
	memset(expected, 0, sizeof(expected));
	for (s = 0; s < count; s++)
		for (w = 0; w < 32; w++)
			if (model[s][w] & written[w])
			{
				expected[s >> 5] |= 1u << (s & 31u);
				any = 1;
				break;
			}
	assert(gs_tc_physical_query(&index_data, written, actual) == any);
	assert(!memcmp(actual, expected, sizeof(actual)));
	while ((v = gs_tc_physical_next(actual, &cursor)) != 0xFFFFFFFFu)
	{
		assert(v < previous && v < count);
		assert(expected[v >> 5] & (1u << (v & 31u)));
		expected[v >> 5] &= ~(1u << (v & 31u));
		previous = v;
	}
	for (w = 0; w < 12; w++)
		assert(!expected[w]);
}
static void check_membership(void)
{
	unsigned page, s, n;
	uint32_t expected[12];
	for (page = 0; page < 1024; page++)
	{
		memset(expected, 0, sizeof(expected));
		n = 0;
		for (s = 0; s < count; s++)
			if (model[s][page >> 5] & (1u << (page & 31u)))
			{
				expected[s >> 5] |= 1u << (s & 31u);
				n++;
			}
		assert(!memcmp(index_data.page_sources[page], expected, sizeof(expected)));
		assert(index_data.references[page] == n);
		assert(!!(index_data.occupied[page >> 5] & (1u << (page & 31u))) == !!n);
	}
	for (s = 0; s < count; s++)
		assert(!memcmp(model[s], index_data.footprint[s], sizeof(model[s])));
}
static void add_source(void)
{
	uint32_t bits[32], start, end;
	unsigned i;
	memset(bits, 0, sizeof(bits));
	for (i = 0; i < 4; i++)
	{
		start = random_word() % 4096u;
		end = start + random_word() % ((count & 7u) ? 33u : 1100u);
		gs_tc_physical_range(bits, start, end);
	}
	memcpy(model[count], bits, sizeof(bits));
	gs_tc_physical_insert(&index_data, count, bits, count & 1u);
	count++;
}
static void remove_source(unsigned slot)
{
	unsigned last = count - 1u;
	unsigned char lower = index_data.lower_only[last];
	gs_tc_physical_remove(&index_data, slot, last);
	if (slot != last)
	{
		memcpy(model[slot], model[last], sizeof(model[slot]));
		assert(index_data.lower_only[slot] == lower);
	}
	memset(model[last], 0, sizeof(model[last]));
	count--;
}
int main(void)
{
	static const uint32_t starts[] = {0, 1, 30, 31, 32, 33, 510, 511, 512, 513, 991, 1022, 1023, 1024, 2047, 2048, 0xFFFFF800u};
	static const uint32_t lengths[] = {0, 1, 2, 31, 32, 33, 511, 512, 513, 1023, 1024, 1025, 2048};
	uint32_t actual[32], expected[32], start, end, pos;
	unsigned i, j, k;
	for (i = 0; i < sizeof(starts) / sizeof(starts[0]); i++)
		for (j = 0; j < sizeof(lengths) / sizeof(lengths[0]); j++)
		{
			start = starts[i];
			end = start + lengths[j];
			if (end < start)
				continue;
			memset(actual, 0, sizeof(actual));
			memset(expected, 0, sizeof(expected));
			gs_tc_physical_range(actual, start, end);
			for (pos = start; pos < end; pos++)
				expected[(pos & 1023u) >> 5] |= 1u << (pos & 31u);
			assert(!memcmp(actual, expected, sizeof(actual)));
		}
	memset(actual, 0, sizeof(actual));
	gs_tc_physical_range(actual, 513u, 512u);
	for (i = 0; i < 32; i++)
		assert(!actual[i]);
	for (i = 0; i < 384; i++)
		add_source();
	check_membership();
	for (k = 0; k < 20000; k++)
	{
		if (count && (count == 384 || random_word() % 3u == 0))
			remove_source(random_word() % count);
		else
			add_source();
		memset(actual, 0, sizeof(actual));
		start = random_word() % 4096u;
		end = start + random_word() % 1100u;
		gs_tc_physical_range(actual, start, end);
		check_query(actual);
		if (!(k & 255u))
			check_membership();
	}
	while (count)
		remove_source(random_word() % count);
	check_membership();
	puts("gstcphysical: exact ranges, both banks, repeated wraps, 384 dense slots, 20000 add/remove/query operations and descending candidate snapshots passed");
	return 0;
}
