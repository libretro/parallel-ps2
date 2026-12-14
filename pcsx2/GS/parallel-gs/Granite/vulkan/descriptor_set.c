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

/* Descriptor sets (descriptor_set.h). */

#include <stdlib.h>
#include <string.h>

#include "descriptor_set.h"

/* Granite's log (logging.hpp), the frontend's from any thread. */
void pgs_log(int level, const char *fmt, ...);

/* --- the set layout ------------------------------------------------------ */

static void granite_descriptor_add_binding(granite_descriptor_allocator *allocator,
	VkDescriptorSetLayoutBinding *bindings, uint32_t *count, uint32_t binding, VkDescriptorType type,
	uint32_t array_size, uint32_t pool_array_size, uint32_t stages)
{
	VkDescriptorSetLayoutBinding *const b = &bindings[(*count)++];
	b->binding            = binding;
	b->descriptorType     = type;
	b->descriptorCount    = array_size;
	b->stageFlags         = stages;
	b->pImmutableSamplers = NULL;
	allocator->pool_sizes[allocator->pool_size_count].type            = type;
	allocator->pool_sizes[allocator->pool_size_count].descriptorCount = pool_array_size;
	allocator->pool_size_count++;
}

/* --- the pools ------------------------------------------------------------ */

/* Another pool of sets for a thread and frame. With overallocation only
 * the first is a VkDescriptorPool; the rest take their sets from it. */
static int granite_descriptor_add_pool(granite_descriptor_allocator *allocator, granite_descriptor_state *state)
{
	VkDescriptorPoolCreateInfo info;
	VkDescriptorSetAllocateInfo alloc;
	VkDescriptorSetLayout layouts[GRANITE_SETS_PER_POOL];
	granite_descriptor_pool *pool;
	uint32_t i;

	if (state->count == state->capacity)
	{
		const uint32_t capacity = state->capacity ? state->capacity * 2 : 8;
		granite_descriptor_pool *const pools =
			(granite_descriptor_pool *)realloc(state->pools, capacity * sizeof(*pools));
		if (!pools)
			return 0;
		state->pools    = pools;
		state->capacity = capacity;
	}
	pool = &state->pools[state->count];

	memset(&info, 0, sizeof(info));
	info.sType   = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	info.maxSets = GRANITE_SETS_PER_POOL;
	if (allocator->pool_size_count)
	{
		info.poolSizeCount = allocator->pool_size_count;
		info.pPoolSizes    = allocator->pool_sizes;
	}
	/* (no point in a new pool when the first can go on) */
	if (allocator->overallocation)
		info.flags |= VK_DESCRIPTOR_POOL_CREATE_ALLOW_OVERALLOCATION_POOLS_BIT_NV
			| VK_DESCRIPTOR_POOL_CREATE_ALLOW_OVERALLOCATION_SETS_BIT_NV;

	pool->pool = VK_NULL_HANDLE;
	if ((!allocator->overallocation || state->count == 0)
		&& allocator->table->vkCreateDescriptorPool(allocator->device, &info, NULL, &pool->pool) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to create descriptor pool.\n");
		return 0;
	}

	for (i = 0; i < GRANITE_SETS_PER_POOL; i++)
		layouts[i] = allocator->set_layout_pool;
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	alloc.descriptorPool     = pool->pool != VK_NULL_HANDLE ? pool->pool : state->pools[0].pool;
	alloc.descriptorSetCount = GRANITE_SETS_PER_POOL;
	alloc.pSetLayouts        = layouts;
	if (allocator->table->vkAllocateDescriptorSets(allocator->device, &alloc, pool->sets) != VK_SUCCESS)
		pgs_log(3, "Failed to allocate descriptor sets.\n");
	state->count++;
	return 1;
}

/* The first pool of each frame of thread index 0 (the one that records
 * what draws; the others take theirs as they first ask), and room for a
 * few more, made now. */
static void granite_descriptor_prime_pools(granite_descriptor_allocator *allocator)
{
	const uint32_t states = allocator->num_threads * allocator->num_frames;
	uint32_t i;
	for (i = 0; i < allocator->num_frames && i < states; i++)
	{
		granite_descriptor_state *const state = &allocator->states[i];
		if (state->count)
			continue;
		if (state->capacity < 8)
		{
			granite_descriptor_pool *const pools =
				(granite_descriptor_pool *)realloc(state->pools, 8 * sizeof(*pools));
			if (pools)
			{
				state->pools    = pools;
				state->capacity = 8;
			}
		}
		granite_descriptor_add_pool(allocator, state);
	}
}

