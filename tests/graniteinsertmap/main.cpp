/* The insert-only map in C (Granite/util/insert_map.c, under
 * Util::InsertOnlyHashMap) against the C++ map it replaced
 * (insert_map_reference.hpp, cut from git).
 *
 * One thread: both maps take the same random runs -- reserved or not,
 * keys from a few to thousands, many sharing their low bits so probes
 * run long and segments seal and grow -- and must return the same
 * object for every insert and lookup, visit the same objects in the same
 * order, and make and destroy as many objects.
 *
 * Several threads: the new map alone, threads inserting and looking up
 * the same keys at once; every thread must end with the one object each
 * key has, every lookup must find a key once it is in, and every object
 * that lost a race must be destroyed, none twice. */
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#endif
#include <string.h>
#include <vector>
#include <stdint.h>
#include <thread>
#include <atomic>
#include "insert_map_reference.hpp"
#include "insert_only_hash_map.hpp"
#include "../ref_pgs_cxx/intrusive_hash_map.hpp"

/* libretro-common's aligned allocator, counted (what is live, how many
 * allocations), each block exactly the size asked so an overrun shows
 * under ASan */
static std::atomic<long> s_live, s_allocs;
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
	{
		s_live++;
		s_allocs++;
	}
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

static uint64_t s_rng = 0xBB67AE8584CAA73Bull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

static std::atomic<long> s_made[2], s_gone[2];

/* an object as the device's are: the hash after a list node */
template <int Side>
struct Obj : Util::IntrusiveHashMapEnabled<Obj<Side>>
{
	explicit Obj(uint64_t v) : value(v) { s_made[Side]++; }
	~Obj() { s_gone[Side]++; }
	uint64_t value;
};
/* and one with an alignment of its own */
template <int Side>
struct alignas(128) BigObj : Util::IntrusiveHashMapEnabled<BigObj<Side>>
{
	explicit BigObj(uint64_t v) : value(v) { s_made[Side]++; }
	~BigObj() { s_gone[Side]++; }
	uint64_t value;
	uint8_t pad[200];
};

static unsigned s_fails;
#define CHECK(c, ...) do { if (!(c) && s_fails++ < 10) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

