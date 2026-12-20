// pgs_scratch.c against GSRenderer's scratch allocation it replaces
// (reference.hpp, from git): random runs of device and ReBAR scratch
// allocations (with and without data, past a buffer's end, bigger than
// a whole buffer), attribute scratch reserved, written and flushed, the
// device sometimes unable to map, submissions finishing in between.
// Both sides get their own buffers from the same fake device; every
// call into the device and the transfer, every offset handed out, the
// bytes written and every reference count must match, and at teardown
// every buffer is let go.
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "reference.hpp"
#include "pgs_scratch.h"

using namespace ParallelGS;

enum { MAX_BUFFERS = 4096 };
struct Side
{
	granite_buffer_handle handles[MAX_BUFFERS];
	int destroyed[MAX_BUFFERS];
	int count;
	std::vector<uint64_t> log;
	std::vector<uint8_t> memory[MAX_BUFFERS];
	std::vector<uint8_t> staging;
};
static Side sides[2];
static Side *cur;
static granite_handle_owner owners[2];
static int map_fails_mod; /* buffers whose id % this == 1 cannot be mapped */

static uint64_t rng = 0x2545f4914f6cdd1dull;
static uint64_t rnd(uint64_t n)
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (rng >> 8) % n;
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

static int id(const granite_buffer_handle *b) { return b ? int(b - cur->handles) : -1; }
static void put(uint64_t v) { cur->log.push_back(v); }

static void retire(void *device, granite_buffer_handle *h)
{
	Side *s = static_cast<Side *>(device);
	s->destroyed[h - s->handles]++;
	s->log.push_back(0xdead0000u + uint64_t(h - s->handles));
}

static granite_buffer_handle *f_create(const granite_buffer_info *info)
{
	const int i = cur->count++;
	granite_buffer_handle *h = &cur->handles[i];
	memset(static_cast<void *>(h), 0, sizeof(*h));
	h->refs = 1;
	h->owner = &owners[cur - sides];
	h->state.info = *info;
	h->state.info.size = info->size + 64 * rnd(1); /* (as asked) */
	cur->memory[i].assign(size_t(std::min<VkDeviceSize>(info->size, 1 << 16)) + 64, 0);
	put(1); put(info->size); put(uint64_t(info->domain)); put(info->usage); put(uint64_t(i));
	return h;
}
static bool mappable(const granite_buffer_handle *b)
{
	return !(map_fails_mod && id(b) % map_fails_mod == 1) && b->state.info.domain != GRANITE_BUFFER_DOMAIN_DEVICE;
}
static void *f_map(granite_buffer_handle *b, uint32_t access)
{
	put(2); put(uint64_t(id(b))); put(access);
	if (!mappable(b))
		return nullptr;
	return cur->memory[id(b)].data();
}
static void f_unmap(granite_buffer_handle *b, uint32_t access, VkDeviceSize offset, VkDeviceSize size)
{
	put(3); put(uint64_t(id(b))); put(access); put(offset); put(size);
}
static void *f_update(granite_buffer_handle *b, VkDeviceSize offset, VkDeviceSize size)
{
	put(4); put(uint64_t(id(b))); put(offset); put(size);
	cur->staging.assign(size_t(size), 0);
	return cur->staging.data();
}
static void f_copy(granite_buffer_handle *dst, granite_buffer_handle *src, VkDeviceSize offset, VkDeviceSize size)
{
	put(5); put(uint64_t(id(dst))); put(uint64_t(id(src))); put(offset); put(size);
}

/* (the C's host, as the renderer fills it) */
static granite_buffer_handle *c_create(void *, const granite_buffer_info *info) { return f_create(info); }
static void *c_map(void *, granite_buffer_handle *b, uint32_t a) { return f_map(b, a); }
static void c_unmap(void *, granite_buffer_handle *b, uint32_t a, VkDeviceSize o, VkDeviceSize s) { f_unmap(b, a, o, s); }
static void *c_update(void *, granite_buffer_handle *b, VkDeviceSize o, VkDeviceSize s) { return f_update(b, o, s); }
static void c_copy(void *, granite_buffer_handle *d, granite_buffer_handle *s, VkDeviceSize o, VkDeviceSize n) { f_copy(d, s, o, n); }

