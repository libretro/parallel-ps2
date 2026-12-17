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

#ifndef GRANITE_DESCRIPTOR_BINDER_H
#define GRANITE_DESCRIPTOR_BINDER_H

#include "granite_limits.h"

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif
#include "descriptor_set.h"
#include "pipeline_layout.h"

/* What a command buffer has bound (descriptor_binder.c): each set's
 * resources, the push constants, and which sets must be written again or
 * only bound again before the next draw or dispatch. A resource is known
 * by its cookie, so binding the one already bound changes nothing. */


/* What a pipeline layout means to the binder, made with the layout. */
typedef struct granite_binder_layout
{
	uint64_t hash;
	uint64_t push_constant_layout_hash;
	const granite_pipeline_layout *pipeline_layout;
	/* each set's allocator, or none for a set the layout leaves out */
	granite_descriptor_allocator *allocators[GRANITE_NUM_DESCRIPTOR_SETS];
	uint32_t descriptor_set_mask;
	uint32_t bindless_set_mask;
} granite_binder_layout;

typedef struct granite_descriptor_binder
{
	granite_resource_binding bindings[GRANITE_NUM_DESCRIPTOR_SETS][GRANITE_NUM_BINDINGS];
	/* what each binding holds (buffer, view, image), and its sampler */
	uint64_t cookies[GRANITE_NUM_DESCRIPTOR_SETS][GRANITE_NUM_BINDINGS];
	uint64_t secondary_cookies[GRANITE_NUM_DESCRIPTOR_SETS][GRANITE_NUM_BINDINGS];
	uint8_t push_constant_data[GRANITE_PUSH_CONSTANT_SIZE];
	VkDescriptorSet bindless_sets[GRANITE_NUM_DESCRIPTOR_SETS];
	VkDescriptorSet allocated_sets[GRANITE_NUM_DESCRIPTOR_SETS];
	/* sets to write afresh, and sets to bind again as they are */
	uint32_t dirty_realloc;
	uint32_t dirty_rebind;
} granite_descriptor_binder;

#ifdef __cplusplus
extern "C" {
#endif

/* A pipeline layout's binder layout: its hash, its push constant
 * layout's, the layout itself, each set's allocator, and which sets are
 * used and which of those are bindless. */
void granite_binder_layout_init(granite_binder_layout *layout, uint64_t hash, uint64_t push_constant_layout_hash,
	const granite_pipeline_layout *pipeline_layout, granite_descriptor_allocator *const *allocators,
	uint32_t descriptor_set_mask, uint32_t bindless_set_mask);

void granite_binder_init(granite_descriptor_binder *binder);

/* A new recording: every set written afresh, nothing known bound. */
void granite_binder_begin(granite_descriptor_binder *binder);

void granite_binder_set_buffer(granite_descriptor_binder *binder, unsigned set, unsigned binding, VkBuffer buffer,
	uint64_t cookie, VkDeviceSize offset, VkDeviceSize range);
void granite_binder_set_buffer_view(granite_descriptor_binder *binder, unsigned set, unsigned binding,
	VkBufferView view, uint64_t cookie);
void granite_binder_set_image(granite_descriptor_binder *binder, unsigned set, unsigned binding, VkImageView view,
	VkImageLayout layout, uint64_t cookie);
/* The samplers the device makes itself (Device::init_stock_samplers),
 * an index into its stock_samplers. */
enum granite_stock_sampler
{
	GRANITE_STOCK_SAMPLER_NEAREST_CLAMP,
	GRANITE_STOCK_SAMPLER_LINEAR_CLAMP,
	GRANITE_STOCK_SAMPLER_NEAREST_WRAP,
	GRANITE_STOCK_SAMPLER_LINEAR_WRAP,
	GRANITE_STOCK_SAMPLER_COUNT
};

/* stock sampler @stock (a granite_stock_sampler) of the device's
 * @stock_samplers */
void granite_binder_set_sampler(granite_descriptor_binder *binder, unsigned set, unsigned binding,
	const VkSampler *stock_samplers, unsigned stock);
void granite_binder_set_bindless(granite_descriptor_binder *binder, unsigned set, VkDescriptorSet descriptor_set);

/* Moving from layout @from (none: the first) to @to: the sets from the
 * first that differs on are bound again, and those that differ written
 * afresh. Returns 1 if the push constants must be pushed again. */
int granite_binder_change_layout(granite_descriptor_binder *binder, const granite_binder_layout *from,
	const granite_binder_layout *to);

/* Before a draw or dispatch: pushes the push set, writes the sets that
 * changed into new descriptor sets, and binds the sets in @layout in
 * runs of consecutive sets. */
void granite_binder_flush(granite_descriptor_binder *binder, const granite_binder_layout *layout,
	const struct VulkanDeviceTable *table, VkDevice device, VkCommandBuffer cmd, VkPipelineBindPoint bind_point,
	unsigned thread_index, unsigned frame_index);

#ifdef __cplusplus
}
#endif

#endif
