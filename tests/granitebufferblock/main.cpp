// buffer_block.c against the BufferBlock and Device::request_block code
// it replaces (Old below, from git; its handles counted references as
// Granite's IntrusivePtr is): random runs of uniform and staging blocks
// carved from, replaced when full or at a command buffer's end (blocks
// never carved from, carved from, smaller and larger than the pool's),
// frames done (their blocks kept by the pools or let go), resets, and a
// device that cannot map some buffers. Both sides share the pools'
// buffer_pool.c and get their own buffers from one fake device; every
// call into the device, every piece carved, every reference count after
// each step and every buffer let go exactly once must match.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "buffer_block.h"
#include "buffer_create.h"
#include "memory_select.h"

enum { MAX_BUFFERS = 2048 };
struct Side
{
	granite_buffer_handle handles[MAX_BUFFERS];
	int gone[MAX_BUFFERS];
	int count;
	std::vector<uint64_t> log;
};
static Side sides[2];
static Side *cur;
static granite_handle_owner owners[2];
static int unmappable_mod;

static void put(uint64_t v) { cur->log.push_back(v); }
/* (a piece's host pointer: within its buffer's mapping, or NULL-based for
 * a block that could not be mapped) */
static uint64_t host_of(const uint8_t *host)
{
	return uint64_t(uintptr_t(host));
}
static int id(const granite_buffer_handle *b) { return b ? int(b - cur->handles) : -1; }
static void retire(void *d, granite_buffer_handle *h)
{
	Side *s = static_cast<Side *>(d);
	s->gone[h - s->handles]++;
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
	put(1); put(info->size); put(uint64_t(info->domain)); put(info->usage); put(uint64_t(i));
	return h;
}
static void *f_map(granite_buffer_handle *b)
{
	put(2); put(uint64_t(id(b)));
	if (unmappable_mod && id(b) % unmappable_mod == 0)
		return nullptr;
	/* (a mapping of its own, never written: 16 MiB apart) */
	return reinterpret_cast<void *>(uintptr_t(0x100000000000ull) + (uintptr_t(id(b)) << 24));
}
static void f_unmap(granite_buffer_handle *b) { put(3); put(uint64_t(id(b))); }

namespace Old
{
struct BufferHandle
{
	granite_buffer_handle *p = nullptr;
	BufferHandle() = default;
	explicit BufferHandle(granite_buffer_handle *q) : p(q) {}
	BufferHandle(const BufferHandle &o) : p(o.p) { if (p) granite_buffer_retain(p); }
	BufferHandle &operator=(const BufferHandle &o) { if (o.p) granite_buffer_retain(o.p); reset(); p = o.p; return *this; }
	BufferHandle(BufferHandle &&o) noexcept : p(o.p) { o.p = nullptr; }
	BufferHandle &operator=(BufferHandle &&o) noexcept { if (this != &o) { reset(); p = o.p; o.p = nullptr; } return *this; }
	~BufferHandle() { reset(); }
	void reset() { if (p) granite_buffer_release(p); p = nullptr; }
	granite_buffer_handle *release() { granite_buffer_handle *q = p; p = nullptr; return q; }
	granite_buffer_handle *get() const { return p; }
	granite_buffer_handle &operator*() const { return *p; }
	explicit operator bool() const { return p != nullptr; }
};

struct BufferBlockAllocation
{
	uint8_t *host;
	BufferHandle buffer;
	VkDeviceSize offset;
	VkDeviceSize padded_size;
};

struct Device;
class BufferBlock
{
public:
	BufferBlockAllocation allocate(VkDeviceSize allocate_size)
	{
		VkDeviceSize at;
		if (!granite_buffer_block_carve(&offset, alignment, size, allocate_size, &at))
			return { nullptr, {}, 0, 0 };
		return { mapped + at, buffer, at, allocate_size };
	}
	bool is_mapped() const { return mapped != nullptr; }
	void unmap() { f_unmap(buffer.get()); mapped = nullptr; }
	VkDeviceSize get_offset() const { return offset; }
	VkDeviceSize get_size() const { return size; }

