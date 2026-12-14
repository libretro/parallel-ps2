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

#ifndef GRANITE_DESCRIPTOR_SET_H
#define GRANITE_DESCRIPTOR_SET_H

#include <stddef.h>
#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* Descriptor sets (descriptor_set.c): a set layout made from a shader's
 * bindings, the sets of one layout handed out per thread and frame from
 * pools of GRANITE_SETS_PER_POOL made ahead, and bindless pools -- one
 * set of every descriptor, handed out a range at a time. */

#define GRANITE_NUM_BINDINGS 32
#define GRANITE_NUM_BINDINGS_BINDLESS_VARYING (16 * 1024)
#define GRANITE_SETS_PER_POOL 64
/* an array size that marks a binding bindless (unsized) */
#define GRANITE_UNSIZED_ARRAY 0x7f

/* A set layout's bindings: a mask per descriptor type, bit i for
 * binding i, and each binding's array size. */
typedef struct granite_set_bindings
{
	uint32_t sampled_image_mask;
	uint32_t storage_image_mask;
	uint32_t uniform_buffer_mask;
	uint32_t storage_buffer_mask;
	uint32_t sampled_texel_buffer_mask;
	uint32_t storage_texel_buffer_mask;
	uint32_t input_attachment_mask;
	uint32_t sampler_mask;
	uint32_t separate_image_mask;
	/* samplers baked into the layout: no update template entry */
	uint32_t immutable_sampler_mask;
	uint8_t array_size[GRANITE_NUM_BINDINGS];
} granite_set_bindings;

typedef struct granite_descriptor_pool
{
	/* VK_NULL_HANDLE for one past the first with overallocation: its
	 * sets come from the first pool */
	VkDescriptorPool pool;
	VkDescriptorSet sets[GRANITE_SETS_PER_POOL];
} granite_descriptor_pool;

/* one thread's sets for one frame: the pools, and the next set to hand */
typedef struct granite_descriptor_state
{
	granite_descriptor_pool *pools;
	uint32_t count, capacity;
	uint32_t offset;
} granite_descriptor_state;

typedef struct granite_descriptor_allocator
{
	VkDevice device;
	const struct VulkanDeviceTable *table;
	VkDescriptorSetLayout set_layout_pool;
	VkDescriptorSetLayout set_layout_push;
	int bindless;
	int overallocation;
	/* (one a binding and type: a binding of more than one type is an
	 * aliasing Granite asserts against, but is still made) */
	VkDescriptorPoolSize pool_sizes[GRANITE_NUM_BINDINGS * 9];
	uint32_t pool_size_count;
	/* thread i's, frame f's: states[i * num_frames + f] */
	granite_descriptor_state *states;
	uint32_t num_threads, num_frames;
} granite_descriptor_allocator;

/* A bindless pool: one set of every descriptor it has, ranges of it
 * handed out from where the last ended and written while bound. */
typedef struct granite_bindless_pool
{
	granite_descriptor_allocator *allocator;
	VkDescriptorPool pool;
	VkDescriptorSet set;
	int set_valid;
	uint32_t descriptor_base;
	uint32_t allocated;
	uint32_t total;
	/* a range's writes, made at most the pool's every descriptor */
	VkDescriptorImageInfo *infos;
	uint32_t write_count;
} granite_bindless_pool;

#ifdef __cplusplus
extern "C" {
#endif

/* Makes the set layouts for bindings (stages[i] the stages binding i is
 * seen by, 0 for none; a layout whose binding 0 is unsized is bindless,
 * which wants descriptor indexing and one binding), a push layout too
 * with push descriptors, and -- not bindless -- each thread's and
 * frame's state, the first pool of each of thread 0's frames made now.
 * Returns 0 when there is no room for the states; a layout the driver
 * will not make is left VK_NULL_HANDLE (and logged). */
int granite_descriptor_allocator_init(granite_descriptor_allocator *allocator, VkDevice device,
	const struct VulkanDeviceTable *table, const granite_set_bindings *bindings, const uint32_t *stages,
	uint32_t num_threads, uint32_t num_frames, int descriptor_indexing, int push_descriptor, int overallocation);
/* Destroys the pools and the layouts. */
void granite_descriptor_allocator_deinit(granite_descriptor_allocator *allocator);

/* A frame starting (no command buffers alive): with the thread or frame
 * count changed, the states made again; this frame's offsets back to 0
 * for every thread. 0 when there is no room. */
int granite_descriptor_allocator_begin_frame(granite_descriptor_allocator *allocator, uint32_t num_threads,
	uint32_t num_frames, uint32_t frame_index);
/* The next set of the layout for a thread in a frame; another pool made
 * when this frame's are used up. VK_NULL_HANDLE when none can be made. */
VkDescriptorSet granite_descriptor_allocator_request(granite_descriptor_allocator *allocator, uint32_t thread_index,
	uint32_t frame_index);
/* Every pool destroyed, the states kept. */
void granite_descriptor_allocator_clear(granite_descriptor_allocator *allocator);

/* A bindless layout's pool of num_sets sets and num_descriptors, update
 * after bind; VK_NULL_HANDLE for a layout not bindless or when the
 * driver makes none. */
VkDescriptorPool granite_descriptor_allocator_bindless_pool(granite_descriptor_allocator *allocator,
	uint32_t num_sets, uint32_t num_descriptors);

/* A bindless pool over pool (num_descriptors, at most
 * GRANITE_NUM_BINDINGS_BINDLESS_VARYING); 0 when there is no room for
 * its writes. */
int granite_bindless_pool_init(granite_bindless_pool *bindless, granite_descriptor_allocator *allocator,
	VkDescriptorPool pool, uint32_t num_descriptors);
/* The room given back (the pool itself is the caller's to destroy). */
void granite_bindless_pool_deinit(granite_bindless_pool *bindless);
/* Back to empty: the pool reset, the set gone. */
void granite_bindless_pool_reset(granite_bindless_pool *bindless);
/* A range of count descriptors from where the last ended, the set made
 * on the first; 0 when they do not fit or no set can be made. */
int granite_bindless_pool_allocate(granite_bindless_pool *bindless, uint32_t count);
/* A sampled image written next into the range. */
void granite_bindless_pool_push_texture(granite_bindless_pool *bindless, VkImageView view, VkImageLayout layout);
/* The range's writes made. */
void granite_bindless_pool_update(granite_bindless_pool *bindless);

#ifdef __cplusplus
}
#endif

#endif
