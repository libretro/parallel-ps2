/* pgs_shading_alias_scan and pgs_shading_variant_flags (pgs_backbuffer.c),
 * driven as GSRenderer::dispatch_shading now drives them, against the code
 * they replace (pgs_shading_scan_reference.hpp, from git), on random
 * passes: depth on the frame buffer's pages or not, primitives of several
 * instances testing and writing depth or not, every feedback mode and
 * flag. The flags and the primitive range must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_shading_scan_reference.hpp"
#include "pgs_backbuffer.h"

using namespace RefShadingScan;

static uint64_t s_rng = 0xb5c0fbcfec4d3b2full;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 300000;
	unsigned fails = 0, singles = 0;
	static PrimitiveAttribute prims[300];
	for (unsigned it = 0; it < n; it++)
	{
		RenderPass rp;
		rp.has_aa1 = rnd_n(2);
		rp.has_scanmsk = rnd_n(2);
		rp.feedback_mode = RenderPass::Feedback(rnd_n(3));
		Instance inst;
		inst.z_sensitive = rnd_n(4) != 0;
		inst.frame_page = rnd_n(3);
		inst.z_page = rnd_n(3);
		const uint32_t instance = rnd_n(3), base = rnd_n(40), num = rnd_n(4) ? rnd_n(20) : rnd_n(250);
		const bool ss = rnd_n(2), arr = rnd_n(2);
		const uint32_t zbits = (1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE);
		for (uint32_t i = 0; i < base + num; i++)
		{
			memset(&prims[i], 0, sizeof(prims[i]));
			prims[i].state = ((uint32_t)rnd64() & ~(7u << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) & ~zbits) |
			                 rnd_n(3) << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;
			if (rnd_n(3) == 0)
				prims[i].state |= 1u << STATE_BIT_Z_TEST;
			if (rnd_n(5) == 0)
				prims[i].state |= 1u << STATE_BIT_Z_WRITE;
		}
		const Out ref = run(rp, inst, prims, base, num, instance, ss, arr);

		const bool alias = inst.z_sensitive && inst.frame_page == inst.z_page;
		pgs_alias_scan scan = { UINT32_MAX, 0, 0, 0 };
		if (alias)
			pgs_shading_alias_scan(prims + base, num, instance, &scan);
		const uint32_t flags = pgs_shading_variant_flags(
				rp.has_aa1, rp.has_scanmsk, scan.first_z_sensitive != UINT32_MAX,
				rp.feedback_mode == RenderPass::None ? 0 : rp.feedback_mode == RenderPass::Depth ? 2 : 1, ss, arr);
		singles += ref.single;
		if (ref.variant_flags != flags || ref.first != scan.first_z_sensitive || ref.last_z != scan.last_z_sensitive ||
		    ref.last_single != scan.last_single_step || ref.single != (scan.single_step != 0))
		{
			if (fails++ < 5)
				printf("FAIL %u: flags %x/%x first %u/%u\n", it, ref.variant_flags, flags, ref.first,
				       scan.first_z_sensitive);
		}
	}
	printf("%s: pgs_shading_scan, %u passes (%u stepped), %u differ\n", fails ? "FAIL" : "PASS", n, singles, fails);
	return fails ? 1 : 0;
}
