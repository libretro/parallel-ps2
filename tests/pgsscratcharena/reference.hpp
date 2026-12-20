// GSRenderer's allocate_device_scratch, reserve_attribute_scratch and
// flush_attribute_scratch as they were (from git, before pgs_scratch.c),
// on a stand-in for the renderer: its BufferHandle a counted reference
// as Granite's IntrusivePtr is (copy retains, release() hands the
// reference over, reset() lets it go), the device and the frame's
// transfer the test's.
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include "buffer_create.h"
#include "memory_select.h"
#include "memory_allocator.h"
#include "pgs_scratch_pool.h"

namespace Old
{
using namespace ParallelGS;
struct BufferHandle
{
	granite_buffer_handle *p = nullptr;
	BufferHandle() = default;
	explicit BufferHandle(granite_buffer_handle *q) : p(q) {}
	BufferHandle(const BufferHandle &o) : p(o.p) { if (p) granite_buffer_retain(p); }
	BufferHandle &operator=(const BufferHandle &o)
	{
		if (o.p) granite_buffer_retain(o.p);
		reset();
		p = o.p;
		return *this;
	}
	~BufferHandle() { reset(); }
	void reset() { if (p) granite_buffer_release(p); p = nullptr; }
	granite_buffer_handle *release() { granite_buffer_handle *q = p; p = nullptr; return q; }
	granite_buffer_handle *get() const { return p; }
	granite_buffer_handle *operator->() const { return p; }
	explicit operator bool() const { return p != nullptr; }
	bool operator!=(const BufferHandle &o) const { return p != o.p; }
};

struct Host
{
	granite_buffer_handle *(*create)(const granite_buffer_info *info);
	void *(*map)(granite_buffer_handle *b, uint32_t access);
	void (*unmap)(granite_buffer_handle *b, uint32_t access, VkDeviceSize offset, VkDeviceSize size);
	void *(*transfer_update)(granite_buffer_handle *b, VkDeviceSize offset, VkDeviceSize size);
	void (*transfer_copy)(granite_buffer_handle *dst, granite_buffer_handle *src, VkDeviceSize offset, VkDeviceSize size);
};

static void release_buffer(void *b) { granite_buffer_release(static_cast<granite_buffer_handle *>(b)); }

static inline VkDeviceSize align_offset(VkDeviceSize offset, VkDeviceSize align)
{
	return (offset + align - 1) & ~(align - 1);
}

struct Renderer
{
	struct Scratch
	{
		BufferHandle buffer;
		VkDeviceSize offset = 0;
		VkDeviceSize size = 0;
	};
	struct AttributeScratch : Scratch
	{
		BufferHandle gpu_buffer;
		VkDeviceSize flushed_to = 0;
	};

	Host host;
	pgs_scratch_pool retired_scratch = {}, retired_attribute_scratch = {};
	uint64_t timeline_value = 0;
	VkDeviceSize ssbo_alignment = 64, attribute_scratch_size = 0;

	void retire_scratch(Scratch &scratch, int domain)
	{
		pgs_scratch_pool_retire(&retired_scratch, scratch.buffer.release(), scratch.size, uint32_t(domain),
		                        release_buffer);
	}
	BufferHandle take_retired_scratch(VkDeviceSize size, int domain)
	{
		return BufferHandle(static_cast<granite_buffer_handle *>(
				pgs_scratch_pool_take(&retired_scratch, size, uint32_t(domain), timeline_value)));
	}

