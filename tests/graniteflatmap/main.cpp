/* The flat map in C (Granite/util/flat_map.c, under Util::FlatMap)
 * against the intrusive map it replaced (flat_map_reference.hpp, cut
 * from git) and a plain model. All three take the same random runs --
 * finds, inserts that set an entry's value (as emplace_replace did),
 * erases, clears, walks -- over keys from a few to thousands, many
 * sharing the bits a probe starts from so runs are long and erasing
 * shifts entries back across them, reserved or not; with the
 * generation run up to its wrap so clears roll it over. Every find must
 * agree, a walk must visit the same entries, the count must match, an
 * entry must keep its address until the next insert or erase, and
 * inserting within the reserved room must allocate nothing.
 *
 * The old map is compared only in runs without erases: its erase left a
 * hole that a later replace of a key further along the probe could fill
 * with a second copy of it (its users never erased, or looked a key up
 * before inserting it). Nor does it get keys apart only in their high
 * half: it probes from the low bits alone and grows without end on them.
 * Those runs are checked against the model. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <vector>
#include <map>
#include <algorithm>
#include "flat_map_reference.hpp"
#include "../ref_pgs_cxx/intrusive_hash_map.hpp"

/* libretro-common's aligned allocator, counted, exact sizes for ASan */
static long s_live, s_allocs;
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

static uint64_t s_rng = 0x3C6EF372FE94F82Bull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

struct OldEntry : OldUtil::IntrusiveHashMapEnabled<OldEntry>
{
	explicit OldEntry(uint64_t v) : value(v) {}
	uint64_t value;
};
struct NewEntry
{
	uint64_t key;
	uint64_t value;
	uint32_t extra;
	uint32_t pad;
};

