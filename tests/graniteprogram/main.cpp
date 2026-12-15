/* A program's pipelines in C (Granite/vulkan/program_pipelines.c)
 * against the C++ program they replaced (program_reference.hpp, cut from
 * git). Both take the same random runs: pipelines looked up, added (and
 * the one already there returned), built ahead and staged (and destroyed
 * when the table or the staged set has one), taken out of the staged set,
 * room reserved or not, then the program destroyed. Every answer must be
 * the same, and so must every pipeline destroyed, in the same order;
 * nothing may be left allocated after. */
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#endif
#include <string.h>
#include <vector>
#include "program_reference.hpp"
#include "program_pipelines.h"

/* (program_pipelines.c logs a driver that fails to make a pipeline) */
extern "C" void pgs_log(int, const char *, ...) {}

/* libretro-common's aligned allocator, counted, exact sizes for ASan */
static long s_live;
extern "C" void *memalign_alloc(size_t boundary, size_t size)
{
	void *p = NULL;
#ifdef _WIN32
	p = _aligned_malloc(size ? size : 1, boundary);
#else
	if (posix_memalign(&p, boundary < sizeof(void *) ? sizeof(void *) : boundary, size ? size : 1))
		p = NULL;
#endif
	if (p)
		s_live++;
	return p;
}
extern "C" void memalign_free(void *ptr)
{
	if (!ptr)
		return;
	s_live--;
#ifdef _WIN32
	_aligned_free(ptr);
#else
	free(ptr);
#endif
}

static uint64_t s_rng = 0xA54FF53A5F1D36F1ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

static int s_side;
static std::vector<uint64_t> s_destroyed[2];
static VKAPI_ATTR void VKAPI_CALL fake_destroy(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks *)
{
	s_destroyed[s_side].push_back((uintptr_t)device);
	s_destroyed[s_side].push_back((uint64_t)(uintptr_t)pipeline);
}

static unsigned s_fails;
#define CHECK(c, ...) do { if (!(c) && s_fails++ < 10) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static bool same(const Old::Pipeline &a, const granite_pipeline &b)
{
	return a.pipeline == b.pipeline && a.dynamic_mask == b.dynamic_mask;
}

int main(int argc, char **argv)
{
	const unsigned runs = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 400;
	unsigned run, ops_total = 0;
	static VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkDestroyPipeline = fake_destroy;
	for (run = 0; run < runs && !s_fails; run++)
	{
		Old::Device dev = { (VkDevice)(uintptr_t)0x77, &table };
		Old::OldProgram *a = new Old::OldProgram(&dev);
		granite_program_pipelines b;
		granite_program_pipelines_init(&b);
		s_destroyed[0].clear();
		s_destroyed[1].clear();
		if (rnd_n(2))
		{
			const size_t n = rnd_n(rnd_n(2) ? 20 : 2000);
			a->reserve_pipelines(n);
			granite_program_pipelines_reserve(&b, n);
		}
		const uint32_t keys = 1 + rnd_n(rnd_n(3) ? 40 : 3000);
		const unsigned ops = 1 + rnd_n(5000);
		uint64_t next_pipeline = 0x1000;
		for (unsigned i = 0; i < ops && !s_fails; i++, ops_total++)
		{
			const uint64_t key = (uint64_t)rnd_n(keys) * (rnd_n(2) ? 1 : 0x100000001ull);
			Old::Pipeline p = { (VkPipeline)(uintptr_t)(next_pipeline++), (uint32_t)rnd64() };
			const granite_pipeline q = { p.pipeline, p.dynamic_mask };
			switch (rnd_n(5))
			{
			case 0:
			{
				s_side = 0; Old::Pipeline x = a->get_pipeline(key);
				s_side = 1; granite_pipeline y = granite_program_pipelines_get(&b, key);
				CHECK(same(x, y), "run %u op %u: get %llx", run, i, (unsigned long long)key);
				break;
			}
			case 1:
			{
				s_side = 0; Old::Pipeline x = a->add_pipeline(key, p);
				s_side = 1; granite_pipeline y = granite_program_pipelines_add(&b, key, q);
				CHECK(same(x, y), "run %u op %u: add %llx", run, i, (unsigned long long)key);
				break;
			}
			case 2:
				s_side = 0; a->stage_pipeline(key, p);
				s_side = 1; granite_program_pipelines_stage(&b, key, q, dev.dev, &table);
				break;
			case 3:
			{
				s_side = 0; Old::Pipeline x = a->take_staged_pipeline(key);
				s_side = 1; granite_pipeline y = granite_program_pipelines_take_staged(&b, key);
				CHECK(same(x, y), "run %u op %u: take %llx", run, i, (unsigned long long)key);
				break;
			}
			default:
				s_side = 0; bool x = a->has_pipeline(key);
				s_side = 1; bool y = granite_program_pipelines_has(&b, key) != 0;
				CHECK(x == y, "run %u op %u: has %llx", run, i, (unsigned long long)key);
				break;
			}
			CHECK(s_destroyed[0] == s_destroyed[1], "run %u op %u: destroyed differ", run, i);
		}
		s_side = 0; delete a;
		s_side = 1; granite_program_pipelines_destroy(&b, dev.dev, &table);
		CHECK(s_destroyed[0] == s_destroyed[1], "run %u: destroyed with the program differ (%zu/%zu)", run,
		      s_destroyed[0].size() / 2, s_destroyed[1].size() / 2);
		CHECK(s_live == 0, "run %u: %ld allocations left", run, s_live);
	}
	printf("%s: granite program pipelines, %u runs, %u operations, %u differ\n", s_fails ? "FAIL" : "PASS", run,
	       ops_total, s_fails);
	return s_fails != 0;
}
