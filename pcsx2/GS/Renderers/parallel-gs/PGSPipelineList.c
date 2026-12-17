/* SPDX-License-Identifier: LGPL-3.0+ */

/* paraLLEl-GS's list of the pipelines in use (PGSPipelineList.h). */

#include <stdlib.h>
#include <string.h>
#include <encodings/crc32.h>

#include "PGSPipelineList.h"

static uint32_t pgs_list_rd32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

int pgs_pipeline_list_parse(const uint8_t *data, int64_t size, uint32_t rec_compute, uint32_t rec_graphics,
	uint32_t max_compute, uint32_t max_graphics, const uint8_t **compute, unsigned *num_compute,
	const uint8_t **graphics, unsigned *num_graphics, const uint8_t **cache, size_t *cache_size)
{
	uint32_t version, nc, ng, nb;
	size_t bc, bg;

	*compute = NULL;
	*graphics = NULL;
	*cache = NULL;
	*num_compute = 0;
	*num_graphics = 0;
	*cache_size = 0;
	if (size < (int64_t)PGS_LIST_HEADER || pgs_list_rd32(data) != PGS_LIST_MAGIC)
		return 0;
	version = pgs_list_rd32(data + 4);
	nb = pgs_list_rd32(data + 28);
	if ((version != PGS_LIST_VERSION && (version != PGS_LIST_VERSION_NO_CACHE || nb != 0)) ||
	    pgs_list_rd32(data + 8) != rec_compute || pgs_list_rd32(data + 16) != rec_graphics)
		return 0;
	nc = pgs_list_rd32(data + 12);
	ng = pgs_list_rd32(data + 20);
	if ((nc == 0 && ng == 0 && nb == 0) || nc > max_compute || ng > max_graphics)
		return 0;
	bc = (size_t)nc * rec_compute;
	bg = (size_t)ng * rec_graphics;
	if (size != (int64_t)(PGS_LIST_HEADER + bc + bg + nb) ||
	    encoding_crc32(0, data + PGS_LIST_HEADER, bc + bg) != pgs_list_rd32(data + 24))
		return 0;
	if (nc)
		*compute = data + PGS_LIST_HEADER;
	if (ng)
		*graphics = data + PGS_LIST_HEADER + bc;
	if (nb)
		*cache = data + PGS_LIST_HEADER + bc + bg;
	*num_compute = nc;
	*num_graphics = ng;
	*cache_size = nb;
	return 1;
}

typedef struct pgs_list_key
{
	uint64_t hash;
	unsigned index;
} pgs_list_key;

static int pgs_list_compare_key(const void *a, const void *b)
{
	const pgs_list_key *x = (const pgs_list_key *)a;
	const pgs_list_key *y = (const pgs_list_key *)b;
	if (x->hash != y->hash)
		return x->hash < y->hash ? -1 : 1;
	return x->index < y->index ? -1 : (x->index > y->index ? 1 : 0);
}

unsigned pgs_pipeline_list_merge(uint8_t *out, const uint8_t *added, unsigned num_new, const uint8_t *old,
	unsigned num_old, uint32_t rec, unsigned max)
{
	const unsigned total = num_new + num_old;
	pgs_list_key *keys;
	uint8_t *keep;
	unsigned i, kept = 0;

	if (!total)
		return 0;
	keys = (pgs_list_key *)malloc(total * sizeof(*keys));
	keep = (uint8_t *)calloc(total, 1);
	if (keys && keep)
	{
		for (i = 0; i < total; i++)
		{
			const uint8_t *r = i < num_new ? added + (size_t)i * rec : old + (size_t)(i - num_new) * rec;
			memcpy(&keys[i].hash, r + 8, 8);
			keys[i].index = i;
		}
		/* by hash, then by place: the first of each hash is kept */
		qsort(keys, total, sizeof(*keys), pgs_list_compare_key);
		for (i = 0; i < total; i++)
			if (i == 0 || keys[i].hash != keys[i - 1].hash)
				keep[keys[i].index] = 1;
		for (i = 0; i < total && kept < max; i++)
		{
			if (!keep[i])
				continue;
			memcpy(out + (size_t)kept * rec, i < num_new ? added + (size_t)i * rec : old + (size_t)(i - num_new) * rec,
			       rec);
			kept++;
		}
	}
	free(keys);
	free(keep);
	return kept;
}

size_t pgs_pipeline_list_finish(uint8_t *out, uint32_t rec_compute, unsigned num_compute, uint32_t rec_graphics,
	unsigned num_graphics, uint32_t cache_size)
{
	const size_t body = (size_t)num_compute * rec_compute + (size_t)num_graphics * rec_graphics;
	uint32_t header[8];
	header[0] = PGS_LIST_MAGIC;
	header[1] = PGS_LIST_VERSION;
	header[2] = rec_compute;
	header[3] = num_compute;
	header[4] = rec_graphics;
	header[5] = num_graphics;
	header[6] = encoding_crc32(0, out + PGS_LIST_HEADER, body);
	header[7] = cache_size;
	memcpy(out, header, sizeof(header));
	return PGS_LIST_HEADER + body + cache_size;
}
