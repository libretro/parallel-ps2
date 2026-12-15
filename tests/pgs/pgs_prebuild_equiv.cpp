/* pgs_ubershader_variants (pgs_prebuild.c), driven as
 * GSRenderer::kick_compilation_tasks now drives it, against the loops it
 * replaces (pgs_prebuild_reference.hpp, from git), at every sampling rate
 * (native and super-sampled, both ways on X and Y), with and without
 * super-sampling possible, for 4 and 8 MiB. Every pipeline's
 * specialisation constants, and whether it is waited for, must match in
 * order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_prebuild_reference.hpp"
#include "pgs_prebuild.h"

int main(void)
{
	unsigned fails = 0, total = 0, cases = 0;
	static pgs_ubershader_variant out[PGS_UBERSHADER_VARIANTS_MAX];
	for (uint32_t sx = 0; sx < 4; sx++)
		for (uint32_t sy = 0; sy < 4; sy++)
			for (int ss = 0; ss < 2; ss++)
				for (uint32_t vram = 4u << 20; vram <= (8u << 20); vram <<= 1)
				{
					const std::vector<RefPrebuild::Variant> ref = RefPrebuild::run(sx, sy, vram, ss);
					const uint32_t n = pgs_ubershader_variants(sx, sy, vram - 1, ss, out);
					bool bad = n != ref.size();
					for (uint32_t i = 0; !bad && i < n; i++)
						bad = memcmp(out[i].spec, ref[i].spec, sizeof(out[i].spec)) || (out[i].small != 0) != ref[i].small;
					cases++;
					total += n;
					if (bad && fails++ < 5)
						printf("FAIL rate %u,%u ss %d: %u variants / %zu\n", sx, sy, ss, n, ref.size());
				}
	printf("%s: pgs_prebuild, %u rates and options (%u variants), %u differ\n", fails ? "FAIL" : "PASS", cases, total,
	       fails);
	return fails ? 1 : 0;
}
