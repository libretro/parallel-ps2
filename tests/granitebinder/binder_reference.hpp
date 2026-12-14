/* Generated from git (command_buffer.cpp before descriptor binding moved
 * to C): the command buffer's layout changes, resource binding and
 * descriptor set flushing as they were, in a stand-in command buffer over
 * stand-in buffers, views, layouts and a recording device table.
 * begin_context's part in it (every set written afresh, no cookies) is
 * OldCB::begin_context. Regenerate rather than edit. */
#pragma once
#include <stdint.h>
#include <string.h>
#include "vulkan_headers.hpp"
#include "descriptor_binder.h"

namespace Old
{
#undef VK_ASSERT
#define VK_ASSERT(x) ((void)0)
template <typename T, typename F> static inline void for_each_bit(T value, const F &func)
{
	while (value) { uint32_t bit = (uint32_t)__builtin_ctz((uint32_t)value); func(bit); value &= value - 1; }
}
enum { VULKAN_NUM_DESCRIPTOR_SETS = 4, VULKAN_NUM_BINDINGS = 32, VULKAN_PUSH_CONSTANT_SIZE = 128 };
enum CommandBufferDirtyBits { COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT = 1 << 6 };
enum class StockSampler { A, B, C, D, E, F, Count };
typedef granite_resource_binding ResourceBinding;
struct ResourceBindings
{
	ResourceBinding bindings[VULKAN_NUM_DESCRIPTOR_SETS][VULKAN_NUM_BINDINGS];
	uint64_t cookies[VULKAN_NUM_DESCRIPTOR_SETS][VULKAN_NUM_BINDINGS];
	uint64_t secondary_cookies[VULKAN_NUM_DESCRIPTOR_SETS][VULKAN_NUM_BINDINGS];
	uint8_t push_constant_data[VULKAN_PUSH_CONSTANT_SIZE];
};
struct CreateInfo { VkFlags usage; VkDeviceSize size; };
struct Buffer
{
	VkBuffer buffer; uint64_t cookie; CreateInfo info;
	const CreateInfo &get_create_info() const { return info; }
	uint64_t get_cookie() const { return cookie; }
	VkBuffer get_buffer() const { return buffer; }
};
struct BufferView
{
	VkBufferView view; uint64_t cookie; const Buffer *buffer;
	uint64_t get_cookie() const { return cookie; }
	VkBufferView get_view() const { return view; }
	const Buffer &get_buffer() const { return *buffer; }
};
struct BindlessDescriptorSet { struct { VkDescriptorSet set; } handle; bool valid; };
struct DescriptorSetAllocator
{
	granite_descriptor_allocator *allocator;
	VkDescriptorSet request_descriptor_set(unsigned thread_index, unsigned frame_context) const
	{
		return granite_descriptor_allocator_request(allocator, thread_index, frame_context);
	}
};
struct ResourceLayout { uint64_t push_constant_layout_hash; uint32_t bindless_descriptor_set_mask, descriptor_set_mask; };
struct PipelineLayout
{
	uint64_t hash; ResourceLayout res; DescriptorSetAllocator *allocators[4]; granite_pipeline_layout pl;
	uint64_t get_hash() const { return hash; }
	const ResourceLayout &get_resource_layout() const { return res; }
	uint32_t get_push_set_index() const { return pl.push_set_index; }
	DescriptorSetAllocator *get_allocator(unsigned set) const { return allocators[set]; }
	VkDescriptorUpdateTemplate get_update_template(unsigned set) const { return pl.update_template[set]; }
	VkPipelineLayout get_layout() const { return pl.layout; }
};
struct Device
{
	VkSampler samplers[6]; unsigned frame_context_index; VkDevice dev;
	VkSampler get_stock_sampler(StockSampler s) const { return samplers[unsigned(s)]; }
	VkDevice get_device() const { return dev; }
};
struct RenderPass {};
struct PipelineState { const PipelineLayout *layout; };

struct OldCB
{
	Device *device;
	const VulkanDeviceTable &table;
	VkCommandBuffer cmd;
	const RenderPass *actual_render_pass = nullptr;
	ResourceBindings bindings;
	VkDescriptorSet bindless_sets[VULKAN_NUM_DESCRIPTOR_SETS] = {};
	VkDescriptorSet allocated_sets[VULKAN_NUM_DESCRIPTOR_SETS] = {};
	VkPipelineLayout current_pipeline_layout = VK_NULL_HANDLE;
	unsigned thread_index = 0;
	uint32_t dirty = 0;
	uint32_t dirty_sets_realloc = 0;
	uint32_t dirty_sets_rebind = 0;
	PipelineState pipeline_state = {};

