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

/* Descriptor binding state (descriptor_binder.h). */

#include <string.h>

#include "descriptor_binder.h"

void granite_binder_layout_init(granite_binder_layout *layout, uint64_t hash, uint64_t push_constant_layout_hash,
	const granite_pipeline_layout *pipeline_layout, granite_descriptor_allocator *const *allocators,
	uint32_t descriptor_set_mask, uint32_t bindless_set_mask)
{
	unsigned set;
	layout->hash = hash;
	layout->push_constant_layout_hash = push_constant_layout_hash;
	layout->pipeline_layout = pipeline_layout;
	for (set = 0; set < GRANITE_NUM_DESCRIPTOR_SETS; set++)
		layout->allocators[set] = allocators[set];
	layout->descriptor_set_mask = descriptor_set_mask;
	layout->bindless_set_mask = bindless_set_mask;
}

void granite_binder_init(granite_descriptor_binder *binder)
{
	memset(binder, 0, sizeof(*binder));
}

void granite_binder_begin(granite_descriptor_binder *binder)
{
	binder->dirty_realloc = ~0u;
	memset(binder->cookies, 0, sizeof(binder->cookies));
	memset(binder->secondary_cookies, 0, sizeof(binder->secondary_cookies));
}

void granite_binder_set_buffer(granite_descriptor_binder *binder, unsigned set, unsigned binding, VkBuffer buffer,
	uint64_t cookie, VkDeviceSize offset, VkDeviceSize range)
{
	VkDescriptorBufferInfo *b = &binder->bindings[set][binding].buffer;
	if (cookie != binder->cookies[set][binding] || b->offset != offset || b->range != range)
	{
		b->buffer = buffer;
		b->offset = offset;
		b->range = range;
	}
	binder->cookies[set][binding] = cookie;
	binder->secondary_cookies[set][binding] = 0;
	binder->dirty_realloc |= 1u << set;
}

void granite_binder_set_buffer_view(granite_descriptor_binder *binder, unsigned set, unsigned binding,
	VkBufferView view, uint64_t cookie)
{
	if (cookie == binder->cookies[set][binding])
		return;
	binder->bindings[set][binding].buffer_view.handle = view;
	binder->cookies[set][binding] = cookie;
	binder->secondary_cookies[set][binding] = 0;
	binder->dirty_realloc |= 1u << set;
}

void granite_binder_set_image(granite_descriptor_binder *binder, unsigned set, unsigned binding, VkImageView view,
	VkImageLayout layout, uint64_t cookie)
{
	VkDescriptorImageInfo *b = &binder->bindings[set][binding].image;
	if (cookie == binder->cookies[set][binding] && b->imageLayout == layout)
		return;
	b->imageLayout = layout;
	b->imageView = view;
	binder->cookies[set][binding] = cookie;
	binder->dirty_realloc |= 1u << set;
}

void granite_binder_set_sampler(granite_descriptor_binder *binder, unsigned set, unsigned binding,
	const VkSampler *stock_samplers, unsigned stock)
{
	/* The stock samplers are the only ones: their cookies are their
	 * numbers past zero, which says none is bound. */
	const uint64_t cookie = (uint64_t)stock + 1;
	if (cookie == binder->secondary_cookies[set][binding])
		return;
	binder->bindings[set][binding].image.sampler = stock_samplers[stock];
	binder->dirty_realloc |= 1u << set;
	binder->secondary_cookies[set][binding] = cookie;
}

void granite_binder_set_bindless(granite_descriptor_binder *binder, unsigned set, VkDescriptorSet descriptor_set)
{
	binder->bindless_sets[set] = descriptor_set;
	binder->dirty_realloc |= 1u << set;
}

/* a set means something else in the new layout: another set layout, or
 * the push set where it was not, or was and is no longer */
static int granite_binder_set_changes(const granite_binder_layout *from, const granite_binder_layout *to,
	unsigned set, uint32_t from_push, uint32_t to_push)
{
	return from->allocators[set] != to->allocators[set] || set == to_push || set == from_push;
}

