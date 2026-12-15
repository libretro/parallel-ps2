/* pgs_copy_variants, pgs_upload_variants and pgs_binning_variants
 * (pgs_prebuild.c), driven as GSRenderer::kick_compilation_tasks now
 * drives them, against the loops they replace
 * (pgs_prebuild_lists_reference.hpp, from git), for 4 and 8 MiB, with and
 * without super-sampling. Every pipeline's program (or subgroup setup)
 * and the constants its dispatch sets must match, in order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_prebuild_lists_reference.hpp"
#include "pgs_prebuild.h"

using namespace RefPrebuildLists;

static bool same(const std::vector<Record> &ref, const pgs_pipeline_variant *v, uint32_t n, uint32_t first,
                 uint32_t count, int kind)
{
	if (ref.size() != n)
		return false;
	for (uint32_t i = 0; i < n; i++)
	{
		for (uint32_t c = first; c < first + count; c++)
			if (ref[i].spec[c] != v[i].spec[c])
				return false;
		if (kind == 1 && ref[i].program != v[i].program)
			return false;
		if (kind == 2 && ref[i].subgroup != v[i].program)
			return false;
	}
	return true;
}

int main(void)
{
	unsigned fails = 0, total = 0;
	static pgs_pipeline_variant v[PGS_UPLOAD_VARIANTS_MAX + PGS_COPY_VARIANTS_MAX + PGS_BINNING_VARIANTS_MAX];
	for (uint32_t vram = 4u << 20; vram <= (8u << 20); vram <<= 1)
	{
		for (int ss = 0; ss < 2; ss++)
		{
			const uint32_t n = pgs_copy_variants(vram - 1, ss, VRAM_COPY_SOURCE_DYNAMIC, v);
			total += n;
			if (n > PGS_COPY_VARIANTS_MAX || !same(copies(vram, ss), v, n, 0, 7, 0))
				fails++, printf("FAIL copies %u %d\n", vram, ss);
		}
		const uint32_t n = pgs_upload_variants(PageSize - 1, vram - 1, v);
		total += n;
		if (n > PGS_UPLOAD_VARIANTS_MAX || !same(uploads(vram), v, n, 0, 4, 1))
			fails++, printf("FAIL uploads %u\n", vram);
	}
	const uint32_t n = pgs_binning_variants(v);
	total += n;
	if (n > PGS_BINNING_VARIANTS_MAX || !same(binning(), v, n, 1, 4, 2))
		fails++, printf("FAIL binning\n");
	printf("%s: pgs_prebuild_lists, %u variants, %u lists differ\n", fails ? "FAIL" : "PASS", total, fails);
	return fails ? 1 : 0;
}