template <template <int> class O>
static void one_thread(unsigned run)
{
	OldUtil::InsertOnlyHashMap<O<0>> *a = new OldUtil::InsertOnlyHashMap<O<0>>(rnd_n(2) ? 16 : rnd_n(1000));
	Util::InsertOnlyHashMap<O<1>> *b = new Util::InsertOnlyHashMap<O<1>>(rnd_n(2) ? 16 : rnd_n(1000));
	/* recreated with the same capacity */
	{
		size_t cap = rnd_n(2) ? 16 : 1 + rnd_n(1000);
		delete a;
		delete b;
		a = new OldUtil::InsertOnlyHashMap<O<0>>(cap);
		b = new Util::InsertOnlyHashMap<O<1>>(cap);
	}
	if (rnd_n(2))
	{
		size_t n = rnd_n(300);
		a->reserve(n);
		b->reserve(n);
	}
	const uint32_t keys = 1 + rnd_n(rnd_n(4) ? 64 : 5000);
	const uint64_t stride = rnd_n(3) ? 1 : (uint64_t)1 << (4 + rnd_n(12)); /* same low bits */
	const unsigned ops = 1 + rnd_n(6000);
	for (unsigned i = 0; i < ops && s_fails < 10; i++)
	{
		const uint64_t key = rnd_n(keys) * stride + (rnd_n(8) == 0 ? rnd64() << 32 : 0);
		const unsigned op = rnd_n(10);
		if (op < 5)
		{
			const uint64_t v = rnd64();
			O<0> *x = a->emplace_yield(key, v);
			O<1> *y = b->emplace_yield(key, v);
			CHECK(x && y && x->value == y->value && x->get_hash() == key && y->get_hash() == key,
			      "run %u op %u: insert of %llx", run, i, (unsigned long long)key);
			CHECK(((uintptr_t)y & (alignof(O<1>) - 1)) == 0, "run %u: object misaligned", run);
		}
		else if (op < 9)
		{
			O<0> *x = a->find(key);
			O<1> *y = b->find(key);
			CHECK((!x) == (!y) && (!x || x->value == y->value), "run %u op %u: lookup of %llx", run, i,
			      (unsigned long long)key);
		}
		else
		{
			std::vector<uint64_t> va, vb;
			a->for_each([&](O<0> &o) { va.push_back(o.get_hash()); va.push_back(o.value); });
			b->for_each([&](const O<1> &o) { vb.push_back(o.get_hash()); vb.push_back(o.value); });
			CHECK(va == vb, "run %u op %u: walks differ (%zu/%zu)", run, i, va.size(), vb.size());
		}
		CHECK(s_made[0] == s_made[1] && s_gone[0] == s_gone[1], "run %u op %u: objects made/destroyed differ", run, i);
	}
	if (rnd_n(2))
	{
		a->clear();
		b->clear();
		CHECK(!b->find(0) && s_gone[1] == s_made[1], "run %u: clear left objects", run);
		/* and used again after */
		O<1> *y = b->emplace_yield(7, 1);
		O<0> *x = a->emplace_yield(7, 1);
		CHECK(x && y && b->find(7) == y, "run %u: map not usable after clear", run);
	}
	delete a;
	delete b;
	CHECK(s_made[0] == s_gone[0] && s_made[1] == s_gone[1], "run %u: objects leaked or destroyed twice", run);
	CHECK(s_live == 0, "run %u: %ld allocations left after the maps went", run, (long)s_live);
}

/* Reserved room: n new keys go in allocating nothing, every object in
 * the room, aligned; one more allocates its own; all of it freed with
 * the map, and again after a clear. */
template <template <int> class O>
static void reserved(unsigned run)
{
	const size_t n = 1 + rnd_n(rnd_n(2) ? 40 : 3000);
	const uint64_t stride = rnd_n(2) ? 1 : (uint64_t)1 << (4 + rnd_n(12));
	Util::InsertOnlyHashMap<O<1>> *map = new Util::InsertOnlyHashMap<O<1>>(rnd_n(2) ? 16 : 1 + rnd_n(1000));
	map->reserve(n);
	const long allocs = s_allocs;
	std::vector<O<1> *> objs;
	for (size_t k = 0; k < n; k++)
	{
		O<1> *o = map->emplace_yield(k * stride, k);
		objs.push_back(o);
		CHECK(o && ((uintptr_t)o & (alignof(O<1>) - 1)) == 0, "reserved run %u: object misaligned", run);
	}
	CHECK(s_allocs == allocs, "reserved run %u: %ld allocations inserting %zu reserved objects", run,
	      (long)(s_allocs - allocs), n);
	/* one after another, each rounded up to its alignment (64 bytes at
	 * least) */
	const size_t align = alignof(O<1>) > 64 ? alignof(O<1>) : 64;
	const size_t room = (sizeof(O<1>) + align - 1) & ~(align - 1);
	for (size_t k = 1; k < n; k++)
		CHECK((uintptr_t)objs[k] - (uintptr_t)objs[k - 1] == room,
		      "reserved run %u: objects not packed in the room", run);
	CHECK(map->emplace_yield(n * stride, n) != nullptr && s_allocs == allocs + 1,
	      "reserved run %u: the object past the room is not its own allocation", run);
	for (size_t k = 0; k < n; k++)
		CHECK(map->find(k * stride) == objs[k], "reserved run %u: key %zu lost", run, k);
	if (rnd_n(2))
	{
		map->clear();
		CHECK(s_live == 0, "reserved run %u: %ld allocations left after clear", run, (long)s_live);
		map->reserve(n);
		const long again = s_allocs;
		O<1> *prev = nullptr;
		for (size_t k = 0; k < n; k++)
		{
			O<1> *o = map->emplace_yield(k * stride + 1, k);
			CHECK(!prev || (uintptr_t)o - (uintptr_t)prev == room, "reserved run %u: room after clear not packed",
			      run);
			prev = o;
		}
		CHECK(s_allocs == again, "reserved run %u: %ld allocations filling the room after clear", run,
		      (long)(s_allocs - again));
	}
	delete map;
	CHECK(s_live == 0 && s_made[1] == s_gone[1], "reserved run %u: %ld allocations left", run, (long)s_live);
}

