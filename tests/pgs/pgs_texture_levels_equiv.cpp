/* pgs_texture_upload_levels and pgs_texture_upload_tex1 (pgs_util.c)
 * against the code of GSInterface::drawing_kick_update_texture they
 * replace (pgs_texture_levels_reference.hpp, from git), on random MIPTBP1,
 * MIPTBP2 and TEX1 words (pad bits set too) at every level count: the
 * upload's MIPTBP words and TEX1, and every level's base and stride, must
 * match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_texture_levels_reference.hpp"
#include "pgs_util.h"

static uint64_t s_rng = 0x3c6ef372fe94f82bull ^ 0x1234;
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
		RefTexLevels::TextureDescriptor desc = {};
		RefTexLevels::ContextState ctx;
		RefTexLevels::StateTracker st, nst;
		ctx.miptbl_1_3.bits = rnd64();
		ctx.miptbl_4_6.bits = rnd64();
		desc.tex1.bits = rnd64();
		desc.rect.levels = 1 + (uint32_t)(rnd64() % 7);
		for (unsigned l = 0; l < 7; l++)
		{
			st.tex.levels[l].base = nst.tex.levels[l].base = (uint32_t)rnd64();
			st.tex.levels[l].stride = nst.tex.levels[l].stride = (uint32_t)rnd64();
		}
		const uint64_t tex1 = desc.tex1.bits;
		uint64_t upload[2];
		pgs_texture_upload_levels(desc.rect.levels, ctx.miptbl_1_3.bits, ctx.miptbl_4_6.bits, upload,
		                          &nst.tex.levels[0].base);
		const uint64_t ntex1 = pgs_texture_upload_tex1(tex1);
		RefTexLevels::levels(desc, ctx, st);
		if (desc.miptbp1_3.bits != upload[0] || desc.miptbp4_6.bits != upload[1] || desc.tex1.bits != ntex1 ||
		    memcmp(&st, &nst, sizeof(st)))
		{
			if (fails++ < 5)
				printf("FAIL %u: levels %u: %016llx %016llx %016llx / %016llx %016llx %016llx\n", i, desc.rect.levels,
				       (unsigned long long)desc.miptbp1_3.bits, (unsigned long long)desc.miptbp4_6.bits,
				       (unsigned long long)desc.tex1.bits, (unsigned long long)upload[0],
				       (unsigned long long)upload[1], (unsigned long long)ntex1);
		}
	}
	printf("%s: pgs_texture_levels, %u textures, %u differ\n", fails ? "FAIL" : "PASS", n, fails);
	return fails ? 1 : 0;
}
