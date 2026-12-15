/* pgs_copy_workgroups and pgs_copy_work_items (pgs_util.c), driven as
 * GSRenderer::emit_copy_vram now drives them, against the loops they
 * replace (pgs_copy_items_reference.hpp, from git), on random batches of
 * VRAM copies: tiny and up to 4095x4095, empty ones among them, so that
 * the 4096-item dispatches fill mid-copy, at a copy's end and across
 * many. Every dispatch's items, in order, must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_copy_items_reference.hpp"
#include "pgs_util.h"

using namespace RefCopyItems;

static uint64_t s_rng = 0x67332667ffc00b31ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 3000;
	unsigned fails = 0, dispatches = 0;
	for (unsigned it = 0; it < n; it++)
	{
		Pending copies[12];
		uint32_t order[12];
		const uint32_t count = 1 + rnd_n(12);
		for (uint32_t i = 0; i < count; i++)
		{
			uint32_t w, h;
			switch (rnd_n(5))
			{
			case 0: w = rnd_n(17); h = rnd_n(17); break;
			case 1: w = 512 + rnd_n(64); h = 512 + rnd_n(64); break; /* about 4096 workgroups */
			case 2: w = rnd_n(4096); h = rnd_n(4096); break;
			default: w = rnd_n(300); h = rnd_n(300); break;
			}
			copies[i].copy.trxreg.bits = (uint64_t)(rnd64() & ~0xfffull & 0xfffff000fffff000ull) | w | (uint64_t)h << 32;
			order[i] = i;
		}
		for (uint32_t i = count; i > 1; i--)
		{
			const uint32_t j = rnd_n(i), t = order[i - 1];
			order[i - 1] = order[j];
			order[j] = t;
		}

		Cmd ref, got;
		emit(ref, copies, order, count);

		/* as emit_copy_vram does now */
		const uint32_t MaxWorkgroups = 4096;
		uint32_t max_wgs = 0;
		for (uint32_t i = 0; i < count; i++)
			max_wgs += pgs_copy_workgroups(copies[order[i]].copy.trxreg.bits);
		uvec4 *work_items = got.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
		uint32_t num_wgs = 0;
		for (uint32_t i = 0; i < count; i++)
		{
			const uint64_t trxreg = copies[order[i]].copy.trxreg.bits;
			const uint32_t total = pgs_copy_workgroups(trxreg);
			uint32_t cursor = 0;
			while (cursor < total)
			{
				if (num_wgs == MaxWorkgroups)
				{
					got.dispatch(num_wgs, 1, 1);
					max_wgs -= num_wgs;
					work_items = got.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
					num_wgs = 0;
				}
				num_wgs += pgs_copy_work_items(trxreg, order[i], &cursor, &work_items[num_wgs].x, MaxWorkgroups - num_wgs);
			}
		}
		if (num_wgs)
			got.dispatch(num_wgs, 1, 1);

		dispatches += (unsigned)ref.dispatched.size();
		bool bad = ref.dispatched.size() != got.dispatched.size();
		for (size_t d = 0; !bad && d < ref.dispatched.size(); d++)
			bad = ref.dispatched[d].size() != got.dispatched[d].size() ||
			      memcmp(ref.dispatched[d].data(), got.dispatched[d].data(), ref.dispatched[d].size() * sizeof(uvec4));
		if (bad && fails++ < 5)
			printf("FAIL %u: %zu dispatches / %zu\n", it, ref.dispatched.size(), got.dispatched.size());
	}
	printf("%s: pgs_copy_items, %u batches (%u dispatches), %u differ\n", fails ? "FAIL" : "PASS", n, dispatches, fails);
	return fails ? 1 : 0;
}