/* The states for num_threads x num_frames, those there kept (by place). */
static int granite_descriptor_resize_states(granite_descriptor_allocator *allocator, uint32_t num_threads,
	uint32_t num_frames)
{
	const uint32_t old_count = allocator->num_threads * allocator->num_frames;
	const uint32_t count     = num_threads * num_frames;
	granite_descriptor_state *states;
	uint32_t i;

	/* (states past the new count dropped as the vector's resize did:
	 * their memory freed, their pools not destroyed) */
	for (i = count; i < old_count; i++)
		free(allocator->states[i].pools);
	states = (granite_descriptor_state *)realloc(allocator->states, (count ? count : 1) * sizeof(*states));
	if (!states)
		return 0;
	for (i = old_count; i < count; i++)
		memset(&states[i], 0, sizeof(states[i]));
	allocator->states      = states;
	allocator->num_threads = num_threads;
	allocator->num_frames  = num_frames;
	return 1;
}

/* --- the allocator ----------------------------------------------------- */

int granite_descriptor_allocator_init(granite_descriptor_allocator *allocator, VkDevice device,
	const struct VulkanDeviceTable *table, const granite_set_bindings *set_bindings, const uint32_t *stages,
	uint32_t num_threads, uint32_t num_frames, int descriptor_indexing, int push_descriptor, int overallocation)
{
	VkDescriptorSetLayoutBinding bindings[GRANITE_NUM_BINDINGS * 9];
	VkDescriptorSetLayoutCreateInfo info;
	VkDescriptorSetLayoutBindingFlagsCreateInfo flags;
	VkDescriptorBindingFlags binding_flags = 0;
	uint32_t binding_count = 0;
	uint32_t i;

	memset(allocator, 0, sizeof(*allocator));
	allocator->device         = device;
	allocator->table          = table;
	allocator->overallocation = overallocation;
	allocator->bindless       = set_bindings->array_size[0] == GRANITE_UNSIZED_ARRAY;

	if (!allocator->bindless && !granite_descriptor_resize_states(allocator, num_threads, num_frames))
		return 0;

	if (allocator->bindless && !descriptor_indexing)
	{
		pgs_log(3, "Cannot support descriptor indexing on this device.\n");
		return 1;
	}

	memset(&info, 0, sizeof(info));
	memset(&flags, 0, sizeof(flags));
	info.sType  = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	flags.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
	if (allocator->bindless)
	{
		info.flags |= VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
		info.pNext          = &flags;
		flags.bindingCount  = 1;
		flags.pBindingFlags = &binding_flags;
		binding_flags = VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT
			| VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
	}

	for (i = 0; i < GRANITE_NUM_BINDINGS; i++)
	{
		const uint32_t bit = 1u << i;
		uint32_t array_size = set_bindings->array_size[i];
		uint32_t pool_array_size;
		if (stages[i] == 0)
			continue;
		if (array_size == GRANITE_UNSIZED_ARRAY)
		{
			array_size      = GRANITE_NUM_BINDINGS_BINDLESS_VARYING;
			pool_array_size = array_size;
		}
		else
			pool_array_size = array_size * GRANITE_SETS_PER_POOL;

#define GRANITE_BINDING(mask, type)                                                                            \
	if (set_bindings->mask & bit)                                                                                 \
		granite_descriptor_add_binding(allocator, bindings, &binding_count, i, type, array_size, pool_array_size, \
			stages[i]);
		GRANITE_BINDING(sampled_image_mask, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
		GRANITE_BINDING(sampled_texel_buffer_mask, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
		GRANITE_BINDING(storage_texel_buffer_mask, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
		GRANITE_BINDING(storage_image_mask, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
		GRANITE_BINDING(uniform_buffer_mask, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
		GRANITE_BINDING(storage_buffer_mask, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
		GRANITE_BINDING(input_attachment_mask, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)
		GRANITE_BINDING(separate_image_mask, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
		GRANITE_BINDING(sampler_mask, VK_DESCRIPTOR_TYPE_SAMPLER)
#undef GRANITE_BINDING
	}

	if (binding_count)
	{
		info.bindingCount = binding_count;
		info.pBindings    = bindings;
		if (allocator->bindless && binding_count != 1)
		{
			pgs_log(3, "Using bindless but have bindingCount != 1.\n");
			return 1;
		}
	}

	if (table->vkCreateDescriptorSetLayout(device, &info, NULL, &allocator->set_layout_pool) != VK_SUCCESS)
		pgs_log(3, "Failed to create descriptor set layout.");
	if (!allocator->bindless && push_descriptor)
	{
		info.flags |= VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
		if (table->vkCreateDescriptorSetLayout(device, &info, NULL, &allocator->set_layout_push) != VK_SUCCESS)
			pgs_log(3, "Failed to create descriptor set layout.");
	}

	if (!allocator->bindless && allocator->set_layout_pool != VK_NULL_HANDLE)
		granite_descriptor_prime_pools(allocator);
	return 1;
}

void granite_descriptor_allocator_clear(granite_descriptor_allocator *allocator)
{
	const uint32_t states = allocator->num_threads * allocator->num_frames;
	uint32_t i, p;
	for (i = 0; i < states; i++)
	{
		granite_descriptor_state *const state = &allocator->states[i];
		for (p = 0; p < state->count; p++)
			allocator->table->vkDestroyDescriptorPool(allocator->device, state->pools[p].pool, NULL);
		state->count  = 0;
		state->offset = 0;
	}
}

void granite_descriptor_allocator_deinit(granite_descriptor_allocator *allocator)
{
	const uint32_t states = allocator->num_threads * allocator->num_frames;
	uint32_t i;
	allocator->table->vkDestroyDescriptorSetLayout(allocator->device, allocator->set_layout_pool, NULL);
	allocator->table->vkDestroyDescriptorSetLayout(allocator->device, allocator->set_layout_push, NULL);
	granite_descriptor_allocator_clear(allocator);
	for (i = 0; i < states; i++)
		free(allocator->states[i].pools);
	free(allocator->states);
	allocator->states      = NULL;
	allocator->num_threads = 0;
	allocator->num_frames  = 0;
}

int granite_descriptor_allocator_begin_frame(granite_descriptor_allocator *allocator, uint32_t num_threads,
	uint32_t num_frames, uint32_t frame_index)
{
	uint32_t i;
	if (allocator->bindless)
		return 1;
	/* (with no command buffers alive: no locks needed) */
	if (num_threads * num_frames != allocator->num_threads * allocator->num_frames)
	{
		if (!granite_descriptor_resize_states(allocator, num_threads, num_frames))
			return 0;
		granite_descriptor_prime_pools(allocator);
	}
	/* (the same count of states, indexed by the counts now) */
	allocator->num_threads = num_threads;
	allocator->num_frames  = num_frames;
	/* (all of them could go to 0; this frame's are enough) */
	for (i = 0; i < num_threads; i++)
		allocator->states[i * num_frames + frame_index].offset = 0;
	return 1;
}

VkDescriptorSet granite_descriptor_allocator_request(granite_descriptor_allocator *allocator, uint32_t thread_index,
	uint32_t frame_index)
{
	granite_descriptor_state *const state = &allocator->states[thread_index * allocator->num_frames + frame_index];
	const uint32_t pool_index = state->offset / GRANITE_SETS_PER_POOL;
	VkDescriptorSet set;
	if (pool_index >= state->count && !granite_descriptor_add_pool(allocator, state))
		return VK_NULL_HANDLE;
	set = state->pools[pool_index].sets[state->offset % GRANITE_SETS_PER_POOL];
	state->offset++;
	return set;
}

VkDescriptorPool granite_descriptor_allocator_bindless_pool(granite_descriptor_allocator *allocator,
	uint32_t num_sets, uint32_t num_descriptors)
{
	VkDescriptorPoolCreateInfo info;
	VkDescriptorPoolSize size;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	if (!allocator->bindless)
		return VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	info.flags         = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
	info.maxSets       = num_sets;
	info.poolSizeCount = 1;
	size                 = allocator->pool_sizes[0];
	size.descriptorCount = num_descriptors;
	info.pPoolSizes      = &size;
	if (allocator->table->vkCreateDescriptorPool(allocator->device, &info, NULL, &pool) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to create descriptor pool.\n");
		return VK_NULL_HANDLE;
	}
	return pool;
}

/* --- bindless pools ----------------------------------------------------- */

int granite_bindless_pool_init(granite_bindless_pool *bindless, granite_descriptor_allocator *allocator,
	VkDescriptorPool pool, uint32_t num_descriptors)
{
	memset(bindless, 0, sizeof(*bindless));
	bindless->allocator = allocator;
	bindless->pool      = pool;
	bindless->total = num_descriptors < GRANITE_NUM_BINDINGS_BINDLESS_VARYING ? num_descriptors
																		  : GRANITE_NUM_BINDINGS_BINDLESS_VARYING;
	bindless->infos = (VkDescriptorImageInfo *)malloc((bindless->total ? bindless->total : 1) * sizeof(*bindless->infos));
	return bindless->infos != NULL;
}

void granite_bindless_pool_deinit(granite_bindless_pool *bindless)
{
	free(bindless->infos);
	bindless->infos = NULL;
}

void granite_bindless_pool_reset(granite_bindless_pool *bindless)
{
	if (bindless->pool != VK_NULL_HANDLE)
		bindless->allocator->table->vkResetDescriptorPool(bindless->allocator->device, bindless->pool, 0);
	bindless->set             = VK_NULL_HANDLE;
	bindless->set_valid       = 0;
	bindless->descriptor_base = 0;
	bindless->allocated       = 0;
}

/* The set, of every descriptor the pool has. */
static int granite_bindless_pool_make_set(granite_bindless_pool *bindless)
{
	granite_descriptor_allocator *const allocator = bindless->allocator;
	VkDescriptorSetAllocateInfo info;
	VkDescriptorSetVariableDescriptorCountAllocateInfo count_info;
	uint32_t num_desc = bindless->total;
	if (!bindless->pool || !allocator->bindless)
		return 0;
	memset(&info, 0, sizeof(info));
	memset(&count_info, 0, sizeof(count_info));
	info.sType                    = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	info.descriptorPool           = bindless->pool;
	info.descriptorSetCount       = 1;
	info.pSetLayouts              = &allocator->set_layout_pool;
	count_info.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
	count_info.descriptorSetCount = 1;
	count_info.pDescriptorCounts  = &num_desc;
	info.pNext                    = &count_info;
	if (allocator->table->vkAllocateDescriptorSets(allocator->device, &info, &bindless->set) != VK_SUCCESS)
	{
		bindless->set = VK_NULL_HANDLE;
		return 0;
	}
	bindless->set_valid = 1;
	return 1;
}

int granite_bindless_pool_allocate(granite_bindless_pool *bindless, uint32_t count)
{
	/* One set a pool, of every descriptor the pool has, each allocation a
	 * range of it from where the last ended: a set made once and written
	 * at its range while bound, and a driver that backs a set with its
	 * layout's whole capacity charged for one set, not one a draw. */
	if (bindless->allocated + count > bindless->total)
		return 0;
	if (!bindless->set_valid && !granite_bindless_pool_make_set(bindless))
		return 0;
	bindless->descriptor_base = bindless->allocated;
	bindless->allocated += count;
	bindless->write_count = 0;
	return 1;
}

void granite_bindless_pool_push_texture(granite_bindless_pool *bindless, VkImageView view, VkImageLayout layout)
{
	VkDescriptorImageInfo *const info = &bindless->infos[bindless->write_count++];
	info->sampler     = VK_NULL_HANDLE;
	info->imageView   = view;
	info->imageLayout = layout;
}

void granite_bindless_pool_update(granite_bindless_pool *bindless)
{
	VkWriteDescriptorSet desc;
	if (!bindless->write_count)
		return;
	memset(&desc, 0, sizeof(desc));
	desc.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	desc.descriptorCount = bindless->write_count;
	desc.descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	desc.dstSet          = bindless->set;
	desc.dstArrayElement = bindless->descriptor_base;
	desc.pImageInfo      = bindless->infos;
	bindless->allocator->table->vkUpdateDescriptorSets(bindless->allocator->device, 1, &desc, 0, NULL);
}
