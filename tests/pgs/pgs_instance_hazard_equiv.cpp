/* pgs_instance_hazard_mask (pgs_util.c) against the instance hazard test
 * it replaces (pgs_instance_hazard_reference.hpp): 1 to 8 instances of a
 * render pass, frame and depth rects of one to a few pages anywhere in a
 * small span of pages (so that they meet, touch at an edge and miss),
 * strides wider than their rows, and every mix of depth read and depth
 * written. The masks and the answer must match, and no byte past the
 * instances be written. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_instance_hazard_reference.hpp"

using namespace pgs_instance_hazard_reference;

static uint64_t s_rng = 0x3C6EF372FE94F82Bull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static PageRect rnd_rect(void)
{
	PageRect r;
	memset(&r, 0, sizeof(r));
	r.base_page = rnd_n(48);
	r.page_width = 1 + rnd_n(4);
	r.page_height = 1 + rnd_n(3);
	r.page_stride = r.page_width + (rnd_n(3) ? 0 : rnd_n(6));
	r.block_mask = rnd();
	r.write_mask = rnd();
	return r;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200000;
	unsigned i, fails = 0, hazards = 0;

	for (i = 0; i < n; i++)
	{
		RenderPass::Instance inst[MaxRenderPassInstances];
		PageRect fb[MaxRenderPassInstances], z[MaxRenderPassInstances];
		uint8_t flags[MaxRenderPassInstances], m_old[MaxRenderPassInstances], m_new[MaxRenderPassInstances];
		const uint32_t count = 1 + rnd_n(MaxRenderPassInstances);
		uint32_t k;
		bool h_old;
		int h_new;

		for (k = 0; k < count; k++)
		{
			inst[k].z_sensitive = rnd_n(2) != 0;
			inst[k].z_write = rnd_n(2) != 0;
			fb[k] = rnd_rect();
			z[k] = rnd_rect();
			flags[k] = (uint8_t)((inst[k].z_sensitive ? PGS_INSTANCE_Z_SENSITIVE : 0u) |
			                     (inst[k].z_write ? PGS_INSTANCE_Z_WRITE : 0u));
		}
		memset(m_new, 0xa5, sizeof(m_new));
		h_old = instance_hazard_mask(m_old, inst, count, fb, z);
		h_new = pgs_instance_hazard_mask(fb, z, flags, count, m_new);
		hazards += h_old;
		/* (and nothing written past the instances) */
		for (k = count; k < MaxRenderPassInstances; k++)
			if (m_new[k] != 0xa5)
				h_new = !h_old;
		if ((h_old != (h_new != 0) || memcmp(m_old, m_new, count) != 0) && fails++ < 10)
			printf("FAIL %u: %d against %d (%u instances)\n", i, (int)h_old, h_new, count);
	}
	printf("%s: pgs_instance_hazard_mask, %u render passes (%u with hazards), %u differ\n", fails ? "FAIL" : "PASS", n,
	       hazards, fails);
	return fails != 0;
}
