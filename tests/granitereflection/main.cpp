/* What was left of Granite's shader.cpp, now C: the reflection reader
 * (granite_resource_layout_read, pipeline_layout.c) and a pipeline
 * layout's binder layout (granite_binder_layout_init,
 * descriptor_binder.c), against the code they replaced
 * (reflection_reference.hpp, cut from git). Blobs of every size around
 * the right one, with the magic right or off by one bit, the version
 * right or not: the same answer and the same layout after. Binder
 * layouts from random hashes, masks and allocators: the same fields. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reflection_reference.hpp"
#include "pipeline_layout.h"
#include "descriptor_binder.h"

extern "C" void pgs_log(int, const char *, ...) {}
/* (the binder's flush asks for sets; nothing here flushes) */
extern "C" VkDescriptorSet granite_descriptor_allocator_request(granite_descriptor_allocator *, uint32_t, uint32_t)
{
	abort();
}

static uint64_t s_rng = 0x510E527FADE682D1ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200000;
	unsigned i, fails = 0, read = 0;
	static uint8_t blob[512];
	for (i = 0; i < n; i++)
	{
		const size_t right = sizeof(Old::Layout) + 8;
		size_t size = rnd_n(4) ? right : right - 4 + rnd_n(9);
		if (rnd_n(50) == 0)
			size = rnd_n(sizeof(blob));
		for (size_t k = 0; k < sizeof(blob); k++)
			blob[k] = (uint8_t)rnd64();
		const uint16_t magic[4] = { 'G', 'R', 'A', Old::Layout::Version };
		memcpy(blob, magic, sizeof(magic));
		if (rnd_n(4) == 0)
			blob[rnd_n(8)] ^= (uint8_t)(1u << rnd_n(8));
		Old::Layout a, b;
		memset(&a, 0x33, sizeof(a));
		memset(&b, 0x33, sizeof(b));
		const bool x = Old::old_unserialize(&a, blob, size);
		const bool y = granite_resource_layout_read(&b, sizeof(b), blob, size, Old::Layout::Version) != 0;
		read += x;
		if ((x != y || memcmp(&a, &b, sizeof(a))) && fails++ < 10)
			printf("FAIL %u: size %zu, %d/%d\n", i, size, x, y);
		/* another version is a mismatch */
		if (granite_resource_layout_read(&b, sizeof(b), blob, size, Old::Layout::Version + 1 + rnd_n(3)) && fails++ < 10)
			printf("FAIL %u: read with the wrong version\n", i);
	}
	for (i = 0; i < n / 10; i++)
	{
		static granite_descriptor_allocator allocs[4];
		Old::Allocator sa[4];
		Old::Allocator *sp[4];
		granite_descriptor_allocator *ap[4];
		for (int s = 0; s < 4; s++)
		{
			sa[s].a = &allocs[rnd_n(4)];
			sp[s] = &sa[s];
			ap[s] = sa[s].a;
		}
		Old::Combined c = { rnd64(), (uint32_t)rnd64() & 0xf, (uint32_t)rnd64() & 0xf };
		granite_pipeline_layout pl;
		memset(&pl, 0, sizeof(pl));
		const uint64_t hash = rnd64();
		granite_binder_layout a, b;
		memset(&a, 0x44, sizeof(a));
		memset(&b, 0x44, sizeof(b));
		Old::old_binder_layout(a, hash, c, pl, sp);
		granite_binder_layout_init(&b, hash, c.push_constant_layout_hash, &pl, ap, c.descriptor_set_mask,
		                           c.bindless_descriptor_set_mask);
		if (memcmp(&a, &b, sizeof(a)) && fails++ < 10)
			printf("FAIL binder layout %u\n", i);
	}
	printf("%s: granite reflection, %u blobs (%u read), %u binder layouts, %u differ\n", fails ? "FAIL" : "PASS", n, read,
	       n / 10, fails);
	return fails != 0;
}
