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

#include "hash.hpp"
#include "object_pool.hpp"
#include "temporary_hashmap.hpp"
#include "vulkan_headers.hpp"
#include "sampler.hpp"
#include "limits.hpp"
#include "dynamic_array.hpp"
#include <utility>
#include <vector>
#include "cookie.hpp"
#include "memory_allocator.hpp"
#include "descriptor_set.h"

namespace Vulkan
{
class Device;
struct ArraySizeAccessMeta
{
	uint8_t array_size : 7;
	uint8_t requires_descriptor_size : 1;
};
static_assert(sizeof(ArraySizeAccessMeta) == sizeof(uint8_t), "Unexpected bitfield padding.");

struct DescriptorSetLayout
{
	uint32_t sampled_image_mask = 0;
	uint32_t storage_image_mask = 0;
	uint32_t uniform_buffer_mask = 0;
	uint32_t storage_buffer_mask = 0;
	uint32_t rtas_mask = 0;
	uint32_t sampled_texel_buffer_mask = 0;
	uint32_t storage_texel_buffer_mask = 0;
	uint32_t input_attachment_mask = 0;
	uint32_t sampler_mask = 0;
	uint32_t separate_image_mask = 0;
	uint32_t fp_mask = 0;
	uint32_t immutable_sampler_mask = 0;
	ArraySizeAccessMeta meta[VULKAN_NUM_BINDINGS] = {};
	enum { UNSIZED_ARRAY = 0x7f };
};

/* A layout's bindings as the C takes them (descriptor_set.h) */
static inline granite_set_bindings granite_bindings_from(const DescriptorSetLayout &layout)
{
	granite_set_bindings bindings;
	bindings.sampled_image_mask = layout.sampled_image_mask;
	bindings.storage_image_mask = layout.storage_image_mask;
	bindings.uniform_buffer_mask = layout.uniform_buffer_mask;
	bindings.storage_buffer_mask = layout.storage_buffer_mask;
	bindings.sampled_texel_buffer_mask = layout.sampled_texel_buffer_mask;
	bindings.storage_texel_buffer_mask = layout.storage_texel_buffer_mask;
	bindings.input_attachment_mask = layout.input_attachment_mask;
	bindings.sampler_mask = layout.sampler_mask;
	bindings.separate_image_mask = layout.separate_image_mask;
	bindings.immutable_sampler_mask = layout.immutable_sampler_mask;
	for (unsigned i = 0; i < VULKAN_NUM_BINDINGS; i++)
		bindings.array_size[i] = layout.meta[i].array_size;
	return bindings;
}

static const unsigned VULKAN_NUM_SETS_PER_POOL = GRANITE_SETS_PER_POOL;
static const unsigned VULKAN_DESCRIPTOR_RING_SIZE = 16;

/* The sets themselves: descriptor_set.c. These classes are their C++
 * face, their methods that need the device in device.cpp. */

class DescriptorSetAllocator;
class BindlessDescriptorPool;
class ImageView;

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
	void push_texture(const ImageView &view);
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

class DescriptorSetAllocator : public HashedObject<DescriptorSetAllocator>
{
public:
	DescriptorSetAllocator(Util::Hash hash, Device *device, const DescriptorSetLayout &layout,
	                       const uint32_t *stages_for_bindings);
	~DescriptorSetAllocator();
	void operator=(const DescriptorSetAllocator &) = delete;
	DescriptorSetAllocator(const DescriptorSetAllocator &) = delete;

	void begin_frame();
	VkDescriptorSet request_descriptor_set(unsigned thread_index, unsigned frame_context)
	{
		VK_ASSERT(!allocator.bindless);
		return granite_descriptor_allocator_request(&allocator, thread_index, frame_context);
	}

	VkDescriptorSetLayout get_layout_for_pool() const
	{
		return allocator.set_layout_pool;
	}

	VkDescriptorSetLayout get_layout_for_push() const
	{
		return allocator.set_layout_push;
	}

	void clear()
	{
		granite_descriptor_allocator_clear(&allocator);
	}

	// Legacy descriptors.
	VkDescriptorPool allocate_bindless_pool(unsigned num_sets, unsigned num_descriptors)
	{
		return granite_descriptor_allocator_bindless_pool(&allocator, num_sets, num_descriptors);
	}

	/* the allocator the descriptor binder asks for sets */
	granite_descriptor_allocator *get_set_allocator()
	{
		return &allocator;
	}

private:
	friend class BindlessDescriptorPool;
	Device *device;
	granite_descriptor_allocator allocator;
};
}
