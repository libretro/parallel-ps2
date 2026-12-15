/* pgs_upload_info_init, pgs_upload_level_source and
 * pgs_upload_info_next_level (pgs_util.c), driven as
 * GSRenderer::upload_texture now drives them, against the code they
 * replace (pgs_upload_info_reference.hpp, from git), on random uploads:
 * random TEX0, TEXA, CLAMP (REGION_REPEAT on either axis, both or
 * neither), MIPTBP words, offsets, sizes and 1 to 7 levels. Every level's
 * registers must match word for word. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_upload_info_reference.hpp"
#include "pgs_util.h"

using namespace RefUploadInfo;

static uint64_t s_rng = 0x7137449123ef65cdull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 1000000;
	unsigned fails = 0, levels_total = 0;
	for (unsigned it = 0; it < n; it++)
	{
		TextureDescriptor desc;
		desc.tex0.bits = rnd64();
		desc.texa.bits = rnd64();
		desc.clamp.bits = rnd64();
		if (rnd_n(2))
			desc.clamp.bits |= 3;
		if (rnd_n(2))
			desc.clamp.bits |= 12;
		desc.miptbp1_3.bits = rnd64();
		desc.miptbp4_6.bits = rnd64();
		desc.rect.x = rnd_n(2048);
		desc.rect.y = rnd_n(2048);
		desc.palette_bank = (uint32_t)rnd64();
		Image img = { 1u + rnd_n(1024), 1u + rnd_n(1024) };
		const uint32_t levels = 1 + rnd_n(7);

		const std::vector<std::vector<uint32_t>> ref = run(desc, img, levels);

		std::vector<std::vector<uint32_t>> got;
		pgs_upload_info info;
		pgs_upload_info_init(desc.rect.x, desc.rect.y, desc.tex0.bits, desc.texa.bits, desc.clamp.bits,
		                     desc.palette_bank, &info);
		const uint32_t base0 = rr5_render_texture_base(desc.tex0.bits, 0);
		for (uint32_t level = 0; level < levels; level++)
		{
			pgs_upload_level_source(level, base0, desc.tex0.bits, desc.miptbp1_3.bits, desc.miptbp4_6.bits,
			                        &info.addr_block, &info.stride_block);
			info.width = img.get_width(level);
			info.height = img.get_height(level);
			got.push_back(std::vector<uint32_t>((const uint32_t *)&info, (const uint32_t *)&info + 15));
			if (levels > 1)
				pgs_upload_info_next_level(&info, desc.clamp.bits);
		}
		levels_total += levels;
		if (got != ref && fails++ < 5)
			printf("FAIL %u: %u levels\n", it, levels);
	}
	printf("%s: pgs_upload_info, %u uploads (%u levels), %u differ\n", fails ? "FAIL" : "PASS", n, levels_total, fails);
	return fails ? 1 : 0;
}
