/* Copyright (c) 2017-2026 Hans-Kristian Arntzen
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#pragma once

#include "vulkan_headers.hpp"
#include "vulkan_common.hpp"
#include "memory_allocator.h"
#include <stddef.h>
#include <stdint.h>

/* Device memory: memory_allocator.c (memory_allocator.h), here as the
 * classes the rest of Granite calls. */

namespace Vulkan
{
class Device;

/* What the memory is for: whether it is a buffer (linear) or an image,
 * and its priority under pressure. */
enum class AllocationMode : uint8_t
{
	LinearHostMappable = GRANITE_ALLOCATION_LINEAR_HOST_MAPPABLE,
	LinearDevice = GRANITE_ALLOCATION_LINEAR_DEVICE,
	LinearDeviceHighPriority = GRANITE_ALLOCATION_LINEAR_DEVICE_HIGH_PRIORITY,
	OptimalResource = GRANITE_ALLOCATION_OPTIMAL_RESOURCE,
	OptimalRenderTarget = GRANITE_ALLOCATION_OPTIMAL_RENDER_TARGET,
	Count
};

enum MemoryAccessFlag : uint32_t
{
	MEMORY_ACCESS_WRITE_BIT = GRANITE_MEMORY_ACCESS_WRITE_BIT,
	MEMORY_ACCESS_READ_BIT = GRANITE_MEMORY_ACCESS_READ_BIT,
	MEMORY_ACCESS_READ_WRITE_BIT = MEMORY_ACCESS_WRITE_BIT | MEMORY_ACCESS_READ_BIT
};
using MemoryAccessFlags = uint32_t;

class DeviceAllocator;

struct DeviceAllocation
{
	friend class DeviceAllocator;

public:
	inline VkDeviceMemory get_memory() const
	{
		return alloc.memory;
	}

	inline VkDeviceSize get_offset() const
	{
		return alloc.offset;
	}

	inline VkDeviceSize get_size() const
	{
		return alloc.size;
	}

	/* (the memory type index) */
	inline uint32_t get_memory_type() const
	{
		return alloc.type;
	}

	inline void free_immediate(DeviceAllocator &allocator);

private:
	gs_vk_alloc_t alloc = {};
};

typedef granite_heap_budget HeapBudget;

class DeviceAllocator
{
public:
	/* (in device.cpp: what it takes from the device) */
	void init(Device *device);
	~DeviceAllocator()
	{
		granite_device_allocator_deinit(&allocator);
	}

	bool allocate_generic_memory(VkDeviceSize size, VkDeviceSize alignment, AllocationMode mode,
	                             uint32_t memory_type, DeviceAllocation *alloc)
	{
		return granite_device_allocator_allocate_buffer(&allocator, size, alignment, unsigned(mode), memory_type,
		                                                &alloc->alloc) != 0;
	}
	bool allocate_image_memory(VkDeviceSize size, VkDeviceSize alignment, AllocationMode mode,
	                           uint32_t memory_type, VkImage image, DeviceAllocation *alloc)
	{
		return granite_device_allocator_allocate_image(&allocator, size, alignment, unsigned(mode), memory_type,
		                                               image, &alloc->alloc) != 0;
	}
	void free(DeviceAllocation &alloc)
	{
		granite_device_allocator_free(&allocator, &alloc.alloc);
	}

	/* Empty blocks back to the driver. */
	void garbage_collect()
	{
		granite_device_allocator_garbage_collect(&allocator);
	}
	void *map_memory(const DeviceAllocation &alloc, MemoryAccessFlags flags, VkDeviceSize offset, VkDeviceSize length)
	{
		return granite_device_allocator_map(&allocator, &alloc.alloc, flags, offset, length);
	}
	void unmap_memory(const DeviceAllocation &alloc, MemoryAccessFlags flags, VkDeviceSize offset, VkDeviceSize length)
	{
		granite_device_allocator_unmap(&allocator, &alloc.alloc, flags, offset, length);
	}

	void get_memory_budget(HeapBudget *heaps)
	{
		granite_device_allocator_get_budget(&allocator, heaps);
	}

private:
	granite_device_allocator allocator = {};
};

inline void DeviceAllocation::free_immediate(DeviceAllocator &allocator)
{
	allocator.free(*this);
}

// Avoid cross-dependency in header.
class Buffer;

struct CachedImageView
{
	VkImageView view;
};

struct CachedBufferView
{
	VkBufferView view;
};

struct BufferViewCreateInfo;

/* Makes and frees the device's image views, buffer views and samplers. */
class ViewFactory
{
public:
	bool init(Device *device);
	void teardown() {}

	bool create_image_view(const VkImageViewCreateInfo &info, VkImageUsageFlags usage, CachedImageView &view);
	void free_image_view(const CachedImageView &view);
	bool create_buffer_view(const BufferViewCreateInfo &info, CachedBufferView &view);
	void free_buffer_view(const CachedBufferView &view);

	VkSampler create_sampler(const VkSamplerCreateInfo *info);
	void destroy_sampler(VkSampler sampler);

private:
	Device *device = nullptr;
};
}