static unsigned s_fails;
#define CHECK(c, ...) do { if (!(c) && s_fails++ < 10) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(int argc, char **argv)
{
	const unsigned runs = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 400;
	unsigned run, ops_total = 0, wraps = 0;
	for (run = 0; run < runs && !s_fails; run++)
	{
		OldUtil::IntrusiveHashMap<OldEntry> *a = new OldUtil::IntrusiveHashMap<OldEntry>;
		Util::FlatMap<NewEntry> *b = new Util::FlatMap<NewEntry>;
		std::map<uint64_t, uint64_t> model;
		size_t reserved = 0;
		if (rnd_n(2))
		{
			reserved = rnd_n(rnd_n(2) ? 50 : 3000);
			a->reserve(reserved);
			b->reserve(reserved);
		}
		/* the generation near its wrap */
		granite_flat_map *raw = reinterpret_cast<granite_flat_map *>(b);
		if (rnd_n(3) == 0 && raw->granite_flat_entries)
			raw->granite_flat_generation = UINT32_MAX - rnd_n(4);
		const uint32_t keys = 1 + rnd_n(rnd_n(3) ? 100 : 6000);
		const uint64_t stride = rnd_n(2) ? 1 : (uint64_t)1 << (rnd_n(2) ? 4 + rnd_n(10) : 32 + rnd_n(20));
		const unsigned ops = 1 + rnd_n(8000);
		const bool erasing = rnd_n(2) != 0;
		const bool with_old = !erasing && stride < ((uint64_t)1 << 32);
		long allocs_after_reserve = s_allocs;
		bool grown = false;
		NewEntry *held = nullptr;
		uint64_t held_key = 0, held_value = 0;
		for (unsigned i = 0; i < ops && !s_fails; i++, ops_total++)
		{
			const uint64_t key = rnd_n(keys) * stride ^ (rnd_n(16) == 0 ? rnd64() : 0);
			const unsigned op = rnd_n(20);
			if (op < 8)
			{
				const uint64_t v = rnd64();
				if (with_old)
					a->emplace_replace(key, v);
				const bool was = model.count(key) != 0;
				NewEntry *e = b->insert(key);
				CHECK(e && e->key == key && (was || (e->value == 0 && e->extra == 0)),
				      "run %u op %u: insert of %llx", run, i, (unsigned long long)key);
				e->value = v;
				model[key] = v;
				if (!was && model.size() > reserved)
					grown = true;
				held = e;
				held_key = key;
				held_value = v;
			}
			else if (op < 15)
			{
				OldEntry *x = with_old ? a->find(key) : nullptr;
				NewEntry *y = b->find(key);
				auto it = model.find(key);
				CHECK((!with_old || (!x) == (!y)) && (!y) == (it == model.end()) &&
				      (!y || ((!with_old || y->value == x->value) && y->value == it->second)),
				      "run %u op %u: find of %llx", run, i, (unsigned long long)key);
			}
			else if (op < 18)
			{
				if (!erasing)
					continue;
				const bool there = model.erase(key) != 0;
				a->erase(key);
				CHECK(b->erase(key) == there, "run %u op %u: erase of %llx", run, i, (unsigned long long)key);
				held = nullptr;
			}
			else if (op < 19)
			{
				if (rnd_n(6) == 0)
				{
					const uint32_t before = raw->granite_flat_generation;
					a->clear();
					b->clear();
					model.clear();
					if (raw->granite_flat_entries && raw->granite_flat_generation < before)
						wraps++;
					held = nullptr;
				}
			}
			else
			{
				std::vector<std::pair<uint64_t, uint64_t>> va, vb, vm(model.begin(), model.end());
				for (auto &e : *a)
					va.push_back({ e.get_hash(), e.value });
				b->for_each([&](NewEntry &e) { vb.push_back({ e.key, e.value }); });
				std::sort(va.begin(), va.end());
				std::sort(vb.begin(), vb.end());
				CHECK((!with_old || va == vm) && vb == vm, "run %u op %u: walks differ (%zu/%zu/%zu)", run, i, va.size(), vb.size(),
				      vm.size());
			}
			CHECK(b->size() == model.size(), "run %u op %u: %zu entries, %zu in the model", run, i, b->size(),
			      model.size());
			/* the last entry inserted stays put until an insert or erase */
			if (held && op >= 8)
				CHECK(held->key == held_key && held->value == held_value, "run %u op %u: entry moved", run, i);
			if (op < 8 && rnd_n(2) == 0)
				held = nullptr;
		}
		if (reserved && !grown)
			CHECK(s_allocs == allocs_after_reserve, "run %u: allocated within the reserved room (%zu)", run, reserved);
		delete a;
		delete b;
		CHECK(s_live == 0, "run %u: %ld allocations left", run, s_live);
	}
	/* Reserved room at the edge: n entries (powers of two and around
	 * them) go in allocating nothing, whether reserved on an empty map or
	 * on one already in use; the next one past the room grows it. */
	static const size_t edges[] = { 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129,
	                                255, 256, 257, 1023, 1024, 1025, 4095, 4096, 4097 };
	for (size_t e = 0; e < sizeof(edges) / sizeof(edges[0]) && !s_fails; e++)
	{
		const size_t n = edges[e];
		for (int again = 0; again < 2; again++)
		{
			Util::FlatMap<NewEntry> m;
			if (again)
			{
				m.reserve(n / 4);
				for (size_t k = 0; k < n / 4; k++)
					m.insert(0x100000000ull * k + 7)->value = k;
			}
			m.reserve(n);
			const long before = s_allocs;
			for (size_t k = 0; k < n; k++)
				m.insert(0x100000000ull * k + 7)->value = k;
			CHECK(s_allocs == before, "%s reserve(%zu): %ld allocations filling the room", again ? "second" : "first", n,
			      s_allocs - before);
			for (size_t k = 0; k < n; k++)
				CHECK(m.find(0x100000000ull * k + 7) && m.find(0x100000000ull * k + 7)->value == k,
				      "reserve(%zu): entry %zu lost", n, k);
			m.reserve(n / 2); /* less than there is: nothing */
			CHECK(s_allocs == before, "reserve(%zu) then less: allocated", n);
		}
	}
	/* The wrap: entries made in the first generation, cleared, the
	 * generation run up to the wrap and cleared across it; none of the
	 * first ones may come back, in any slot. */
	for (size_t n = 1; n <= 300 && !s_fails; n += 37)
	{
		Util::FlatMap<NewEntry> m;
		granite_flat_map *raw = reinterpret_cast<granite_flat_map *>(&m);
		m.reserve(n);
		for (size_t k = 0; k < 2 * n; k++)
			m.insert(rnd64())->value = k;
		m.clear();
		raw->granite_flat_generation = UINT32_MAX - 1;
		m.clear();
		m.clear(); /* (the wrap) */
		size_t seen = 0;
		m.for_each([&](NewEntry &) { seen++; });
		CHECK(seen == 0 && m.size() == 0, "wrap with %zu entries: %zu came back", 2 * n, seen);
		for (size_t k = 0; k < n; k++)
			m.insert(k + 1)->value = k;
		seen = 0;
		m.for_each([&](NewEntry &) { seen++; });
		CHECK(seen == n, "after the wrap: %zu entries walked for %zu", seen, n);
	}
	CHECK(s_live == 0, "%ld allocations left", s_live);

	printf("%s: granite flat map, %u runs, %u operations, %u generation wraps, %u differ\n", s_fails ? "FAIL" : "PASS",
	       run, ops_total, wraps, s_fails);
	return s_fails != 0;
}
