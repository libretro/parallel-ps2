/* Granite's upload block pool in C (Granite/vulkan/buffer_pool.c) against
 * the C++ BufferPool it replaced (pool_ref/, cut from git, over a stand-in
 * device whose buffers are ids and whose every buffer made, unmapped and
 * destroyed is written down).
 *
 * The C side is driven the way device.cpp now drives it: a block taken
 * from the pool (or a new buffer when none fits), mapped, carved, given
 * back (kept when there is room, dropped otherwise), all kept dropped on
 * a reset. Both pools get the same long run, as the device's uniform pool
 * (256 KB blocks, 64 kept) and its staging pool (64 KB, 256 kept, and
 * uploads past a block's size that get blocks of their own): blocks
 * requested of every size, carved in pieces of every size and alignment,
 * unmapped, given back in any order, bursts of hundreds at once given
 * back together (past the kept count and the kept bytes), and resets. Every block handed out
 * (which buffer, its size, where it maps), every piece carved (where, or
 * that it does not fit), and every buffer made or destroyed, in order,
 * must be the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <map>

#include "device.hpp"      /* (pool_ref/: the stand-in, with the reference pool) */
#include "buffer_pool.h"   /* (the C) */

namespace Vulkan
{
std::vector<uint64_t> *pool_test_log;
}

static uint64_t s_rng = 0x1F83D9ABFB41BD6Bull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* the C side's device: buffers by id, references counted */
struct CBlock
{
	uint64_t buffer; /* 0: none */
	VkDeviceSize offset, alignment, size;
	uint8_t *mapped;
};
static std::vector<uint64_t> s_log[2];
static uint64_t s_next_id;
static std::map<uint64_t, int> s_refs;

static void c_unref(uint64_t id)
{
	if (id && --s_refs[id] == 0)
	{
		s_log[1].push_back(0xdead0000ull | id);
		s_refs.erase(id);
	}
}

static CBlock c_make_block(granite_buffer_pool *pool, uint64_t buffer, VkDeviceSize size)
{
	CBlock b;
	b.buffer = buffer;
	b.mapped = (uint8_t *)(uintptr_t)(buffer << 24);
	b.offset = 0;
	b.alignment = pool->alignment;
	b.size = size;
	return b;
}