	OldCB(Device *d, const VulkanDeviceTable &t, VkCommandBuffer c) : device(d), table(t), cmd(c)
	{
		memset(&bindings, 0, sizeof(bindings));
	}
	void set_dirty(uint32_t flags) { dirty |= flags; }
	void begin_context()
	{
		dirty_sets_realloc = ~0u;
		pipeline_state.layout = nullptr;
		memset(bindings.cookies, 0, sizeof(bindings.cookies));
		memset(bindings.secondary_cookies, 0, sizeof(bindings.secondary_cookies));
	}
	void set_program_layout(const PipelineLayout *layout);
	void set_uniform_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset, VkDeviceSize range);
	void set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset, VkDeviceSize range);
	void set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer);
	void set_buffer_view_common(unsigned set, unsigned binding, const BufferView &view, VkDescriptorType desc_type);
	void set_buffer_view(unsigned set, unsigned binding, const BufferView &view);
	void set_texture(unsigned set, unsigned binding, VkImageView view, VkImageLayout layout, uint64_t cookie);
	void set_bindless(unsigned set, const BindlessDescriptorSet &handle);
	void set_sampler(unsigned set, unsigned binding, StockSampler stock);
	void flush_descriptor_binds(const VkDescriptorSet *sets, uint32_t &first_set, uint32_t &set_count);
	void rebind_descriptor_set(uint32_t set, VkDescriptorSet *sets, uint32_t &first_set, uint32_t &set_count);
	void push_descriptor_set(uint32_t set);
	void flush_descriptor_set(uint32_t set, VkDescriptorSet *sets, uint32_t &first_set, uint32_t &set_count);
	void flush_descriptor_sets();
};

void OldCB::set_program_layout(const PipelineLayout *layout)
{
	VK_ASSERT(layout);
	if (!pipeline_state.layout)
	{
		dirty_sets_realloc = ~0u;
		set_dirty(COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT);
	}
	else if (layout->get_hash() != pipeline_state.layout->get_hash())
	{
		auto &new_layout = layout->get_resource_layout();
		auto &old_layout = pipeline_state.layout->get_resource_layout();

		uint32_t first_invalidated_set_index = VULKAN_NUM_DESCRIPTOR_SETS;
		uint32_t new_push_set = layout->get_push_set_index();
		uint32_t old_push_set = pipeline_state.layout->get_push_set_index();
		if (new_push_set == old_push_set)
		{
			new_push_set = UINT32_MAX;
			old_push_set = UINT32_MAX;
		}

		// If the push constant layout changes, all descriptor sets
		// are invalidated.
		if (new_layout.push_constant_layout_hash != old_layout.push_constant_layout_hash)
		{
			first_invalidated_set_index = 0;
			set_dirty(COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT);
		}
		else
		{
			// Find the first set whose descriptor set layout differs.
			for (unsigned set = 0; set < VULKAN_NUM_DESCRIPTOR_SETS; set++)
			{
				if (layout->get_allocator(set) != pipeline_state.layout->get_allocator(set) ||
				    set == new_push_set || set == old_push_set)
				{
					first_invalidated_set_index = set;
					break;
				}
			}
		}

		if (first_invalidated_set_index < VULKAN_NUM_DESCRIPTOR_SETS)
		{
			dirty_sets_rebind |= ~((1u << first_invalidated_set_index) - 1u);

			for (unsigned set = first_invalidated_set_index; set < VULKAN_NUM_DESCRIPTOR_SETS; set++)
			{
				if (layout->get_allocator(set) != pipeline_state.layout->get_allocator(set) ||
					set == new_push_set || set == old_push_set)
				{
					dirty_sets_realloc |= 1u << set;
				}
			}
		}
	}

	pipeline_state.layout = layout;
	current_pipeline_layout = pipeline_state.layout->get_layout();
}

