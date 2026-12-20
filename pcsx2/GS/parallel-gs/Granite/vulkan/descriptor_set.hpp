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

#include "image_make.h"
#include "hash.h"
#include "object_pool.hpp"
#include "vulkan_headers.h"
#include "object_cache.h"
#include "granite_limits.h"
#include <utility>
#include <vector>
#include "vulkan_common.hpp"
#include "memory_allocator.hpp"
#include "descriptor_set.h"
#include "resource_layout.h"

namespace Vulkan
{
class Device;

/* (resource_layout.h: what a shader binds in one set, read straight
 * from the shader bank; a binding's metadata is a byte, its array size in
 * the low 7 bits) */
typedef granite_set_layout DescriptorSetLayout;

static const unsigned VULKAN_NUM_SETS_PER_POOL = GRANITE_SETS_PER_POOL;
static const unsigned VULKAN_DESCRIPTOR_RING_SIZE = 16;

/* The sets themselves: descriptor_set.c. These classes are their C++
 * face, their methods that need the device in device.cpp. */

class BindlessDescriptorPool;
/* A descriptor set layout's allocator, cached (object_cache.h). */
typedef granite_set_allocator DescriptorSetAllocator;
typedef ::granite_image_handle Image; /* (image_make.h) */

struct BindlessDescriptorPoolDeleter
{
	void operator()(BindlessDescriptorPool *pool);
};

struct BindlessDescriptorSet
{
	union Handle
	{
		VkDescriptorSet set;
		VkDeviceSize offset;
	} handle = {};

	bool valid = false;

	explicit operator bool() const { return valid; }
};

class BindlessDescriptorPool : public Util::IntrusivePtrEnabled<BindlessDescriptorPool, BindlessDescriptorPoolDeleter, HandleCounter>
{
public:
	friend struct BindlessDescriptorPoolDeleter;
	explicit BindlessDescriptorPool(Device *device, DescriptorSetAllocator *allocator, VkDescriptorPool pool,
	                                uint32_t total_sets, uint32_t total_descriptors);
	~BindlessDescriptorPool();
	void operator=(const BindlessDescriptorPool &) = delete;
	BindlessDescriptorPool(const BindlessDescriptorPool &) = delete;

	void reset()
	{
		granite_bindless_pool_reset(&pool);
	}
	bool allocate_descriptors(unsigned count)
	{
		return granite_bindless_pool_allocate(&pool, count) != 0;
	}
	BindlessDescriptorSet get_descriptor_set() const
	{
		BindlessDescriptorSet set;
		set.handle.set = pool.set;
		set.valid = pool.set_valid != 0;
		return set;
	}
	// The first descriptor of the range the last allocate_descriptors()
	// took, as the shader indexes the set: the pool holds one set, every
	// range at its own place in it.
	uint32_t get_descriptor_base() const
	{
		return pool.descriptor_base;
	}
	void push_texture(const Image &image);
	/* (the C state, for the recording in C) */
	granite_bindless_pool *get_state()
	{
		return &pool;
	}
	void update()
	{
		granite_bindless_pool_update(&pool);
	}

private:
	Device *device;
	granite_bindless_pool pool;
};
using BindlessDescriptorPoolHandle = Util::IntrusivePtr<BindlessDescriptorPool>;

enum class BindlessResourceType
{
	Image
};

}