	BufferHandle buffer;
	VkDeviceSize offset = 0;
	VkDeviceSize alignment = 0;
	VkDeviceSize size = 0;
	uint8_t *mapped = nullptr;
};

struct Device
{
	granite_buffer_pool *ubo, *staging;
	std::vector<BufferBlock> ubo_blocks, staging_blocks;

	BufferBlock make_pool_block(const granite_buffer_pool &pool, BufferHandle buffer, VkDeviceSize size)
	{
		BufferBlock block;
		block.buffer = std::move(buffer);
		block.mapped = static_cast<uint8_t *>(f_map(block.buffer.get()));
		block.offset = 0;
		block.alignment = pool.alignment;
		block.size = size;
		return block;
	}
	BufferBlock request_pool_block(granite_buffer_pool &pool, VkDeviceSize minimum_size)
	{
		VkDeviceSize size;
		void *kept = granite_buffer_pool_take(&pool, minimum_size, &size);
		if (kept)
			return make_pool_block(pool, BufferHandle(static_cast<granite_buffer_handle *>(kept)), size);

		granite_buffer_info info;
		memset(&info, 0, sizeof(info));
		info.domain = (pool.usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0 ? GRANITE_BUFFER_DOMAIN_HOST : GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST;
		info.size = size;
		info.usage = pool.usage;
		BufferHandle buffer(f_create(&info));
		return make_pool_block(pool, std::move(buffer), size);
	}
	void recycle_pool_block(granite_buffer_pool &pool, BufferBlock &block)
	{
		if (granite_buffer_pool_keep(&pool, block.buffer.get(), block.size))
			block.buffer.release();
		block = {};
	}
	void request_block(BufferBlock &block, VkDeviceSize size, granite_buffer_pool &pool,
	                   std::vector<BufferBlock> &recycle)
	{
		if (block.is_mapped())
			block.unmap();

		if (block.get_offset() == 0)
		{
			if (block.get_size() >= pool.block_size)
				recycle_pool_block(pool, block);
		}
		else
		{
			if (block.get_size() >= pool.block_size)
				recycle.push_back(block);
		}

		if (size)
			block = request_pool_block(pool, size);
		else
			block = {};
	}
	void frame_begin()
	{
		for (auto &block : ubo_blocks)
			recycle_pool_block(*ubo, block);
		for (auto &block : staging_blocks)
			recycle_pool_block(*staging, block);
		ubo_blocks.clear();
		staging_blocks.clear();
	}
};
}

static void pool_release(void *, void *buffer) { granite_buffer_release(static_cast<granite_buffer_handle *>(buffer)); }

static uint64_t rng = 0x853c49e6748fea9bull;
static uint64_t rnd(uint64_t n)
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return (rng >> 8) % n;
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf(__VA_ARGS__); printf("\n"); } } } while (0)

static granite_buffer_handle *c_create(void *, const granite_buffer_info *info) { return f_create(info); }
static void *c_map(void *, granite_buffer_handle *b) { return f_map(b); }
static void c_unmap(void *, granite_buffer_handle *b) { f_unmap(b); }

static void dump()
{
	for (int i = 0; i < cur->count; i++)
		put(uint64_t(cur->handles[i].refs));
}

