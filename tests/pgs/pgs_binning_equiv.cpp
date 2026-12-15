/* pgs_hierarchical_binning, pgs_binning_shared_1024 and
 * pgs_binning_blend_demote (pgs_util.c) against the GSRenderer code they
 * replace (pgs_binning_reference.hpp, from git), on random passes: every
 * primitive count around 256, 4096 and powers of two, screens narrow and
 * wide, subgroups of 4 to 128 against workgroup limits of 128 (Vulkan's
 * minimum) to 1024, states all blending or not. The binning, shared
 * memory and blend budget must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_binning_reference.hpp"
#include "pgs_util.h"

using namespace RefBinning;

static uint64_t s_rng = 0x59f111f1b605d019ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, hier = 0;
	static StateVector states[64];
	for (unsigned it = 0; it < n; it++)
	{
		Device dev;
		dev.features.vk11_props.subgroupSize = 4u << rnd_n(6);
		dev.props.limits.maxComputeWorkGroupInvocations = 128u << rnd_n(4); /* Vulkan's minimum up */
		static const uint32_t edges[] = { 255, 256, 257, 1023, 1024, 1025, 4095, 4096, 4097, 65535, 65536 };
		const uint32_t prims = rnd_n(3) ? edges[rnd_n(11)] : 1 + rnd_n(100000);
		const uint32_t w = rnd_n(12), h = rnd_n(12);
		const uint32_t ref_t = target(&dev, prims, w, h);
		const uint32_t t = pgs_hierarchical_binning(prims, w, h, dev.features.vk11_props.subgroupSize,
		                                            dev.props.limits.maxComputeWorkGroupInvocations);
		hier += ref_t > 1;

		RenderPass rp;
		rp.allow_blend_demote = rnd_n(2);
		rp.num_states = rnd_n(64);
		for (uint32_t i = 0; i < rp.num_states; i++)
		{
			memset(&states[i], 0, sizeof(states[i]));
			states[i].blend_mode = (uint32_t)rnd64() | (rnd_n(16) ? BLEND_MODE_ABE_BIT : 0);
		}
		rp.states = states;
		Cmd cmd;
		uint32_t budget;
		binning(cmd, rp, ref_t, prims, budget);
		if (ref_t != t || cmd.spec4 != pgs_binning_shared_1024(t, prims) ||
		    budget != pgs_binning_blend_demote(rp.allow_blend_demote, states, rp.num_states))
		{
			if (fails++ < 5)
				printf("FAIL %u: prims %u %ux%u: %u/%u\n", it, prims, w, h, ref_t, t);
		}
	}
	printf("%s: pgs_binning, %u passes (%u hierarchical), %u differ\n", fails ? "FAIL" : "PASS", n, hier, fails);
	return fails ? 1 : 0;
}