void OldCB::set_uniform_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset,
                                       VkDeviceSize range)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	VK_ASSERT(buffer.get_create_info().usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	auto &b = bindings.bindings[set][binding];

	if (buffer.get_cookie() != bindings.cookies[set][binding] ||
	         b.buffer.range != range || b.buffer.offset != offset)
	{
		b.buffer = { buffer.get_buffer(), offset, range };
	}

	bindings.cookies[set][binding] = buffer.get_cookie();
	bindings.secondary_cookies[set][binding] = 0;
	dirty_sets_realloc |= 1u << set;
}

void OldCB::set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer, VkDeviceSize offset,
                                       VkDeviceSize range)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	VK_ASSERT(buffer.get_create_info().usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	auto &b = bindings.bindings[set][binding];

	if (buffer.get_cookie() != bindings.cookies[set][binding] ||
	         b.buffer.offset != offset || b.buffer.range != range)
	{
		b.buffer = { buffer.get_buffer(), offset, range };
	}

	bindings.cookies[set][binding] = buffer.get_cookie();
	bindings.secondary_cookies[set][binding] = 0;
	dirty_sets_realloc |= 1u << set;
}

void OldCB::set_storage_buffer(unsigned set, unsigned binding, const Buffer &buffer)
{
	set_storage_buffer(set, binding, buffer, 0, buffer.get_create_info().size);
}

void OldCB::set_buffer_view_common(unsigned set, unsigned binding, const BufferView &view,
                                           VkDescriptorType desc_type)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);

	auto cookie = view.get_cookie() + (desc_type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
	if (cookie == bindings.cookies[set][binding])
		return;
	auto &b = bindings.bindings[set][binding];

	b.buffer_view.handle = view.get_view();

	bindings.cookies[set][binding] = cookie;
	bindings.secondary_cookies[set][binding] = 0;
	dirty_sets_realloc |= 1u << set;
}

void OldCB::set_buffer_view(unsigned set, unsigned binding, const BufferView &view)
{
	VK_ASSERT(view.get_buffer().get_create_info().usage & VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
	set_buffer_view_common(set, binding, view, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
}

void OldCB::set_texture(unsigned set, unsigned binding,
                                VkImageView view, VkImageLayout layout, uint64_t cookie)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);

	if (cookie == bindings.cookies[set][binding] && bindings.bindings[set][binding].image.imageLayout == layout)
		return;

	auto &b = bindings.bindings[set][binding];
	b.image.imageLayout = layout;
	b.image.imageView = view;
	bindings.cookies[set][binding] = cookie;
	dirty_sets_realloc |= 1u << set;
}

void OldCB::set_bindless(unsigned set, const BindlessDescriptorSet &handle)
{
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(handle.valid);
	bindless_sets[set] = handle.handle.set;
	dirty_sets_realloc |= 1u << set;
}


void OldCB::set_sampler(unsigned set, unsigned binding, StockSampler stock)
{
	/* The stock samplers are the only ones: their cookies are their
	 * numbers past zero, which says none is bound. */
	uint64_t cookie = uint64_t(stock) + 1;
	VK_ASSERT(set < VULKAN_NUM_DESCRIPTOR_SETS);
	VK_ASSERT(binding < VULKAN_NUM_BINDINGS);
	if (cookie == bindings.secondary_cookies[set][binding])
		return;

	auto &b = bindings.bindings[set][binding];
	b.image.sampler = device->get_stock_sampler(stock);
	dirty_sets_realloc |= 1u << set;
	bindings.secondary_cookies[set][binding] = cookie;
}

