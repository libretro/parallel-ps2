/* pgs_compute_effective_texture_rect (pgs_util.c) against the
 * GSRenderer::compute_effective_texture_rect it replaces
 * (pgs_texture_rect_reference.hpp, from git), on random TEX0, TEX1 and
 * CLAMP words: TW and TH over all sixteen values, every wrap mode, MXL
 * over all eight, region bounds around the texture's size and anywhere,
 * the other bits at random. The rectangle and the levels must match. */
#include <stdio.h>
#include <stdlib.h>
#include "pgs_texture_rect_reference.hpp"
#include "pgs_util.h"

static uint64_t s_rng = 0x9e3779b97f4a7c15ull ^ 0x7e57;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0;
	for (unsigned i = 0; i < n; i++)
	{
		RefTexRect::TextureDescriptor desc;
		desc.tex0.bits = rnd64();
		desc.tex1.bits = rnd64();
		desc.clamp.bits = rnd64();
		if (rnd64() & 1)
		{
			/* region bounds near the texture's size and its levels' */
			const uint32_t w = 1u << (desc.tex0.desc.TW > 10 ? 10 : desc.tex0.desc.TW);
			const uint32_t h = 1u << (desc.tex0.desc.TH > 10 ? 10 : desc.tex0.desc.TH);
			desc.clamp.desc.MINU = (uint32_t)(rnd64() % (w + 2)) & 1023;
			desc.clamp.desc.MAXU = (uint32_t)(rnd64() % (w + 2)) & 1023;
			desc.clamp.desc.MINV = (uint32_t)(rnd64() % (h + 2)) & 1023;
			desc.clamp.desc.MAXV = (uint32_t)(rnd64() % (h + 2)) & 1023;
		}
		const RefTexRect::TexRect a = RefTexRect::compute_effective_texture_rect(desc);
		const pgs_texture_rect b = pgs_compute_effective_texture_rect(desc.tex0.bits, desc.tex1.bits, desc.clamp.bits);
		if ((a.x != b.x || a.y != b.y || a.width != b.width || a.height != b.height || a.levels != b.levels) &&
		    fails++ < 10)
			printf("FAIL %u: tex0 %016llx tex1 %016llx clamp %016llx: %u,%u %ux%u %u vs %u,%u %ux%u %u\n", i,
			       (unsigned long long)desc.tex0.bits, (unsigned long long)desc.tex1.bits,
			       (unsigned long long)desc.clamp.bits, a.x, a.y, a.width, a.height, a.levels, b.x, b.y, b.width,
			       b.height, b.levels);
	}
	printf("%s: pgs_compute_effective_texture_rect, %u words, %u differ\n", fails ? "FAIL" : "PASS", n, fails);
	return fails != 0;
}
