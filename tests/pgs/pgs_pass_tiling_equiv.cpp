/* pgs_coarse_tile_size_log2, pgs_write_mask_is_16bit_channel_slice and
 * pgs_instance_sampling_rate (pgs_util.c) against the stretch of
 * flush_render_pass they replace (pgs_pass_tiling_reference.hpp).
 *
 * Tiling: 1 to 32 instances, the last one sometimes still empty (never
 * grown), boxes from a pixel to the whole 2048 square, 1 to a million
 * primitives -- costs on every side of the thresholds, products that
 * wrap a uint32 as the original's do, lists past 48 MiB that grow the
 * tiles -- with and without vertical super-sampling; and primitive
 * counts that put a cost or a list size exactly on each threshold.
 * Sampling: every format, write masks of all, none, whole channels and
 * slices of them, channel shuffles flagged or not, Z feedback and
 * writes, depth on the frame's own page or not, super-sampled textures,
 * field-aware rendering, rates of 0 to 2. The tile size, the instance
 * count left, the rates and the shuffle flag must match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pgs_pass_tiling_reference.hpp"
#include "pgs_util.h"

using namespace pgs_pass_tiling_reference;

static uint64_t s_rng = 0x5851F42D4C957F2Dull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static unsigned s_fails;
static unsigned s_tile_sizes[16];

static void check_tiling(unsigned i)
{
	static RenderPassState rps;
	uint32_t num_old, num_new, t_old, t_new, k;
	const uint32_t prims = rnd_n(4) ? 1 + rnd_n(rnd_n(2) ? 1000 : 1u << 20) : 1 + rnd_n(64);
	const uint32_t sy = rnd_n(3) ? 0 : 1 + rnd_n(2);

	rps = RenderPassState();
	rps.num_instances = 1 + rnd_n(rnd_n(2) ? 4 : 32);
	for (k = 0; k < rps.num_instances; k++)
	{
		const int32_t x = (int32_t)rnd_n(rnd_n(2) ? 64 : 2048), y = (int32_t)rnd_n(rnd_n(2) ? 64 : 2048);
		const int32_t w = (int32_t)rnd_n(rnd_n(3) ? 64 : 2048), h = (int32_t)rnd_n(rnd_n(3) ? 64 : 2048);
		ivec4 b = { x, y, x + w > 2047 ? 2047 : x + w, y + h > 2047 ? 2047 : y + h };
		rps.instances[k].bb = b;
	}
	if (rps.num_instances > 1 && rnd_n(3) == 0)
	{
		/* the last one added but never grown */
		ivec4 empty = { INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN };
		rps.instances[rps.num_instances - 1].bb = empty;
	}

	t_old = coarse_tile_size_log2(rps, prims, sy, num_old);
	/* (the C++ side drops the empty last instance first, as before) */
	num_new = rps.num_instances;
	if (rps.instances[num_new - 1].bb.z < 0)
		num_new--;
	t_new = pgs_coarse_tile_size_log2(&rps.instances[0].bb, sizeof(rps.instances[0]), num_new, prims, sy);
	s_tile_sizes[t_old & 15]++;
	if ((t_old != t_new || num_old != num_new) && s_fails++ < 10)
		printf("FAIL %u: tiles %u against %u (%u instances, %u primitives)\n", i, t_old, t_new, num_new, prims);
}

/* One 8x8-pixel instance (a single tile at every size) with the
 * primitive counts that land a cost or a list size exactly on a
 * threshold, and one either side. */