int granite_binder_change_layout(granite_descriptor_binder *binder, const granite_binder_layout *from,
	const granite_binder_layout *to)
{
	uint32_t first = GRANITE_NUM_DESCRIPTOR_SETS;
	uint32_t from_push, to_push;
	int push_constants = 0;
	unsigned set;

	if (!from)
	{
		binder->dirty_realloc = ~0u;
		return 1;
	}
	if (from->hash == to->hash)
		return 0;

	/* the push set staying where it is changes nothing */
	from_push = from->pipeline_layout->push_set_index;
	to_push = to->pipeline_layout->push_set_index;
	if (from_push == to_push)
		from_push = to_push = UINT32_MAX;

	/* other push constants invalidate every set */
	if (from->push_constant_layout_hash != to->push_constant_layout_hash)
	{
		first = 0;
		push_constants = 1;
	}
	else
	{
		for (set = 0; set < GRANITE_NUM_DESCRIPTOR_SETS; set++)
			if (granite_binder_set_changes(from, to, set, from_push, to_push))
			{
				first = set;
				break;
			}
	}

	if (first < GRANITE_NUM_DESCRIPTOR_SETS)
	{
		binder->dirty_rebind |= ~((1u << first) - 1u);
		for (set = first; set < GRANITE_NUM_DESCRIPTOR_SETS; set++)
			if (granite_binder_set_changes(from, to, set, from_push, to_push))
				binder->dirty_realloc |= 1u << set;
	}
	return push_constants;
}

typedef struct granite_binder_run
{
	VkDescriptorSet sets[GRANITE_NUM_DESCRIPTOR_SETS];
	uint32_t first;
	uint32_t count;
} granite_binder_run;

static void granite_binder_bind_run(granite_binder_run *run, const granite_binder_layout *layout,
	const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkPipelineBindPoint bind_point)
{
	if (!run->count)
		return;
	table->vkCmdBindDescriptorSets(cmd, bind_point, layout->pipeline_layout->layout, run->first, run->count,
		run->sets, 0, NULL);
	run->count = 0;
}

/* @set joins the run if it follows it, else the run is bound first */
static void granite_binder_run_join(granite_binder_run *run, uint32_t set, const granite_binder_layout *layout,
	const struct VulkanDeviceTable *table, VkCommandBuffer cmd, VkPipelineBindPoint bind_point)
{
	if (run->count == 0)
		run->first = set;
	else if (run->first + run->count != set)
	{
		granite_binder_bind_run(run, layout, table, cmd, bind_point);
		run->first = set;
	}
}

void granite_binder_flush(granite_descriptor_binder *binder, const granite_binder_layout *layout,
	const struct VulkanDeviceTable *table, VkDevice device, VkCommandBuffer cmd, VkPipelineBindPoint bind_point,
	unsigned thread_index, unsigned frame_index)
{
	const granite_pipeline_layout *pl = layout->pipeline_layout;
	granite_binder_run run;
	uint32_t update_mask;
	uint32_t set;

	run.first = 0;
	run.count = 0;
	binder->dirty_rebind |= binder->dirty_realloc;
	update_mask = layout->descriptor_set_mask & binder->dirty_rebind;

	if (pl->push_set_index != UINT32_MAX && (binder->dirty_rebind & (1u << pl->push_set_index)) != 0)
	{
		table->vkCmdPushDescriptorSetWithTemplate(cmd, pl->update_template[pl->push_set_index], pl->layout,
			pl->push_set_index, binder->bindings[pl->push_set_index]);
		update_mask &= ~(1u << pl->push_set_index);
	}

	for (set = 0; set < GRANITE_NUM_DESCRIPTOR_SETS; set++)
	{
		VkDescriptorSet descriptor_set;
		if (!(update_mask & (1u << set)))
			continue;
		granite_binder_run_join(&run, set, layout, table, cmd, bind_point);
		if (layout->bindless_set_mask & (1u << set))
			descriptor_set = binder->bindless_sets[set];
		else if (binder->dirty_realloc & (1u << set))
		{
			/* written afresh: a new set from the pool */
			descriptor_set = granite_descriptor_allocator_request(layout->allocators[set], thread_index,
				frame_index);
			table->vkUpdateDescriptorSetWithTemplate(device, descriptor_set, pl->update_template[set],
				binder->bindings[set]);
			binder->allocated_sets[set] = descriptor_set;
		}
		else
			descriptor_set = binder->allocated_sets[set];
		run.sets[run.count++] = descriptor_set;
	}
	granite_binder_bind_run(&run, layout, table, cmd, bind_point);

	binder->dirty_realloc = 0;
	binder->dirty_rebind = 0;
}