static void threads(unsigned run)
{
	const unsigned nthreads = 2 + rnd_n(5);
	const uint32_t keys = 1 + rnd_n(rnd_n(2) ? 32 : 4000);
	const uint64_t stride = rnd_n(2) ? 1 : (uint64_t)1 << (4 + rnd_n(10));
	Util::InsertOnlyHashMap<Obj<1>> map(16);
	if (rnd_n(2))
		map.reserve(rnd_n(keys + 1));
	std::vector<std::vector<Obj<1> *>> got(nthreads, std::vector<Obj<1> *>(keys));
	std::atomic<unsigned> missing(0);
	const long made0 = s_made[1], gone0 = s_gone[1];
	std::vector<std::thread> ts;
	for (unsigned t = 0; t < nthreads; t++)
		ts.emplace_back([&, t]() {
			/* every key once, each thread from its own start, half of
			 * them backwards */
			const uint32_t start = (uint32_t)((0x9E3779B97F4A7C15ull * (t + 1) + run) % keys);
			for (uint32_t k = 0; k < keys; k++)
			{
				const uint32_t key = (t & 1) ? (start + keys - k) % keys : (start + k) % keys;
				Obj<1> *o = map.emplace_yield(key * stride, t);
				got[t][key] = o;
				if (map.find(key * stride) != o)
					missing++;
			}
		});
	for (auto &th : ts)
		th.join();
	CHECK(missing == 0, "threads run %u: %u lookups missed a key already in", run, (unsigned)missing);
	unsigned visited = 0;
	map.for_each([&](Obj<1> &) { visited++; });
	CHECK(visited == keys, "threads run %u: %u objects for %u keys", run, visited, keys);
	for (uint32_t k = 0; k < keys; k++)
	{
		Obj<1> *o = map.find(k * stride);
		for (unsigned t = 0; t < nthreads; t++)
			CHECK(got[t][k] == o && o, "threads run %u: key %u has two objects", run, k);
	}
	if (s_fails)
		return;
	CHECK(s_made[1] - made0 == (long)(nthreads * keys) && s_gone[1] - gone0 == (long)((nthreads - 1) * keys),
	      "threads run %u: %ld made, %ld destroyed for %u keys and %u threads", run, s_made[1] - made0,
	      s_gone[1] - gone0, keys, nthreads);
}

int main(int argc, char **argv)
{
	const unsigned runs = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 300;
	const unsigned thread_runs = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 60;
	unsigned run;
	for (run = 0; run < runs && !s_fails; run++)
	{
		if (rnd_n(4))
			one_thread<Obj>(run);
		else
			one_thread<BigObj>(run);
	}
	for (run = 0; run < runs / 3 && !s_fails; run++)
	{
		if (rnd_n(2))
			reserved<Obj>(run);
		else
			reserved<BigObj>(run);
	}
	for (run = 0; run < thread_runs && !s_fails; run++)
		threads(run);
	CHECK(s_live == 0, "%ld allocations left at the end", (long)s_live);
	printf("%s: granite insert map, %u runs against the old map, %u threaded runs, %ld objects, %u differ\n",
	       s_fails ? "FAIL" : "PASS", runs, thread_runs, (long)s_made[1], s_fails);
	return s_fails != 0;
}