/* the bytes written where the CPU wrote them (mapped memory or staging) */
static uint64_t hash_side(const Side &s)
{
	uint64_t h = 1469598103934665603ull;
	for (int i = 0; i < s.count; i++)
		for (uint8_t b : s.memory[i])
			h = (h ^ b) * 1099511628211ull;
	for (uint8_t b : s.staging)
		h = (h ^ b) * 1099511628211ull;
	return h;
}

int main(int argc, char **argv)
{
	const int runs = argc > 1 ? atoi(argv[1]) : 1500;
	unsigned allocs = 0, reserves = 0, flushes = 0, created = 0, unmappable = 0;
	owners[0].device = &sides[0];
	owners[1].device = &sides[1];
	owners[0].retire_buffer = owners[1].retire_buffer = retire;

	for (int run = 0; run < runs && fails == 0; run++)
	{
		map_fails_mod = rnd(3) ? int(2 + rnd(3)) : 0;
		const VkDeviceSize align = VkDeviceSize(16) << rnd(5);
		const VkDeviceSize attribute_size = rnd(2) ? 32u * 1024u * 1024u : 4096u * (1 + rnd(64));
		const int steps = 20 + int(rnd(300));
		const uint64_t seed = rng;

		/* the old */
		cur = &sides[0];
		cur->count = 0;
		cur->log.clear();
		cur->staging.clear();
		memset(cur->destroyed, 0, sizeof(cur->destroyed));
		{
			Old::Renderer r;
			r.host = { f_create, f_map, f_unmap, f_update, f_copy };
			pgs_scratch_pool_init(&r.retired_scratch, 4);
			pgs_scratch_pool_init(&r.retired_attribute_scratch, 6);
			r.ssbo_alignment = align;
			r.attribute_scratch_size = attribute_size;
			Old::Renderer::Scratch device, rebar;
			Old::Renderer::AttributeScratch attrs[3];
			uint64_t submitted = 0;
			rng = seed;
			for (int step = 0; step < steps; step++)
			{
				const unsigned op = unsigned(rnd(8));
				const VkDeviceSize size = rnd(10) ? 16 * (1 + rnd(4096)) : (rnd(2) ? 33u << 20 : 31u << 20);
				uint8_t data[256];
				for (unsigned i = 0; i < sizeof(data); i++)
					data[i] = uint8_t(rnd(256));
				switch (op)
				{
				case 0: put(r.allocate_device_scratch(size, device, nullptr)); break;
				case 1: put(r.allocate_device_scratch(std::min<VkDeviceSize>(size, 256), rebar, data)); break;
				case 2: case 3:
				{
					Old::Renderer::AttributeScratch &a = attrs[rnd(3)];
					const VkDeviceSize n = std::min<VkDeviceSize>(size, 1u << 20);
					r.reserve_attribute_scratch(n, a);
					put(a.offset); put(uint64_t(id(a.buffer.get()))); put(uint64_t(id(a.gpu_buffer.get())));
					if (rnd(4))
						a.offset += n; /* (committed) */
					break;
				}
				case 4: r.flush_attribute_scratch(attrs[rnd(3)]); break;
				case 5:
					submitted++;
					pgs_scratch_pool_release(&r.retired_scratch, submitted);
					pgs_scratch_pool_release(&r.retired_attribute_scratch, submitted);
					break;
				case 6: if (rnd(2)) r.timeline_value = submitted; break;
				default: break;
				}
				for (int i = 0; i < cur->count; i++)
					put(uint64_t(cur->handles[i].refs));
			}
			put(hash_side(*cur));
			pgs_scratch_pool_clear(&r.retired_scratch, Old::release_buffer);
			pgs_scratch_pool_clear(&r.retired_attribute_scratch, Old::release_buffer);
		}

		/* the C */
		const uint64_t after = rng;
		cur = &sides[1];
		cur->count = 0;
		cur->log.clear();
		cur->staging.clear();
		memset(cur->destroyed, 0, sizeof(cur->destroyed));
		{
			pgs_scratch_pool retired = {}, retired_attribute = {};
			pgs_scratch_pool_init(&retired, 4);
			pgs_scratch_pool_init(&retired_attribute, 6);
			pgs_scratch_host host;
			host.create = c_create;
			host.map = c_map;
			host.unmap = c_unmap;
			host.transfer_update = c_update;
			host.transfer_copy = c_copy;
			host.user = nullptr;
			host.retired = &retired;
			host.retired_attribute = &retired_attribute;
			host.done = 0;
			host.alignment = align;
			host.attribute_size = attribute_size;
			pgs_scratch_arena device = {}, rebar = {};
			pgs_attribute_scratch attrs[3] = {};
			uint64_t submitted = 0;
			rng = seed;
			for (int step = 0; step < steps; step++)
			{
				const unsigned op = unsigned(rnd(8));
				const VkDeviceSize size = rnd(10) ? 16 * (1 + rnd(4096)) : (rnd(2) ? 33u << 20 : 31u << 20);
				uint8_t data[256];
				for (unsigned i = 0; i < sizeof(data); i++)
					data[i] = uint8_t(rnd(256));
				switch (op)
				{
				case 0: put(pgs_scratch_alloc(&host, &device, size, nullptr)); break;
				case 1: put(pgs_scratch_alloc(&host, &rebar, std::min<VkDeviceSize>(size, 256), data)); break;
				case 2: case 3:
				{
					pgs_attribute_scratch &a = attrs[rnd(3)];
					const VkDeviceSize n = std::min<VkDeviceSize>(size, 1u << 20);
					pgs_attribute_scratch_reserve(&host, &a, n);
					put(a.host.offset); put(uint64_t(id(a.host.buffer))); put(uint64_t(id(a.gpu_buffer)));
					if (rnd(4))
						a.host.offset += n;
					break;
				}
				case 4: pgs_attribute_scratch_flush(&host, &attrs[rnd(3)]); break;
				case 5:
					submitted++;
					pgs_scratch_pool_release(&retired, submitted);
					pgs_scratch_pool_release(&retired_attribute, submitted);
					break;
				case 6: if (rnd(2)) host.done = submitted; break;
				default: break;
				}
				for (int i = 0; i < cur->count; i++)
					put(uint64_t(cur->handles[i].refs));
			}
			put(hash_side(*cur));
			pgs_scratch_pool_clear(&retired, pgs_scratch_buffer_release);
			pgs_scratch_pool_clear(&retired_attribute, pgs_scratch_buffer_release);
			/* (what the old side's handles let go on going out of scope) */
			for (int i = 2; i >= 0; i--)
				pgs_attribute_scratch_release(&attrs[i]);
			pgs_scratch_arena_release(&rebar);
			pgs_scratch_arena_release(&device);
		}
		CHECK(rng == after, "run %d: the runs drew differently", run);

		const Side &a = sides[0], &b = sides[1];
		size_t at = 0;
		while (at < a.log.size() && at < b.log.size() && a.log[at] == b.log[at])
			at++;
		CHECK(a.log.size() == b.log.size() && at == a.log.size(), "run %d: the logs differ at %zu (%zu against %zu)",
		      run, at, a.log.size(), b.log.size());
		for (int i = 0; i < a.count; i++)
		{
			CHECK(a.destroyed[i] == 1, "run %d: old buffer %d let go %d times", run, i, a.destroyed[i]);
			CHECK(b.destroyed[i] == 1, "run %d: buffer %d let go %d times", run, i, b.destroyed[i]);
		}
		allocs += 0;
		created += unsigned(a.count);
		for (int i = 0; i < a.count; i++)
			if (map_fails_mod && i % map_fails_mod == 1)
				unmappable++;
		(void)reserves; (void)flushes;
	}

	if (fails)
	{
		printf("pgsscratcharena: FAILED\n");
		return 1;
	}
	printf("pgsscratcharena: %d runs of device, ReBAR and attribute scratch as before (%u buffers made, %u not "
	       "mappable), every reference let go\n", runs, created, unmappable);
	return 0;
}
