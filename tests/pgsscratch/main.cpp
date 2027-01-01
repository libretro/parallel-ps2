// pgs_scratch_pool.c against GSRenderer's retired scratch it replaces
// (reference.hpp, cut from git): random runs of scratch buffers of a few
// kinds and sizes set aside (past the pool's room too), taken back by
// size and kind, submissions with values and the GPU finishing them;
// the buffers kept in order, every reference count and each buffer taken
// compared after each step, and nothing left referenced at the end.
#include <stdio.h>
#include <stdlib.h>
#include "reference.hpp"
#include "pgs_scratch_pool.h"
#include "pgs_flush_pressure.h"

using namespace ParallelGS;

enum { MAX_BUFFERS = 1 << 15 };
static ref::Buffer a_buf[MAX_BUFFERS];
struct BBuffer { int refs; };
static BBuffer b_buf[MAX_BUFFERS];
static int n_buf;

static void b_release(void *p) { static_cast<BBuffer *>(p)->refs--; }

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(uint64_t n)
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (rng >> 8) % n;
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)
static int id_a(const ref::Buffer *p) { return p ? int(p - a_buf) : -1; }
static int id_b(const void *p) { return p ? int(static_cast<const BBuffer *>(p) - b_buf) : -1; }

static void compare(const ref::Pool &a, const pgs_scratch_pool &b, int step)
{
	CHECK(a.retired_scratch.size() == b.count, "step %d: %zu kept vs %u", step, a.retired_scratch.size(), b.count);
	for (unsigned i = 0; i < b.count && i < a.retired_scratch.size(); i++)
	{
		const auto &x = a.retired_scratch[i];
		const pgs_retired_scratch &y = b.retired[i];
		CHECK(id_a(x.buffer.p) == id_b(y.buffer) && x.size == y.size && uint32_t(x.domain) == y.kind &&
		          x.release_value == y.release_value,
		      "step %d: kept %u", step, i);
	}
	for (int i = 0; i < n_buf; i++)
		CHECK(a_buf[i].refs == b_buf[i].refs && a_buf[i].refs >= 0, "step %d: buffer %d refs %d vs %d", step, i,
		      a_buf[i].refs, b_buf[i].refs);
}

int main(int argc, char **argv)
{
	const int runs = argc > 1 ? atoi(argv[1]) : 400;
	const uint64_t budget = 100000000;
	CHECK(!pgs_flush_pressure(0, budget, 65535, 1023, budget - 1, 99999999, 16383, 4095), "early submission");
	CHECK(pgs_flush_pressure(0, budget, 65536, 0, 0, 0, 0, 0), "primitive ceiling");
	CHECK(pgs_flush_pressure(1, budget, 4096, 0, 0, 0, 0, 0), "device addresses");
	CHECK(pgs_flush_pressure(0, budget - 1, 4096, 0, 0, 0, 0, 0), "small budget");
	CHECK(pgs_flush_pressure(0, budget, 0, 1024, 0, 0, 0, 0), "pass pressure");
	CHECK(pgs_flush_pressure(0, budget, 0, 0, budget, 0, 0, 0), "image pressure");
	CHECK(pgs_flush_pressure(0, budget, 0, 0, 0, 100000000, 0, 0), "scratch pressure");
	CHECK(pgs_flush_pressure(0, budget, 0, 0, 0, 0, 16384, 0), "copy pressure");
	CHECK(pgs_flush_pressure(0, budget, 0, 0, 0, 0, 0, 4096), "palette pressure");
	static const uint64_t sizes[] = { 32u << 20, 48u << 20, 64u << 20, 1000 };
	for (int run = 0; run < runs; run++)
	{
		ref::Pool a;
		pgs_scratch_pool b;
		pgs_scratch_pool_init(&b, 4);
		n_buf = 0;
		uint64_t submitted = 0, done = 0;
		for (int step = 0; step < 400 && n_buf < MAX_BUFFERS - 2; step++)
		{
			const uint64_t r = rnd(100);
			const ref::Vulkan::BufferDomain domain = ref::Vulkan::BufferDomain(rnd(3));
			if (r < 40)
			{
				/* a full scratch set aside (sometimes one without a buffer) */
				ref::Scratch s;
				s.size = sizes[rnd(4)];
				s.offset = 0;
				void *bb = nullptr;
				if (rnd(8))
				{
					a_buf[n_buf].refs = 1;
					b_buf[n_buf].refs = 1;
					s.buffer = ref::BufferHandle(&a_buf[n_buf]);
					bb = &b_buf[n_buf];
					n_buf++;
				}
				a.retire_scratch(s, domain);
				pgs_scratch_pool_retire(&b, bb, s.size, uint32_t(domain), b_release);
			}
			else if (r < 70)
			{
				const uint64_t want = sizes[rnd(4)] - rnd(2);
				ref::BufferHandle x = a.take_retired_scratch(want, domain, done);
				void *y = pgs_scratch_pool_take(&b, want, uint32_t(domain), done);
				CHECK(id_a(x.p) == id_b(y), "step %d: took %d vs %d", step, id_a(x.p), id_b(y));
				/* the taken one used, then dropped */
				if (y)
					b_release(y);
			}
			else if (r < 85)
			{
				submitted++;
				a.release(submitted);
				pgs_scratch_pool_release(&b, submitted);
			}
			else if (done < submitted)
				done += 1 + rnd(submitted - done);
			compare(a, b, step);
		}
		a.retired_scratch.clear();
		pgs_scratch_pool_clear(&b, b_release);
		compare(a, b, -1);
		for (int i = 0; i < n_buf; i++)
			CHECK(b_buf[i].refs == 0, "run %d: buffer %d leaked: %d", run, i, b_buf[i].refs);
	}
	printf("pgsscratch: %s (%d)\n", fails ? "FAIL" : "ok", fails);
	return fails != 0;
}
