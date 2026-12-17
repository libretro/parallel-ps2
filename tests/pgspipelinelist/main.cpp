/* PGSPipelineList.c against GSRendererPGS's pipeline list as it was
 * (reference.hpp, from git). Random session and old lists of records
 * (hashes often repeated, within and across them, past the limits) are
 * merged both ways: the records kept must be the same, in order. The
 * merged list is written by each, with a driver's cache after the new
 * one's records, then read back by each: the new file gives the same
 * records and cache, lent from its buffer at their alignment; version 7's
 * file (the list alone) is read as one with no cache; the old one
 * (version 6) and every damaged file (cut short, a record's byte changed,
 * the magic, version or a record size changed, the other record size
 * asked for, too many, empty, a list of nothing) is refused. A cache
 * alone is taken. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reference.hpp"
#include "PGSPipelineList.h"

using namespace RefPipelineList;
typedef Vulkan::Device::ComputePipelineRecord CR;
typedef Vulkan::Device::GraphicsPipelineRecord GR;

static uint64_t s_rng = 0x1f83d9abfb41bd6bull ^ 77;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return (uint32_t)(rnd64() % n); }

template <typename R> static void fill(R *r, unsigned n, unsigned distinct)
{
	for (unsigned i = 0; i < n; i++)
	{
		for (size_t b = 0; b < sizeof(R); b++)
			reinterpret_cast<uint8_t *>(&r[i])[b] = (uint8_t)rnd64();
		r[i].pipeline_hash = rnd_n(distinct);
	}
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)atoi(argv[1]) : 20000;
	unsigned fails = 0, refused = 0;
	static CR sc[80], oc[80];
	static GR sg[24], og[24];
	for (unsigned it = 0; it < n; it++)
	{
		const unsigned nsc = rnd_n(80), noc = rnd_n(80), nsg = rnd_n(24), nog = rnd_n(24);
		const unsigned distinct = 1 + rnd_n(it & 1 ? 200 : 40);
		fill(sc, nsc, distinct); fill(oc, noc, distinct); fill(sg, nsg, distinct); fill(og, nog, distinct);

		/* merged: old against new */
		static uint8_t a[PGS_LIST_HEADER + 160 * sizeof(CR) + 48 * sizeof(GR)];
		static uint8_t b[PGS_LIST_HEADER + 160 * sizeof(CR) + 48 * sizeof(GR) + 200];
		const unsigned rnc = RefPipelineList::pgs_merge_records(a + 28, (const uint8_t *)sc, nsc, (const uint8_t *)oc, noc,
		                                                       PGS_REC_COMPUTE, PGS_LIST_MAX);
		const unsigned rng = RefPipelineList::pgs_merge_records(a + 28 + rnc * sizeof(CR), (const uint8_t *)sg, nsg,
		                                                       (const uint8_t *)og, nog, PGS_REC_GRAPHICS, PGS_LIST_MAX_GFX);
		const unsigned nc = pgs_pipeline_list_merge(b + PGS_LIST_HEADER, (const uint8_t *)sc, nsc, (const uint8_t *)oc, noc,
		                                            PGS_REC_COMPUTE, PGS_LIST_MAX);
		const unsigned ng = pgs_pipeline_list_merge(b + PGS_LIST_HEADER + nc * sizeof(CR), (const uint8_t *)sg, nsg,
		                                            (const uint8_t *)og, nog, PGS_REC_GRAPHICS, PGS_LIST_MAX_GFX);
		bool bad = rnc != nc || rng != ng ||
		           memcmp(a + 28, b + PGS_LIST_HEADER, nc * sizeof(CR) + ng * sizeof(GR)) != 0;

		if (!bad && (nc || ng))
		{
			/* written, then read: the new file by the new code, lent */
			/* with a driver's cache after the records, of 0 to 200 bytes */
			const uint32_t nb = rnd_n(3) ? rnd_n(201) : 0;
			const size_t records = PGS_LIST_HEADER + nc * sizeof(CR) + ng * sizeof(GR);
			for (uint32_t k = 0; k < nb; k++)
				b[records + k] = (uint8_t)rnd_n(256);
			const size_t size = pgs_pipeline_list_finish(b, PGS_REC_COMPUTE, nc, PGS_REC_GRAPHICS, ng, nb);
			uint8_t *file = (uint8_t *)malloc(size);
			memcpy(file, b, size);
			const uint8_t *c, *g, *bl;
			unsigned pc, pg;
			size_t pb;
			if (size != records + nb ||
			    !pgs_pipeline_list_parse(file, (int64_t)size, PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
			                             PGS_LIST_MAX_GFX, &c, &pc, &g, &pg, &bl, &pb) ||
			    pb != nb || (nb ? (bl != file + records || memcmp(bl, b + records, nb)) : bl != NULL) ||
			    pc != nc || pg != ng || (nc && (c != file + PGS_LIST_HEADER || ((uintptr_t)c & 7))) ||
			    (ng && (g != file + PGS_LIST_HEADER + nc * sizeof(CR) || ((uintptr_t)g & 7))) ||
			    (nc && memcmp(c, b + PGS_LIST_HEADER, nc * sizeof(CR))) ||
			    (ng && memcmp(g, b + PGS_LIST_HEADER + nc * sizeof(CR), ng * sizeof(GR))))
				bad = true;

			/* the old file (version 6), refused; and read by the old code as it read it */
			const size_t old_size = RefPipelineList::finish(a, nc, ng);
			CR *oc2; GR *og2; unsigned onc, ong;
			if (!RefPipelineList::pgs_parse_list(a, (int64_t)old_size, &oc2, &onc, &og2, &ong) || onc != nc || ong != ng)
				bad = true;
			else
			{
				if ((nc && memcmp(oc2, c, nc * sizeof(CR))) || (ng && memcmp(og2, g, ng * sizeof(GR))))
					bad = true;
				free(oc2);
				free(og2);
			}
			if (pgs_pipeline_list_parse(a, (int64_t)old_size, PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
			                            PGS_LIST_MAX_GFX, &c, &pc, &g, &pg, &bl, &pb))
				bad = true;

			/* the list alone, as version 7 wrote it (the header's last word
			 * 0): read as one with no cache; with a cache size there, not */
			{
				uint8_t *v7 = (uint8_t *)malloc(records);
				const uint32_t seven = PGS_LIST_VERSION_NO_CACHE, zero = 0;
				memcpy(v7, file, records);
				memcpy(v7 + 4, &seven, 4);
				memcpy(v7 + 28, &zero, 4);
				if (!pgs_pipeline_list_parse(v7, (int64_t)records, PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
				                             PGS_LIST_MAX_GFX, &c, &pc, &g, &pg, &bl, &pb) ||
				    pc != nc || pg != ng || bl != NULL || pb != 0)
					bad = true;
				if (nb)
				{
					uint8_t *v7c = (uint8_t *)malloc(size);
					memcpy(v7c, file, size);
					memcpy(v7c + 4, &seven, 4);
					if (pgs_pipeline_list_parse(v7c, (int64_t)size, PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
					                            PGS_LIST_MAX_GFX, &c, &pc, &g, &pg, &bl, &pb))
						bad = true;
					free(v7c);
				}
				free(v7);
			}

			/* damaged */
			for (int d = 0; d < 9; d++)
			{
				uint8_t *dm = (uint8_t *)malloc(size);
				int64_t dsize = (int64_t)size;
				uint32_t rc = PGS_REC_COMPUTE, rg = PGS_REC_GRAPHICS, cap = PGS_LIST_MAX;
				memcpy(dm, file, size);
				switch (d)
				{
				case 0: dsize -= 1 + rnd_n(5); break;
				case 1: dm[PGS_LIST_HEADER + rnd_n((uint32_t)(records - PGS_LIST_HEADER))] ^= 1 + rnd_n(255); break;
				case 2: rc += 8; break;
				case 3: cap = nc ? nc - 1 : 0; if (!nc) dm[20] ^= 0x80; break;
				case 4: dsize = rnd_n(PGS_LIST_HEADER); break;
				case 5: dm[rnd_n(4)] ^= 1 + rnd_n(255); break;          /* magic */
				case 6: dm[4] = 6; break;                                /* the version before */
				case 7: rg += 8; break;                                  /* the other record size */
				default: dm[8 + 8 * rnd_n(2)] ^= 8; break;               /* a record size in the file */
				}
				if (pgs_pipeline_list_parse(dm, dsize, rc, rg, cap, PGS_LIST_MAX_GFX, &c, &pc, &g, &pg, &bl, &pb))
					bad = true;
				else
					refused++;
				free(dm);
			}
			free(file);
		}
		{
			/* a list of nothing, whole and consistent: refused all the same;
			 * a cache alone is taken */
			uint8_t empty[PGS_LIST_HEADER + 8];
			const uint8_t *c, *g, *bl;
			unsigned pc, pg;
			size_t pb;
			pgs_pipeline_list_finish(empty, PGS_REC_COMPUTE, 0, PGS_REC_GRAPHICS, 0, 0);
			if (pgs_pipeline_list_parse(empty, PGS_LIST_HEADER, PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
			                            PGS_LIST_MAX_GFX, &c, &pc, &g, &pg, &bl, &pb))
				bad = true;
			memset(empty + PGS_LIST_HEADER, 0x5a, 8);
			if (pgs_pipeline_list_finish(empty, PGS_REC_COMPUTE, 0, PGS_REC_GRAPHICS, 0, 8) != sizeof(empty) ||
			    !pgs_pipeline_list_parse(empty, sizeof(empty), PGS_REC_COMPUTE, PGS_REC_GRAPHICS, PGS_LIST_MAX,
			                             PGS_LIST_MAX_GFX, &c, &pc, &g, &pg, &bl, &pb) ||
			    pc || pg || c || g || bl != empty + PGS_LIST_HEADER || pb != 8)
				bad = true;
		}
		if (bad && fails++ < 5)
			printf("FAIL %u: %u/%u compute, %u/%u graphics\n", it, rnc, nc, rng, ng);
	}
	printf("%s: pgspipelinelist, %u merges (%u damaged files refused), %u differ\n", fails ? "FAIL" : "PASS", n, refused,
	       fails);
	return fails ? 1 : 0;
}