static void check_tiling_edges(void)
{
	static const uint32_t counts[] = {
		10 * 1000, 10 * 1000 * 1000, 100 * 1000 * 1000, /* the cost thresholds */
		24u * 1024u * 1024u,                            /* a list of exactly 48 MiB */
	};
	static RenderPassState rps;
	const ivec4 tile = { 0, 0, 7, 7 };
	uint32_t c, d, sy, num_old;
	for (c = 0; c < sizeof(counts) / sizeof(counts[0]); c++)
		for (d = 0; d < 3; d++)
			for (sy = 0; sy < 2; sy++)
			{
				const uint32_t prims = counts[c] + d - 1;
				uint32_t t_old, t_new;
				rps = RenderPassState();
				rps.num_instances = 1;
				rps.instances[0].bb = tile;
				t_old = coarse_tile_size_log2(rps, prims, sy, num_old);
				t_new = pgs_coarse_tile_size_log2(&rps.instances[0].bb, sizeof(rps.instances[0]), 1, prims, sy);
				if (t_old != t_new && s_fails++ < 10)
					printf("FAIL edge: %u primitives, y rate %u: tiles %u against %u\n", prims, sy, t_old, t_new);
			}
}

static void check_sampling(unsigned i)
{
	static const uint32_t psms[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16, PSMZ16S };
	static const uint32_t masks[] = { 0xffffffu, 0, 0xff0000u, 0x00ff00u, 0x0000ffu, 0x3fffu, 0xf8f8f8u, 0x070707u };
	RenderPassState rps;
	Instance inst;
	PassInstance pass;
	const uint32_t vram_size = rnd_n(2) ? 4u << 20 : 8u << 20;
	const uint32_t rx = rnd_n(3), ry = rnd_n(3);
	const bool sst = rnd_n(2) != 0;
	uint32_t nx = rx, ny = ry;
	int shuffle;

	rps = RenderPassState();
	inst = Instance();
	rps.field_aware_rendering = rnd_n(4) == 0;
	rps.tex_infos_has_super_samples = rnd_n(2) != 0;
	inst.frame.bits = ((uint64_t)rnd() << 32) | rnd();
	inst.zbuf.bits = ((uint64_t)rnd() << 32) | rnd();
	inst.frame.desc.PSM = psms[rnd_n(8)];
	if (rnd_n(2))
		inst.zbuf.desc.ZBP = inst.frame.desc.FBP + (rnd_n(2) ? 0 : (vram_size >> 13));
	inst.color_write_mask = rnd_n(3) ? masks[rnd_n(8)] : rnd();
	inst.z_write = rnd_n(2) != 0;
	inst.z_feedback = rnd_n(3) == 0;
	inst.has_channel_shuffle = rnd_n(4) == 0;

	instance_sampling(rps, inst, pass, rx, ry, sst, vram_size);

	shuffle = inst.has_channel_shuffle ||
	          pgs_write_mask_is_16bit_channel_slice(inst.frame.desc.PSM, inst.color_write_mask);
	pgs_instance_sampling_rate(rps.field_aware_rendering || (sst && rps.tex_infos_has_super_samples), shuffle,
	                           inst.z_feedback,
	                           inst.z_write && inst.zbuf.desc.page(vram_size) == inst.frame.desc.page(vram_size), &nx,
	                           &ny);
	if ((pass.channel_shuffle != (shuffle != 0) || pass.sampling_rate_x_log2 != nx || pass.sampling_rate_y_log2 != ny) &&
	    s_fails++ < 10)
		printf("FAIL %u: sampling %u,%u shuffle %d against %u,%u shuffle %d\n", i, pass.sampling_rate_x_log2,
		       pass.sampling_rate_y_log2, (int)pass.channel_shuffle, nx, ny, shuffle);
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200000;
	unsigned i;
	check_tiling_edges();
	for (i = 0; i < n; i++)
	{
		check_tiling(i);
		check_sampling(i);
	}
	printf("%s: pgs_pass_tiling, %u render passes (tiles of 2^3..2^9: %u %u %u %u %u %u %u) and %u instances, "
	       "%u differ\n",
	       s_fails ? "FAIL" : "PASS", n, s_tile_sizes[3], s_tile_sizes[4], s_tile_sizes[5], s_tile_sizes[6],
	       s_tile_sizes[7], s_tile_sizes[8], s_tile_sizes[9], n, s_fails);
	return s_fails != 0;
}
