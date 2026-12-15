/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRendererPGS's pipeline list as it was before PGSPipelineList.c
 * (GS/Renderers/parallel-gs/GSRendererPGS.cpp, cut from git): parsed
 * into copies, merged, and written with a 28-byte version 6 header. The
 * records are stand-ins of the compute and graphics records' sizes.
 * tests/pgspipelinelist holds the C to it. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <encodings/crc32.h>

namespace RefPipelineList
{
#define PGS_LIST_MAGIC_OLD 0x4c534750u
#define PGS_LIST_MAGIC PGS_LIST_MAGIC_OLD
#define PGS_LIST_VERSION 6u
#define PGS_LIST_HEADER 28u
#define PGS_LIST_MAX 64u
#define PGS_LIST_MAX_GFX 16u
namespace Vulkan
{
struct Device
{
	struct ComputePipelineRecord { uint64_t program_hash, pipeline_hash; uint32_t words[20]; };
	struct GraphicsPipelineRecord { uint64_t program_hash, pipeline_hash, render_pass_hash; uint32_t words[40]; };
};
}
#define PGS_REC_COMPUTE ((uint32_t)sizeof(Vulkan::Device::ComputePipelineRecord))
#define PGS_REC_GRAPHICS ((uint32_t)sizeof(Vulkan::Device::GraphicsPipelineRecord))
#define LOGW(...)
static uint32_t pgs_rd32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}
static bool pgs_parse_list(const uint8_t *data, int64_t size,
                           Vulkan::Device::ComputePipelineRecord **compute, unsigned *num_compute,
                           Vulkan::Device::GraphicsPipelineRecord **graphics, unsigned *num_graphics)
{
	uint32_t nc, ng;
	size_t bc, bg;

	*compute      = nullptr;
	*graphics     = nullptr;
	*num_compute  = 0;
	*num_graphics = 0;
	if (size < (int64_t)PGS_LIST_HEADER || pgs_rd32(data) != PGS_LIST_MAGIC
	    || pgs_rd32(data + 4) != PGS_LIST_VERSION
	    || pgs_rd32(data + 8) != PGS_REC_COMPUTE || pgs_rd32(data + 16) != PGS_REC_GRAPHICS)
		return false;
	nc = pgs_rd32(data + 12);
	ng = pgs_rd32(data + 20);
	if ((nc == 0 && ng == 0) || nc > PGS_LIST_MAX || ng > PGS_LIST_MAX_GFX)
		return false;
	bc = (size_t)nc * PGS_REC_COMPUTE;
	bg = (size_t)ng * PGS_REC_GRAPHICS;
	if (size != (int64_t)(PGS_LIST_HEADER + bc + bg)
	    || encoding_crc32(0, data + PGS_LIST_HEADER, bc + bg) != pgs_rd32(data + 24))
		return false;
	if (nc && !(*compute = static_cast<Vulkan::Device::ComputePipelineRecord *>(malloc(bc))))
		return false;
	if (ng && !(*graphics = static_cast<Vulkan::Device::GraphicsPipelineRecord *>(malloc(bg))))
	{
		free(*compute);
		*compute = nullptr;
		return false;
	}
	if (nc)
		memcpy(*compute, data + PGS_LIST_HEADER, bc);
	if (ng)
		memcpy(*graphics, data + PGS_LIST_HEADER + bc, bg);
	*num_compute  = nc;
	*num_graphics = ng;
	return true;
}
struct pgs_list_key
{
	uint64_t hash;
	unsigned index;
};

static int pgs_compare_key(const void *a, const void *b)
{
	const pgs_list_key *x = static_cast<const pgs_list_key *>(a);
	const pgs_list_key *y = static_cast<const pgs_list_key *>(b);
	if (x->hash != y->hash)
		return x->hash < y->hash ? -1 : 1;
	return x->index < y->index ? -1 : (x->index > y->index ? 1 : 0);
}
static unsigned pgs_merge_records(uint8_t *out, const uint8_t *added, unsigned num_new,
                                  const uint8_t *old, unsigned num_old, uint32_t rec, unsigned max)
{
	const unsigned total = num_new + num_old;
	pgs_list_key *keys;
	uint8_t *keep;
	unsigned i, kept = 0;

	if (!total)
		return 0;
	keys = static_cast<pgs_list_key *>(malloc(total * sizeof(*keys)));
	keep = static_cast<uint8_t *>(calloc(total, 1));
	if (keys && keep)
	{
		for (i = 0; i < total; i++)
		{
			const uint8_t *r = i < num_new ? added + (size_t)i * rec : old + (size_t)(i - num_new) * rec;
			memcpy(&keys[i].hash, r + 8, 8);
			keys[i].index = i;
		}
		qsort(keys, total, sizeof(*keys), pgs_compare_key);
		for (i = 0; i < total; i++)
			if (i == 0 || keys[i].hash != keys[i - 1].hash)
				keep[keys[i].index] = 1;
		for (i = 0; i < total && kept < max; i++)
		{
			if (!keep[i])
				continue;
			memcpy(out + (size_t)kept * rec,
			       i < num_new ? added + (size_t)i * rec : old + (size_t)(i - num_new) * rec, rec);
			kept++;
		}
	}
	free(keys);
	free(keep);
	return kept;
}

/* the header save_pipelines wrote */
static size_t finish(uint8_t *out, unsigned nc, unsigned ng)
{
		const size_t body = (size_t)nc * PGS_REC_COMPUTE + (size_t)ng * PGS_REC_GRAPHICS;
	uint32_t header[7];
	header[0] = PGS_LIST_MAGIC;
	header[1] = PGS_LIST_VERSION;
	header[2] = PGS_REC_COMPUTE;
	header[3] = nc;
	header[4] = PGS_REC_GRAPHICS;
	header[5] = ng;
	header[6] = encoding_crc32(0, out + PGS_LIST_HEADER, body);
	memcpy(out, header, sizeof(header));
	return PGS_LIST_HEADER + body;
}
#undef PGS_LIST_MAGIC
#undef PGS_LIST_VERSION
#undef PGS_LIST_HEADER
}
