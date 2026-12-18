/* pgs_bits_lowest_run (pgs_util.c) walking a page mask run by run,
 * against the bit-by-bit walk the renderer's page fills and shadow copies
 * did (gs_renderer.cpp before it): random masks of every density, words
 * all set and all clear among them: the run walk through
 * pgs_range_merger (pgs_util.c) must give the ranges the bit walk gave
 * through the renderer's merger as it was (copied here), in the same
 * order; and
 * pgs_mask_first_set_word the first word with a bit set. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <vector>
#include "common.h"
#include "pgs_util.h"

using ParallelGS::pgs_bits_lowest_run;
using ParallelGS::pgs_mask_first_set_word;
using ParallelGS::pgs_range_merger;
using ParallelGS::pgs_range_merger_init;
using ParallelGS::pgs_range_merger_push;
using ParallelGS::pgs_range_merger_flush;

static uint64_t s_rng = 0x9e3779b97f4a7c15ull ^ 0xb175;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}

struct Merger { uint64_t offset, range; };
static bool push(Merger *m, uint64_t o, uint64_t r, std::vector<uint64_t> &out)
{
	if (!m->range) { m->offset = o; m->range = r; return false; }
	if (m->offset + m->range == o) { m->range += r; return false; }
	out.push_back(m->offset); out.push_back(m->range);
	m->offset = o; m->range = r;
	return true;
}
static void flush(Merger *m, std::vector<uint64_t> &out)
{
	if (m->range) { out.push_back(m->offset); out.push_back(m->range); m->range = 0; }
}

static uint32_t random_word(void)
{
	switch (rnd64() % 8)
	{
	case 0: return 0;
	case 1: return UINT32_MAX;
	case 2: return (uint32_t)rnd64() & (uint32_t)rnd64() & (uint32_t)rnd64();
	case 3: return (uint32_t)rnd64() | (uint32_t)rnd64() | (uint32_t)rnd64();
	case 4: { unsigned a = rnd64() % 32, b = rnd64() % 32; if (a > b) { unsigned t = a; a = b; b = t; }
		return (uint32_t)(((b - a + 1) == 32 ? UINT32_MAX : ((1u << (b - a + 1)) - 1u)) << a); }
	case 5: return 1u << (rnd64() % 32);
	default: return (uint32_t)rnd64();
	}
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 200000;
	unsigned fails = 0;
	for (unsigned it = 0; it < n; it++)
	{
		uint32_t words[8];
		const unsigned count = 1 + rnd64() % 8;
		std::vector<uint64_t> a, b;
		Merger ma = { 0, 0 };
		pgs_range_merger mb;
		uint64_t o, r;
		for (unsigned i = 0; i < count; i++)
			words[i] = random_word();
		pgs_range_merger_init(&mb);
		for (unsigned i = 0; i < count; i++)
		{
			uint32_t bits;
			for (bits = words[i]; bits; bits &= bits - 1)
				push(&ma, (uint64_t)(i * 32 + __builtin_ctz(bits)) * 8192, 8192, a);
		}
		flush(&ma, a);
		for (unsigned i = 0; i < count; i++)
		{
			uint32_t bits;
			unsigned bit = 0, run = 0;
			for (bits = words[i]; bits; bits &= ~(run == 32 ? UINT32_MAX : ((1u << run) - 1u) << bit))
			{
				run = pgs_bits_lowest_run(bits, &bit);
				if (run < 1 || run > 32 || bit + run > 32 || !((bits >> bit) & 1u) ||
				    (bit + run < 32 && ((bits >> (bit + run)) & 1u)) || (bit && (bits & ((1u << bit) - 1u))))
				{
					if (fails++ < 10)
						printf("FAIL run %u: %08x -> bit %u run %u\n", it, bits, bit, run);
					break;
				}
				if (pgs_range_merger_push(&mb, (uint64_t)(i * 32 + bit) * 8192, (uint64_t)run * 8192, &o, &r))
				{
					b.push_back(o);
					b.push_back(r);
				}
			}
		}
		if (pgs_range_merger_flush(&mb, &o, &r))
		{
			b.push_back(o);
			b.push_back(r);
		}
		if (a != b && fails++ < 10)
			printf("FAIL ranges %u\n", it);
		{
			unsigned first = 0;
			while (first < count && !words[first])
				first++;
			if (pgs_mask_first_set_word(words, count) != first && fails++ < 10)
				printf("FAIL first word %u\n", it);
		}
	}
	printf("pgs_bit_runs_equiv: %s (%u masks)\n", fails ? "FAIL" : "ok", n);
	return fails != 0;
}