static CBlock c_request(granite_buffer_pool *pool, VkDeviceSize minimum)
{
	VkDeviceSize size;
	void *kept = granite_buffer_pool_take(pool, minimum, &size);
	uint64_t id;
	if (kept)
		return c_make_block(pool, (uint64_t)(uintptr_t)kept, size);
	id = s_next_id++;
	s_refs[id] = 1;
	s_log[1].push_back(0xc0de0000ull | id);
	s_log[1].push_back(size);
	s_log[1].push_back(uint64_t((pool->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ? 2 : 1) << 32 | pool->usage);
	return c_make_block(pool, id, size);
}

static void c_recycle(granite_buffer_pool *pool, CBlock &b)
{
	if (granite_buffer_pool_keep(pool, (void *)(uintptr_t)b.buffer, b.size))
		b.buffer = 0; /* (the pool has its reference) */
	c_unref(b.buffer);
	memset(&b, 0, sizeof(b));
}

static void c_release(void *, void *buffer)
{
	c_unref((uint64_t)(uintptr_t)buffer);
}

static void c_reset(granite_buffer_pool *pool)
{
	granite_buffer_pool_clear(pool, c_release, NULL);
}

static unsigned s_fails, s_checks;
#define CHECK(cond, ...)                                  \
	do                                                    \
	{                                                     \
		s_checks++;                                       \
		if (!(cond) && s_fails++ < 10)                    \
		{                                                 \
			printf("FAIL pool %u op %u: ", which, op);    \
			printf(__VA_ARGS__);                          \
			printf("\n");                                 \
		}                                                 \
	} while (0)

/* (BufferBlock's fields, as the reference has them, read out: its handle
 * a pointer, borrowed) */
struct BlockView
{
	Vulkan::Buffer *buffer;
	VkDeviceSize offset, alignment, size;
	uint8_t *mapped;
};

int main(int argc, char **argv)
{
	const unsigned ops = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 60000;
	unsigned which, kept_max = 0, carved = 0, made = 0;

	for (which = 0; which < 2; which++)
	{
		const VkDeviceSize block_size = which ? 64 * 1024 : 256 * 1024;
		const VkDeviceSize alignment = which ? 64 : 256;
		const VkBufferUsageFlags usage = which ? (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)
		                                       : VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
		const size_t max_kept = which ? 256 : 64;
		Vulkan::Device device;
		Vulkan::BufferPool *old_pool = new Vulkan::BufferPool();
		granite_buffer_pool c_pool;
		std::vector<Vulkan::BufferBlock> old_blocks;
		std::vector<CBlock> c_blocks;
		unsigned op = 0;

		memset(&c_pool, 0, sizeof(c_pool));
		s_next_id = 1;
		s_refs.clear();
		s_log[0].clear();
		s_log[1].clear();
		Vulkan::pool_test_log = &s_log[0];

		old_pool->init(&device, block_size, alignment, usage);
		old_pool->set_max_retained_blocks(max_kept);
		granite_buffer_pool_init(&c_pool, block_size, alignment, usage);
		granite_buffer_pool_set_max_retained_blocks(&c_pool, max_kept);

		for (op = 1; op <= ops; op++)
		{
			const uint32_t kind = rnd_n(16);
			if (kind < 5 || old_blocks.empty())
			{
				/* a block: mostly plain requests, sometimes one past a block */
				/* (exactly a block's size now and then: the edge between a
				 * plain request and a large one) */
				const VkDeviceSize minimum = rnd_n(6) ? (rnd_n(10) ? 1 + rnd_n((uint32_t)block_size) : block_size)
				                                      : block_size + 1 + rnd_n((uint32_t)block_size * (rnd_n(3) ? 2 : 9));
				Vulkan::BufferBlock ob = old_pool->request_block(minimum);
				CBlock cb = c_request(&c_pool, minimum);
				BlockView v;
				memcpy((void *)&v, (const void *)&ob, sizeof(v));
				CHECK(v.buffer->id == cb.buffer && v.size == cb.size && v.offset == cb.offset &&
				          v.alignment == cb.alignment && v.mapped == cb.mapped,
				      "request %llu: buffer %llu/%llu size %llu/%llu", (unsigned long long)minimum,
				      (unsigned long long)v.buffer->id, (unsigned long long)cb.buffer, (unsigned long long)v.size,
				      (unsigned long long)cb.size);
				old_blocks.push_back(std::move(ob));
				c_blocks.push_back(cb);
				made++;
			}
			else if (kind < 11)
			{
				/* pieces carved from a held block */
				const size_t k = rnd_n((uint32_t)old_blocks.size());
				const unsigned pieces = 1 + rnd_n(6);
				for (unsigned p = 0; p < pieces; p++)
				{
					const VkDeviceSize size = rnd_n(4) ? 1 + rnd_n(4096) : 1 + rnd_n((uint32_t)block_size);
					Vulkan::BufferBlockAllocation oa = old_blocks[k].allocate(size);
					VkDeviceSize at = 0;
					const int fit = granite_buffer_block_carve(&c_blocks[k].offset, c_blocks[k].alignment,
					                                           c_blocks[k].size, size, &at);
					/* (a piece of an unmapped block has no host address
					 * worth the name: offset past a null pointer) */
					const uint8_t *host = fit ? c_blocks[k].mapped + at : NULL;
					CHECK((oa.buffer.get() != NULL) == (fit != 0) && oa.host == host && (!fit || oa.offset == at) &&
					          (!fit || oa.buffer->id == c_blocks[k].buffer) &&
					          old_blocks[k].get_offset() == c_blocks[k].offset,
					      "carve %llu: %d against %d", (unsigned long long)size, oa.host != NULL, fit);
					carved += fit;
				}
			}
			else if (kind < 12)
			{
				/* unmapped (as the device does before giving it back) */
				const size_t k = rnd_n((uint32_t)old_blocks.size());
				Vulkan::pool_test_log = &s_log[0];
				if (old_blocks[k].is_mapped())
				{
					old_blocks[k].unmap(device);
					s_log[1].push_back(0x0a0a0000ull | c_blocks[k].buffer);
					c_blocks[k].mapped = NULL;
				}
			}
			else if (kind < 15)
			{
				/* given back, any of them */
				const size_t k = rnd_n((uint32_t)old_blocks.size());
				old_pool->recycle_block(old_blocks[k]);
				c_recycle(&c_pool, c_blocks[k]);
				old_blocks[k] = std::move(old_blocks.back());
				old_blocks.pop_back();
				c_blocks[k] = c_blocks.back();
				c_blocks.pop_back();
				if (c_pool.count > kept_max)
					kept_max = (unsigned)c_pool.count;
			}
			else if (rnd_n(4) == 0)
			{
				/* a burst: many blocks at once, some past a block's size,
				 * all given back -- past the count and byte limits */
				/* (half the bursts plain blocks only: those fill the kept
				 * bytes exactly) */
				const unsigned burst = 40 + rnd_n(300);
				const bool plain = rnd_n(2) != 0;
				for (unsigned q = 0; q < burst; q++)
				{
					const VkDeviceSize minimum = plain || rnd_n(8) ? (rnd_n(8) ? 1 + rnd_n((uint32_t)block_size) : block_size)
					                                               : block_size + 1 + rnd_n((uint32_t)block_size * 3);
					old_blocks.push_back(old_pool->request_block(minimum));
					c_blocks.push_back(c_request(&c_pool, minimum));
					made++;
				}
				while (!old_blocks.empty())
				{
					const size_t k = rnd_n((uint32_t)old_blocks.size());
					old_pool->recycle_block(old_blocks[k]);
					c_recycle(&c_pool, c_blocks[k]);
					old_blocks[k] = std::move(old_blocks.back());
					old_blocks.pop_back();
					c_blocks[k] = c_blocks.back();
					c_blocks.pop_back();
					if (c_pool.count > kept_max)
						kept_max = (unsigned)c_pool.count;
				}
			}
			else if (rnd_n(20) == 0)
			{
				old_pool->reset();
				c_reset(&c_pool);
			}
			CHECK(s_log[0] == s_log[1], "buffers made or destroyed differ (%zu against %zu)", s_log[0].size(),
			      s_log[1].size());
			s_log[0].clear();
			s_log[1].clear();
		}

		/* the rest given back, the pools emptied and gone */
		for (size_t k = 0; k < old_blocks.size(); k++)
		{
			old_pool->recycle_block(old_blocks[k]);
			c_recycle(&c_pool, c_blocks[k]);
		}
		old_blocks.clear();
		old_pool->reset();
		delete old_pool;
		c_reset(&c_pool);
		granite_buffer_pool_deinit(&c_pool);
		op = ops + 1;
		CHECK(s_log[0] == s_log[1] && s_refs.empty(), "teardown differs");
	}

	printf("%s: granite buffer pool, %u blocks handed out (up to %u kept), %u pieces carved, %u checks, %u differ\n",
	       s_fails ? "FAIL" : "PASS", made, kept_max, carved, s_checks, s_fails);
	return s_fails != 0;
}
