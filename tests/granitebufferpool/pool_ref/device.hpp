/* A stand-in for Granite's Device and Buffer with only what BufferPool
 * asks of them, for the reference pool (tests/granitebufferpool): a
 * buffer is an id, made in order, and its destruction is written down. */
#pragma once
#include <vector>
#include <stdint.h>
#include "buffer_pool.hpp"

namespace Vulkan
{
enum MemoryAccessFlag : uint32_t { MEMORY_ACCESS_WRITE_BIT = 1 };
enum class BufferDomain { Device, LinkedDeviceHost, Host };
struct BufferCreateInfo
{
	BufferDomain domain = BufferDomain::Device;
	VkDeviceSize size = 0;
	VkBufferUsageFlags usage = 0;
};

extern std::vector<uint64_t> *pool_test_log;

class Buffer;
struct BufferDeleter
{
	void operator()(Buffer *buffer);
};
class Buffer : public Util::IntrusivePtrEnabled<Buffer, BufferDeleter>
{
public:
	uint64_t id;
	BufferCreateInfo info;
};
inline void BufferDeleter::operator()(Buffer *buffer)
{
	pool_test_log->push_back(0xdead0000ull | buffer->id);
	delete buffer;
}
using BufferHandle = Util::IntrusivePtr<Buffer>;

class Device
{
public:
	uint64_t next_id = 1;
	BufferHandle create_buffer(const BufferCreateInfo &info, const void *)
	{
		Buffer *b = new Buffer();
		b->id = next_id++;
		b->info = info;
		pool_test_log->push_back(0xc0de0000ull | b->id);
		pool_test_log->push_back(info.size);
		pool_test_log->push_back(uint64_t(info.domain) << 32 | info.usage);
		return BufferHandle(b);
	}
	void set_name(const Buffer &, const char *) {}
	void *map_host_buffer(const Buffer &b, uint32_t)
	{
		/* (host-visible: a made-up address, the buffer's id in it) */
		return (void *)(uintptr_t)(b.id << 24);
	}
	void unmap_host_buffer(const Buffer &b, uint32_t)
	{
		pool_test_log->push_back(0x0a0a0000ull | b.id);
	}
};
}
