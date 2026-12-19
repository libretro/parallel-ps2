/* Granite's descriptor sets as descriptor_set.hpp had them at dcb8f4d3f, kept
 * as the reference tests/granitedescriptors checks descriptor_set.c
 * against. */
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

#include "../../pgs/old_hash.hpp"
#include "../../pgs/old_object_pool.hpp"
#include "vulkan_headers.h"
#include "granite_limits.h"
#include "dynamic_array.hpp"
#include <utility>
#include <vector>
#include "vulkan_common.hpp"
#include "memory_allocator.hpp"
#include "../../graniteinsertmap/insert_only_hash_map.hpp"

namespace Vulkan
{
/* (vulkan_common.hpp had it before the caches went to C) */
template <typename T>
using HashedObject = Util::IntrusiveHashMapEnabled<T>;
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

static const unsigned VULKAN_NUM_SETS_PER_POOL = 64;
static const unsigned VULKAN_DESCRIPTOR_RING_SIZE = 16;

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

	void reset();
	bool allocate_descriptors(unsigned count);
	BindlessDescriptorSet get_descriptor_set() const;
	// The first descriptor of the range the last allocate_descriptors()
	// took, as the shader indexes the set: the pool holds one set, every
	// range at its own place in it.
	uint32_t get_descriptor_base() const;

	void push_texture(const ImageView &view);
	void update();

private:
	Device *device;
	DescriptorSetAllocator *allocator;

	VkDescriptorPool desc_pool;

	BindlessDescriptorSet desc_set;

	uint32_t descriptor_base = 0;
	uint32_t allocated_descriptor_count = 0;
	uint32_t total_descriptors = 0;

	void push_texture(VkImageView view, VkImageLayout layout);
	Util::DynamicArray<VkDescriptorImageInfo> infos;
	uint32_t write_count = 0;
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
	VkDescriptorSet request_descriptor_set(unsigned thread_index, unsigned frame_context);

	VkDescriptorSetLayout get_layout_for_pool() const
	{
		return set_layout_pool;
	}

	VkDescriptorSetLayout get_layout_for_push() const
	{
		return set_layout_push;
	}

	void clear();

	// Legacy descriptors.
	VkDescriptorPool allocate_bindless_pool(unsigned num_sets, unsigned num_descriptors);
	BindlessDescriptorSet allocate_bindless_set(VkDescriptorPool pool, unsigned num_descriptors);
	void reset_bindless_pool(VkDescriptorPool pool);

private:
	Device *device;
	const VulkanDeviceTable &table;
	VkDescriptorSetLayout set_layout_pool = VK_NULL_HANDLE;
	VkDescriptorSetLayout set_layout_push = VK_NULL_HANDLE;

	struct Pool
	{
		VkDescriptorPool pool;
		VkDescriptorSet sets[VULKAN_NUM_SETS_PER_POOL];
	};

	struct PerThreadAndFrame
	{
		std::vector<Pool *> pools;
		Util::ObjectPool<Pool> object_pool;
		uint32_t offset = 0;
	};

	std::vector<PerThreadAndFrame> per_thread_and_frame;
	bool add_pool(PerThreadAndFrame &state);
	void prime_pools();
	std::vector<VkDescriptorPoolSize> pool_size;
	bool bindless = false;
};
}
