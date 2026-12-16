// pgs_upload_ring.c against GSRenderer's upload ring it replaces
// (reference.hpp, cut from git): random runs of transfers of random sizes
// (small, ring-sized, past the ring), some never closed before the next
// asks, submissions with values releasing rooms, and the GPU finishing
// them at random; every room, the counters and each offset handed out
// compared after each step, over rings of a few sizes and none.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reference.hpp"
#include "pgs_upload_ring.h"

using namespace ParallelGS;

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(uint64_t n)
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (rng >> 8) % n;
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

static void compare(const RefUploadRing &a, const pgs_upload_ring &b, int run, int step)
{
	CHECK(a.upload_ring.size == b.size && a.upload_ring.first == b.first && a.upload_ring.count == b.count &&
	          a.upload_ring.gathered == b.gathered && a.upload_ring.without_room == b.without_room,
	      "run %d step %d: ring %u/%u %u/%u %llu/%llu %llu/%llu", run, step, a.upload_ring.first, b.first,
	      a.upload_ring.count, b.count, (unsigned long long)a.upload_ring.gathered, (unsigned long long)b.gathered,
	      (unsigned long long)a.upload_ring.without_room, (unsigned long long)b.without_room);
	for (unsigned i = 0; i < a.upload_ring.count && i < b.count; i++)
	{
		const unsigned k = (a.upload_ring.first + i) % RefUploadRing::UPLOAD_RING_ROOMS;
		const RefUploadRing::UploadRingRoom &x = a.upload_ring.rooms[k];
		const pgs_upload_ring_room &y = b.rooms[k];
		CHECK(x.start == y.start && x.end == y.end && x.release_value == y.release_value && x.open == (y.open != 0),
		      "run %d step %d: room %u", run, step, k);
	}
}

int main(int argc, char **argv)
{
	const int runs = argc > 1 ? atoi(argv[1]) : 2000;
	static uint8_t base[16];
	for (int run = 0; run < runs; run++)
	{
		static const uint64_t sizes[] = { 0, 256, 4096, 65536, 8u << 20, 1000 };
		const uint64_t size = sizes[rnd(6)];
		RefUploadRing a;
		a.upload_ring.host = size ? base : nullptr;
		a.upload_ring.size = size;
		pgs_upload_ring b;
		pgs_upload_ring_init(&b, size);
		uint64_t submitted = 0, done = 0;
		for (int step = 0; step < 600; step++)
		{
			const uint64_t r = rnd(100);
			if (r < 45)
			{
				uint64_t bytes;
				switch (rnd(5))
				{
				case 0: bytes = rnd(300); break;
				case 1: bytes = 1 + rnd(size ? size / 3 + 1 : 4096); break;
				case 2: bytes = size ? size - rnd(512) % (size + 1) : 100; break;
				case 3: bytes = size + 1 + rnd(1000); break;
				default: bytes = 1 + rnd(size ? size / 16 + 1 : 4096); break;
				}
				uint8_t *pa = a.upload_ring_begin(bytes, done);
				const uint64_t ob = pgs_upload_ring_begin(&b, bytes, done);
				CHECK((pa ? uint64_t(pa - base) : PGS_UPLOAD_RING_NONE) == ob, "run %d step %d: begin %llu: %lld vs %llu",
				      run, step, (unsigned long long)bytes, pa ? (long long)(pa - base) : -1LL,
				      (unsigned long long)ob);
			}
			else if (r < 80)
			{
				a.upload_ring_end();
				pgs_upload_ring_end(&b);
			}
			else if (r < 92)
			{
				submitted++;
				a.release(submitted);
				pgs_upload_ring_release(&b, submitted);
			}
			else if (done < submitted)
				done += 1 + rnd(submitted - done);
			compare(a, b, run, step);
		}
	}
	printf("pgsuploadring: %s (%d)\n", fails ? "FAIL" : "ok", fails);
	return fails != 0;
}