	VkDeviceSize allocate_device_scratch(VkDeviceSize size, Scratch &scratch, const void *data)
	{
		VkDeviceSize align = ssbo_alignment;

		scratch.offset = align_offset(scratch.offset, align);
		if (!scratch.buffer || scratch.offset + size > scratch.size)
		{
			granite_buffer_info info = {};
			constexpr VkDeviceSize DefaultScratchBufferSize = 32 * 1024 * 1024;
			info.size = std::max<VkDeviceSize>(size, DefaultScratchBufferSize);
			info.domain = data ? GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST_PREFER_DEVICE : GRANITE_BUFFER_DOMAIN_DEVICE;
			info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
			             VK_BUFFER_USAGE_TRANSFER_DST_BIT |
			             VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

			retire_scratch(scratch, info.domain);
			scratch.buffer = take_retired_scratch(info.size, info.domain);
			if (!scratch.buffer)
				scratch.buffer = BufferHandle(host.create(&info));
			scratch.offset = 0;
			scratch.size = scratch.buffer->state.info.size;
		}

		VkDeviceSize offset = scratch.offset;

		if (data)
		{
			uint8_t *mapped = static_cast<uint8_t *>(host.map(scratch.buffer.get(), GRANITE_MEMORY_ACCESS_WRITE_BIT));
			if (mapped)
				memcpy(mapped + offset, data, size);
			else
				memcpy(host.transfer_update(scratch.buffer.get(), offset, size), data, size);
		}

		scratch.offset += size;
		return offset;
	}

	void flush_attribute_scratch(AttributeScratch &scratch)
	{
		if (!scratch.buffer || scratch.offset == scratch.flushed_to)
			return;

		host.unmap(scratch.buffer.get(), GRANITE_MEMORY_ACCESS_WRITE_BIT,
		           scratch.flushed_to, scratch.offset - scratch.flushed_to);

		if (scratch.gpu_buffer != scratch.buffer)
			host.transfer_copy(scratch.gpu_buffer.get(), scratch.buffer.get(), scratch.flushed_to,
			                   scratch.offset - scratch.flushed_to);

		scratch.flushed_to = scratch.offset;
	}

	void reserve_attribute_scratch(VkDeviceSize size, AttributeScratch &scratch)
	{
		VkDeviceSize align = ssbo_alignment;
		scratch.offset = align_offset(scratch.offset, align);

		if (!scratch.buffer || scratch.offset + size > scratch.size)
		{
			const uint32_t gpu_kind = uint32_t(GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE);
			const uint32_t host_kind = uint32_t(GRANITE_BUFFER_DOMAIN_CACHED_HOST);
			const VkDeviceSize want = std::max<VkDeviceSize>(size, attribute_scratch_size);
			const uint64_t done = timeline_value;

			flush_attribute_scratch(scratch);

			if (scratch.buffer && scratch.buffer != scratch.gpu_buffer)
				pgs_scratch_pool_retire(&retired_attribute_scratch, scratch.buffer.release(), scratch.size, host_kind,
				                        release_buffer);
			scratch.buffer.reset();
			pgs_scratch_pool_retire(&retired_attribute_scratch, scratch.gpu_buffer.release(), scratch.size, gpu_kind,
			                        release_buffer);

			granite_buffer_info info = {};
			info.size = want;
			info.domain = GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE;
			info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

			scratch.gpu_buffer = BufferHandle(static_cast<granite_buffer_handle *>(
					pgs_scratch_pool_take(&retired_attribute_scratch, want, gpu_kind, done)));
			if (!scratch.gpu_buffer)
				scratch.gpu_buffer = BufferHandle(host.create(&info));
			scratch.offset = 0;
			scratch.size = scratch.gpu_buffer->state.info.size;
			scratch.flushed_to = 0;

			if (host.map(scratch.gpu_buffer.get(), 0))
			{
				scratch.buffer = scratch.gpu_buffer;
			}
			else
			{
				info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
				info.domain = GRANITE_BUFFER_DOMAIN_CACHED_HOST;
				info.size = scratch.size;
				scratch.buffer = BufferHandle(static_cast<granite_buffer_handle *>(
						pgs_scratch_pool_take(&retired_attribute_scratch, scratch.size, host_kind, done)));
				if (!scratch.buffer)
					scratch.buffer = BufferHandle(host.create(&info));
			}
		}
	}
};
}