void OldCB::flush_descriptor_binds(const VkDescriptorSet *sets,
                                           uint32_t &first_set, uint32_t &set_count)
{
	if (!set_count)
		return;

	table.vkCmdBindDescriptorSets(
			cmd, actual_render_pass ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
			current_pipeline_layout, first_set, set_count, sets, 0, nullptr);

	set_count = 0;
}

void OldCB::rebind_descriptor_set(uint32_t set, VkDescriptorSet *sets, uint32_t &first_set, uint32_t &set_count)
{
	if (set_count == 0)
	{
		first_set = set;
	}
	else if (first_set + set_count != set)
	{
		flush_descriptor_binds(sets, first_set, set_count);
		first_set = set;
	}

	auto &layout = pipeline_state.layout->get_resource_layout();
	if (layout.bindless_descriptor_set_mask & (1u << set))
	{
		VK_ASSERT(bindless_sets[set]);
		sets[set_count++] = bindless_sets[set];
	}
	else
		sets[set_count++] = allocated_sets[set];
}

void OldCB::push_descriptor_set(uint32_t set)
{

	VkDescriptorUpdateTemplate update_template = pipeline_state.layout->get_update_template(set);
	VK_ASSERT(update_template);
	table.vkCmdPushDescriptorSetWithTemplate(
		cmd, update_template,
		pipeline_state.layout->get_layout(), set, bindings.bindings[set]);
}

void OldCB::flush_descriptor_set(uint32_t set, VkDescriptorSet *sets,
                                         uint32_t &first_set, uint32_t &set_count)
{
	if (set_count == 0)
	{
		first_set = set;
	}
	else if (first_set + set_count != set)
	{
		flush_descriptor_binds(sets, first_set, set_count);
		first_set = set;
	}

	auto &layout = pipeline_state.layout->get_resource_layout();
	if (layout.bindless_descriptor_set_mask & (1u << set))
	{
		VK_ASSERT(bindless_sets[set]);
		sets[set_count++] = bindless_sets[set];
		return;
	}


	auto vk_set = pipeline_state.layout->get_allocator(set)->request_descriptor_set(thread_index, device->frame_context_index);

	VkDescriptorUpdateTemplate update_template = pipeline_state.layout->get_update_template(set);
	VK_ASSERT(update_template);
	table.vkUpdateDescriptorSetWithTemplate(device->get_device(), vk_set, update_template, bindings.bindings[set]);
	sets[set_count++] = vk_set;
	allocated_sets[set] = vk_set;
}

void OldCB::flush_descriptor_sets()
{
	auto &layout = pipeline_state.layout->get_resource_layout();

	uint32_t first_set = 0;
	uint32_t set_count = 0;

	dirty_sets_rebind |= dirty_sets_realloc;
	uint32_t set_update_mask = layout.descriptor_set_mask & dirty_sets_rebind;

	VkDescriptorSet sets[VULKAN_NUM_DESCRIPTOR_SETS];

	uint32_t push_set_index = pipeline_state.layout->get_push_set_index();
	if (push_set_index != UINT32_MAX && (dirty_sets_rebind & (1u << push_set_index)) != 0)
	{
		push_descriptor_set(push_set_index);
		set_update_mask &= ~(1u << push_set_index);
	}

	for_each_bit(set_update_mask, [&](uint32_t set)
	{
		if ((dirty_sets_realloc & (1u << set)) != 0)
			flush_descriptor_set(set, sets, first_set, set_count);
		else
			rebind_descriptor_set(set, sets, first_set, set_count);
	});

	flush_descriptor_binds(sets, first_set, set_count);

	dirty_sets_realloc = 0;
	dirty_sets_rebind = 0;
}

#undef VK_ASSERT
}
