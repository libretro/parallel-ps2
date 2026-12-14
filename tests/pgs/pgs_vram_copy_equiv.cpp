/* pgs_vram_readback and pgs_vram_upload (pgs_util.c) against the
 * vram_readback/vram_upload templates they replace
 * (pgs_vram_copy_reference.hpp). Every pixel format, and some that have
 * no copy, over GS memories of 1 and 4 MiB filled at random: rects at
 * random places and of random sizes, odd widths (4-bit rows that end
 * mid-byte), rects running past x or y 2047 (wrapping) and buffers past
 * the end of memory (the mask), page strides of 0 to 32. Readbacks must
 * give the same bytes, the bytes past the rect's included; uploads the
 * same memory afterwards, and both must agree on which formats copy. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "pgs_vram_copy_reference.hpp"
#include "pgs_util.h"

using namespace ParallelGS;

static uint64_t s_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static bool reference_readback(uint32_t psm, void *out, const void *vram, uint32_t base, uint32_t stride,
                               uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t mask)
{
	switch (psm)
	{
#define PSM_CASE(p) \
	case p: pgs_vram_reference::vram_readback<p>(out, vram, base, stride, x, y, w, h, mask); return true
		PSM_CASE(PSMCT32); PSM_CASE(PSMZ32); PSM_CASE(PSMCT24); PSM_CASE(PSMZ24);
		PSM_CASE(PSMCT16); PSM_CASE(PSMCT16S); PSM_CASE(PSMZ16); PSM_CASE(PSMZ16S);
		PSM_CASE(PSMT8); PSM_CASE(PSMT8H); PSM_CASE(PSMT4); PSM_CASE(PSMT4HL); PSM_CASE(PSMT4HH);
#undef PSM_CASE
	default: return false;
	}
}

static bool reference_upload(uint32_t psm, void *vram, const void *in, uint32_t base, uint32_t stride,
                             uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t mask)
{
	switch (psm)
	{
#define PSM_CASE(p) \
	case p: pgs_vram_reference::vram_upload<p>(vram, in, base, stride, x, y, w, h, mask); return true
		PSM_CASE(PSMCT32); PSM_CASE(PSMZ32); PSM_CASE(PSMCT24); PSM_CASE(PSMZ24);
		PSM_CASE(PSMCT16); PSM_CASE(PSMCT16S); PSM_CASE(PSMZ16); PSM_CASE(PSMZ16S);
		PSM_CASE(PSMT8); PSM_CASE(PSMT8H); PSM_CASE(PSMT4); PSM_CASE(PSMT4HL); PSM_CASE(PSMT4HH);
#undef PSM_CASE
	default: return false;
	}
}

static const uint32_t s_psms[] = {
	PSMCT32, PSMZ32, PSMCT24, PSMZ24, PSMCT16, PSMCT16S, PSMZ16, PSMZ16S,
	PSMT8, PSMT8H, PSMT4, PSMT4HL, PSMT4HH,
	/* (no copy) */
	0x03, 0x2b, 0x3f,
};

static void fill(std::vector<uint8_t> &v)
{
	for (size_t i = 0; i < v.size(); i++)
		v[i] = (uint8_t)rnd();
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 6000;
	unsigned i, fails = 0, readbacks = 0, uploads = 0, pixels = 0, wraps = 0, none = 0;
	/* (the memory filled once; an upload's two copies start from it) */
	std::vector<uint8_t> vram(4u << 20), vram_old(4u << 20), vram_new(4u << 20);
	fill(vram);

	for (i = 0; i < n; i++)
	{
		const uint32_t vram_size = rnd_n(2) ? (1u << 20) : (4u << 20);
		const uint32_t psm = s_psms[rnd_n(sizeof(s_psms) / sizeof(s_psms[0]))];
		const uint32_t w = rnd_n(4) ? 1 + rnd_n(80) : 1 + rnd_n(300);
		const uint32_t h = rnd_n(4) ? 1 + rnd_n(40) : 1 + rnd_n(150);
		const uint32_t x = rnd_n(4) ? rnd_n(256) : rnd_n(2048);
		const uint32_t y = rnd_n(4) ? rnd_n(256) : rnd_n(2048);
		const uint32_t base = rnd_n(3) ? rnd_n(vram_size / 256) : rnd_n(1u << 14);
		const uint32_t stride = rnd_n(8) ? 1 + rnd_n(16) : rnd_n(33);
		/* room for a 32-bit pixel per pixel, and slack past it */
		const size_t buf = (size_t)w * h * 4 + 64;
		std::vector<uint8_t> in(buf), out_old(buf), out_new(buf);
		bool has_old, has_new;

		fill(in);
		fill(out_old);
		out_new = out_old;
		if (x + w > 2048 || y + h > 2048)
			wraps++;

		if (rnd_n(2))
		{
			has_old = reference_readback(psm, out_old.data(), vram.data(), base, stride, x, y, w, h, vram_size - 1);
			has_new = pgs_vram_readback(out_new.data(), vram.data(), psm, base, stride, x, y, w, h, vram_size - 1) != 0;
			readbacks++;
			if (has_old != has_new || out_old != out_new)
			{
				if (fails++ < 10)
					printf("FAIL readback psm 0x%x %ux%u at %u,%u base %u stride %u (%s)\n", psm, w, h, x, y, base,
					       stride, has_old != has_new ? "which formats copy" : "bytes");
			}
		}
		else
		{
			memcpy(vram_old.data(), vram.data(), vram_size);
			memcpy(vram_new.data(), vram.data(), vram_size);
			has_old = reference_upload(psm, vram_old.data(), in.data(), base, stride, x, y, w, h, vram_size - 1);
			has_new = pgs_vram_upload(vram_new.data(), in.data(), psm, base, stride, x, y, w, h, vram_size - 1) != 0;
			uploads++;
			if (has_old != has_new || memcmp(vram_old.data(), vram_new.data(), vram_size) != 0)
			{
				if (fails++ < 10)
					printf("FAIL upload psm 0x%x %ux%u at %u,%u base %u stride %u (%s)\n", psm, w, h, x, y, base,
					       stride, has_old != has_new ? "which formats copy" : "memory");
			}
		}
		if (has_old)
			pixels += w * h;
		else
			none++;
	}
	printf("%s: pgs_vram_copy, %u readbacks and %u uploads (%u pixels, %u wrapping, %u in formats with no copy), "
	       "%u differ\n",
	       fails ? "FAIL" : "PASS", readbacks, uploads, pixels, wraps, none, fails);
	return fails != 0;
}
