/* pgs_instance_next_run and pgs_instance_ranges (pgs_backbuffer.c), driven
 * as GSRenderer::flush_rendering now drives them, against the split they
 * replace (pgs_instance_runs_reference.hpp, from git), on random passes of
 * up to 8 instances with random collision masks (none, some, all) and
 * primitives in runs or interleaved. Every instance flush and barrier, in
 * order, must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_instance_runs_reference.hpp"
#include "pgs_backbuffer.h"

using namespace RefInstanceRuns;

static uint64_t s_rng = 0x3956c25bf348b538ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 200000;
	unsigned fails = 0, barriers = 0;
	static PrimitiveAttribute prims[400];
	for (unsigned it = 0; it < n; it++)
	{
		RenderPass rp;
		rp.num_instances = 2 + rnd_n(7);
		rp.num_primitives = 1 + rnd_n(rnd_n(3) ? 30 : 400);
		uint8_t hazard_mask[8];
		const uint32_t density = rnd_n(4);
		for (uint32_t i = 0; i < 8; i++)
			hazard_mask[i] = density == 0 ? 0 : (uint8_t)(rnd64() & (density == 3 ? 0xff : rnd64()));
		uint32_t inst = rnd_n(rp.num_instances);
		for (uint32_t p = 0; p < rp.num_primitives; p++)
		{
			if (rnd_n(4) == 0)
				inst = rnd_n(rp.num_instances);
			memset(&prims[p], 0, sizeof(prims[p]));
			prims[p].state = ((uint32_t)rnd64() & ~(7u << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET)) |
			                 inst << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
		}
		const bool has_hazards = rnd_n(2);
		const std::vector<std::string> ref = run(rp, prims, hazard_mask, has_hazards);

		Log cmd;
		auto flush = [&](uint32_t i, uint32_t base, uint32_t count) {
			char b[64];
			snprintf(b, sizeof(b), "flush %u %u %u", i, base, count);
			cmd.events.push_back(b);
		};
		if (has_hazards)
		{
			uint32_t cursor = 0, base, count, active;
			bool first = true;
			while (pgs_instance_next_run(prims, rp.num_primitives, hazard_mask, &cursor, &base, &count, &active))
			{
				if (!first)
					cmd.barrier(0, 0, 0, 0);
				first = false;
				Util::for_each_bit(active, [&](uint32_t bit) { flush(bit, base, count); });
			}
		}
		else
		{
			uint32_t lo[8], hi[8];
			memset(lo, 0x5a, sizeof(lo)); /* junk, as an uninitialised array may hold */
			memset(hi, 0x5a, sizeof(hi));
			pgs_instance_ranges(prims, rp.num_primitives, rp.num_instances, lo, hi);
			for (uint32_t i = 0; i < rp.num_instances; i++)
				if (lo[i] != UINT32_MAX)
					flush(i, lo[i], hi[i] - lo[i] + 1);
		}
		for (const std::string &e : ref)
			barriers += e == "barrier";
		if (cmd.events != ref && fails++ < 3)
		{
			printf("FAIL %u\n", it);
			for (size_t k = 0; k < ref.size() || k < cmd.events.size(); k++)
				printf("  %-20s | %s\n", k < ref.size() ? ref[k].c_str() : "", k < cmd.events.size() ? cmd.events[k].c_str() : "");
		}
	}
	printf("%s: pgs_instance_runs, %u passes (%u barriers), %u differ\n", fails ? "FAIL" : "PASS", n, barriers, fails);
	return fails ? 1 : 0;
}