int main(int argc, char **argv)
{
	const int runs = argc > 1 ? atoi(argv[1]) : 2000;
	unsigned made = 0, carved = 0, replaced = 0, frames = 0;
	owners[0].device = &sides[0];
	owners[1].device = &sides[1];
	owners[0].retire_buffer = owners[1].retire_buffer = retire;

	for (int run = 0; run < runs && !fails; run++)
	{
		const uint64_t seed = rng;
		const int steps = 1 + int(rnd(400));
		unmappable_mod = rnd(3) ? 0 : 2 + int(rnd(4));
		const VkDeviceSize ubo_block_size = 256u << rnd(4), staging_block_size = 1024u << rnd(3);
		const size_t ubo_keep = 1 + rnd(8), staging_keep = 1 + rnd(8);
		uint64_t after = 0;
		for (int side = 0; side < 2; side++)
		{
			cur = &sides[side];
			cur->count = 0;
			cur->log.clear();
			memset(cur->gone, 0, sizeof(cur->gone));
			rng = seed;
			granite_buffer_pool ubo = {}, staging = {}; /* (zeroed, as the device's are) */
			granite_buffer_pool_init(&ubo, ubo_block_size, 64, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
			granite_buffer_pool_init(&staging, staging_block_size, 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
			granite_buffer_pool_set_max_retained_blocks(&ubo, ubo_keep);
			granite_buffer_pool_set_max_retained_blocks(&staging, staging_keep);

			Old::Device od;
			od.ubo = &ubo;
			od.staging = &staging;
			Old::BufferBlock ob[4];
			std::vector<Old::BufferBlockAllocation> held; /* (kept past their block, as a copy payload is) */

			granite_block_host host = { c_create, c_map, c_unmap, nullptr };
			granite_block_list lists[2];
			granite_buffer_block nb[4];
			if (side)
			{
				granite_block_list_init(&lists[0], 4);
				granite_block_list_init(&lists[1], 4);
				memset(nb, 0, sizeof(nb));
			}
			std::vector<granite_buffer_handle *> nheld;

			for (int step = 0; step < steps; step++)
			{
				const unsigned op = unsigned(rnd(10));
				const unsigned which = unsigned(rnd(4)); /* two command buffers' ubo and staging */
				const bool staging_kind = which & 1;
				granite_buffer_pool &pool = staging_kind ? staging : ubo;
				const VkDeviceSize size = rnd(8) ? 1 + rnd(staging_kind ? staging_block_size : ubo_block_size) :
				                          (staging_kind ? staging_block_size : ubo_block_size) * (1 + rnd(4));
				if (op < 6)
				{
					/* carve; a new block when it does not fit (allocate_constant_range,
					 * request_scratch_buffer_memory) */
					if (!side)
					{
						auto data = ob[which].allocate(size);
						if (!data.host && !ob[which].buffer)
							data = {};
						if (!data.buffer)
						{
							od.request_block(ob[which], size, pool, staging_kind ? od.staging_blocks : od.ubo_blocks);
							data = ob[which].allocate(size);
						}
						put(uint64_t(id(data.buffer.get()))); put(data.offset); put(data.padded_size);
						put(host_of(data.host));
						if (data.buffer && rnd(4) == 0)
							held.push_back(data);
					}
					else
					{
						granite_block_allocation data;
						if (!granite_buffer_block_allocate(&nb[which], size, &data))
						{
							granite_buffer_block_request(&host, &nb[which], size, &pool, &lists[staging_kind]);
							granite_buffer_block_allocate(&nb[which], size, &data);
						}
						put(uint64_t(id(data.buffer))); put(data.offset); put(data.padded_size);
						put(host_of(data.host));
						if (data.buffer && rnd(4) == 0)
						{
							granite_buffer_retain(const_cast<granite_buffer_handle *>(data.buffer));
							nheld.push_back(const_cast<granite_buffer_handle *>(data.buffer));
						}
					}
					carved += side;
				}
				else if (op == 6)
				{
					/* a command buffer's end: its block given back if mapped */
					if (!side)
					{
						if (ob[which].is_mapped())
							od.request_block(ob[which], 0, pool, staging_kind ? od.staging_blocks : od.ubo_blocks);
					}
					else if (nb[which].mapped)
						granite_buffer_block_request(&host, &nb[which], 0, &pool, &lists[staging_kind]);
					replaced += side;
				}
				else if (op == 7)
				{
					if (!side)
						od.frame_begin();
					else
					{
						granite_block_list_recycle(&lists[0], &ubo);
						granite_block_list_recycle(&lists[1], &staging);
					}
					frames += side;
				}
				else if (op == 8 && rnd(4) == 0)
				{
					/* held allocations let go */
					if (!side)
						held.clear();
					else
					{
						for (granite_buffer_handle *b : nheld)
							granite_buffer_release(b);
						nheld.clear();
					}
				}
				else if (op == 9 && rnd(8) == 0)
				{
					/* a reset (wait_idle): the pools and the frame's lists emptied */
					granite_buffer_pool_clear(&ubo, pool_release, nullptr);
					granite_buffer_pool_clear(&staging, pool_release, nullptr);
					if (!side)
					{
						od.ubo_blocks.clear();
						od.staging_blocks.clear();
					}
					else
					{
						granite_block_list_clear(&lists[0]);
						granite_block_list_clear(&lists[1]);
					}
				}
				dump();
			}
			/* teardown: the command buffers' blocks ended, the frame done, the pools cleared */
			for (unsigned w = 0; w < 4; w++)
			{
				granite_buffer_pool &pool = (w & 1) ? staging : ubo;
				if (!side)
				{
					if (ob[w].is_mapped() || ob[w].buffer)
						od.request_block(ob[w], 0, pool, (w & 1) ? od.staging_blocks : od.ubo_blocks);
				}
				else if (nb[w].buffer)
					granite_buffer_block_request(&host, &nb[w], 0, &pool, &lists[w & 1]);
			}
			if (!side)
			{
				od.frame_begin();
				held.clear();
			}
			else
			{
				granite_block_list_recycle(&lists[0], &ubo);
				granite_block_list_recycle(&lists[1], &staging);
				granite_block_list_free(&lists[0]);
				granite_block_list_free(&lists[1]);
				for (granite_buffer_handle *b : nheld)
					granite_buffer_release(b);
			}
			granite_buffer_pool_clear(&ubo, pool_release, nullptr);
			granite_buffer_pool_clear(&staging, pool_release, nullptr);
			granite_buffer_pool_deinit(&ubo);
			granite_buffer_pool_deinit(&staging);
			dump();
			if (!side)
				after = rng;
			else
			{
				CHECK(rng == after, "run %d: the two drew differently", run);
				made += unsigned(cur->count);
			}
		}
		const Side &a = sides[0], &b = sides[1];
		size_t at = 0;
		while (at < a.log.size() && at < b.log.size() && a.log[at] == b.log[at])
			at++;
		CHECK(a.log.size() == b.log.size() && at == a.log.size(),
		      "run %d: the logs differ at %zu (%zu against %zu): old %llx, C %llx (before: %llx %llx %llx)",
		      run, at, a.log.size(), b.log.size(),
		      (unsigned long long)(at < a.log.size() ? a.log[at] : 0), (unsigned long long)(at < b.log.size() ? b.log[at] : 0),
		      (unsigned long long)(at >= 3 ? a.log[at - 3] : 0), (unsigned long long)(at >= 2 ? a.log[at - 2] : 0),
		      (unsigned long long)(at >= 1 ? a.log[at - 1] : 0));
		for (int i = 0; i < b.count; i++)
		{
			CHECK(b.gone[i] == 1, "run %d: buffer %d let go %d times", run, i, b.gone[i]);
			CHECK(a.gone[i] == 1, "run %d: old buffer %d let go %d times", run, i, a.gone[i]);
		}
	}
	if (fails)
	{
		printf("granitebufferblock: FAILED\n");
		return 1;
	}
	printf("granitebufferblock: %d runs as before (%u buffers made, %u pieces carved, %u blocks ended, %u frames), "
	       "every buffer let go once\n", runs, made, carved, replaced, frames);
	return 0;
}
