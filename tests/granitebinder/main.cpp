/* The descriptor binder in C (Granite/vulkan/descriptor_binder.c) against
 * the command buffer's binding code it replaced (binder_reference.hpp, cut
 * from git). Both sides run the same random recordings -- layout changes
 * among layouts that share some sets' allocators and not others, with the
 * push set moving, push constant layouts changing and bindless sets;
 * buffers, texel buffer views, images and stock samplers bound and bound
 * again; bindless sets; flushes for graphics and compute; new recordings
 * -- and after every step must hold the same bindings, cookies, sets and
 * dirty masks and have made the same Vulkan calls with the same
 * arguments, in the same order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "descriptor_binder.h"
#include "binder_reference.hpp"

static uint64_t s_rng = 0xD1B54A32D192ED03ull;
static uint64_t rnd64(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return s_rng;
}
static uint32_t rnd_n(uint32_t n) { return n ? (uint32_t)(rnd64() >> 16) % n : 0; }

/* each side's calls, and its own set allocation counters */
static int s_side;
static std::vector<uint64_t> s_log[2];
static uint32_t s_requests[2][8];
enum { NUM_ALLOCATORS = 8 };
static granite_descriptor_allocator s_allocators[NUM_ALLOCATORS];

static void log_word(uint64_t v) { s_log[s_side].push_back(v); }
static void log_set_data(const void *data)
{
	/* what the template reads: the set's bindings, by value */
	const uint8_t *p = (const uint8_t *)data;
	for (size_t i = 0; i < sizeof(granite_resource_binding) * GRANITE_NUM_BINDINGS; i++)
		log_word(p[i]);
}

extern "C" VkDescriptorSet granite_descriptor_allocator_request(granite_descriptor_allocator *allocator,
                                                                uint32_t thread_index, uint32_t frame_index)
{
	const unsigned a = (unsigned)(allocator - s_allocators);
	log_word(0xA110C);
	log_word(a);
	log_word(thread_index);
	log_word(frame_index);
	return (VkDescriptorSet)(uintptr_t)(((uint64_t)(a + 1) << 32) | ++s_requests[s_side][a]);
}

static VKAPI_ATTR void VKAPI_CALL fake_bind(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout,
                                            uint32_t first, uint32_t count, const VkDescriptorSet *sets,
                                            uint32_t dynamic_count, const uint32_t *dynamic_offsets)
{
	log_word(0xB1D);
	log_word((uintptr_t)cmd); log_word(point); log_word((uintptr_t)layout); log_word(first); log_word(count);
	for (uint32_t i = 0; i < count; i++)
		log_word((uintptr_t)sets[i]);
	log_word(dynamic_count); log_word(dynamic_offsets != NULL);
}

static VKAPI_ATTR void VKAPI_CALL fake_update(VkDevice device, VkDescriptorSet set, VkDescriptorUpdateTemplate tmpl,
                                              const void *data)
{
	log_word(0x0BDA7E);
	log_word((uintptr_t)device); log_word((uintptr_t)set); log_word((uintptr_t)tmpl);
	log_set_data(data);
}

static VKAPI_ATTR void VKAPI_CALL fake_push(VkCommandBuffer cmd, VkDescriptorUpdateTemplate tmpl,
                                            VkPipelineLayout layout, uint32_t set, const void *data)
{
	log_word(0x9054);
	log_word((uintptr_t)cmd); log_word((uintptr_t)tmpl); log_word((uintptr_t)layout); log_word(set);
	log_set_data(data);
}

enum { NUM_LAYOUTS = 7, NUM_BUFFERS = 5 };

int main(int argc, char **argv)
{
	const unsigned runs = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 300;
	unsigned run, fails = 0, steps = 0, flushes = 0, calls = 0;

	static VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkCmdBindDescriptorSets = fake_bind;
	table.vkUpdateDescriptorSetWithTemplate = fake_update;
	table.vkCmdPushDescriptorSetWithTemplate = fake_push;

	for (run = 0; run < runs && fails < 10; run++)
	{
		/* layouts: a few allocators shared between them, push sets moving */
		static Old::DescriptorSetAllocator old_allocs[NUM_ALLOCATORS];
		static Old::PipelineLayout old_layouts[NUM_LAYOUTS];
		static granite_binder_layout new_layouts[NUM_LAYOUTS];
		const uint32_t allocs_used = 1 + rnd_n(NUM_ALLOCATORS);
		for (unsigned a = 0; a < NUM_ALLOCATORS; a++)
			old_allocs[a].allocator = &s_allocators[a];
		for (unsigned l = 0; l < NUM_LAYOUTS; l++)
		{
			Old::PipelineLayout &o = old_layouts[l];
			o.hash = rnd_n(3) ? 0x1000 + l : 0x1000 + rnd_n(NUM_LAYOUTS); /* now and then the same layout again */
			o.res.push_constant_layout_hash = rnd_n(3);
			o.res.descriptor_set_mask = (uint32_t)rnd64() & 0xf;
			o.res.bindless_descriptor_set_mask = rnd_n(3) ? 0 : (uint32_t)rnd64() & o.res.descriptor_set_mask;
			o.pl.layout = (VkPipelineLayout)(uintptr_t)(0x100 + rnd_n(4));
			o.pl.push_set_index = rnd_n(3) ? UINT32_MAX : rnd_n(4);
			for (unsigned s = 0; s < 4; s++)
			{
				o.pl.update_template[s] = (VkDescriptorUpdateTemplate)(uintptr_t)(0x200 + l * 4 + s);
				o.allocators[s] = &old_allocs[rnd_n(allocs_used)];
			}
			granite_binder_layout &n = new_layouts[l];
			n.hash = o.hash;
			n.push_constant_layout_hash = o.res.push_constant_layout_hash;
			n.pipeline_layout = &o.pl;
			for (unsigned s = 0; s < 4; s++)
				n.allocators[s] = o.allocators[s]->allocator;
			n.descriptor_set_mask = o.res.descriptor_set_mask;
			n.bindless_set_mask = o.res.bindless_descriptor_set_mask;
		}
		/* same hash, same layout: a layout seen again is the one it was */
		for (unsigned l = 0; l < NUM_LAYOUTS; l++)
			for (unsigned m = 0; m < l; m++)
				if (old_layouts[l].hash == old_layouts[m].hash)
				{
					old_layouts[l] = old_layouts[m];
					new_layouts[l] = new_layouts[m];
					new_layouts[l].pipeline_layout = &old_layouts[l].pl;
				}

		Old::Buffer buffers[NUM_BUFFERS];
		Old::BufferView views[NUM_BUFFERS];
		for (unsigned b = 0; b < NUM_BUFFERS; b++)
		{
			buffers[b].buffer = (VkBuffer)(uintptr_t)(0x300 + b);
			buffers[b].cookie = 16 * (1 + b);
			buffers[b].info.size = 256u << b;
			buffers[b].info.usage = ~0u;
			views[b].view = (VkBufferView)(uintptr_t)(0x400 + b);
			views[b].cookie = 16 * (1 + rnd_n(NUM_BUFFERS));
			views[b].buffer = &buffers[b];
		}

		Old::Device dev;
		for (unsigned s = 0; s < 6; s++)
			dev.samplers[s] = (VkSampler)(uintptr_t)(0x500 + s);
		dev.frame_context_index = rnd_n(3);
		dev.dev = (VkDevice)(uintptr_t)0x600;
		const VkCommandBuffer cmd = (VkCommandBuffer)(uintptr_t)0x700;
		Old::OldCB *oc = new Old::OldCB(&dev, table, cmd);
		oc->thread_index = rnd_n(4);
		granite_descriptor_binder *nb = new granite_descriptor_binder;
		granite_binder_init(nb);
		const granite_binder_layout *new_current = NULL;
		static const Old::RenderPass pass;
		memset(s_requests, 0, sizeof(s_requests));

		/* a recording starts with a layout bound */
		const unsigned nsteps = 50 + rnd_n(400);
		for (unsigned step = 0; step < nsteps; step++)
		{
			const unsigned set = rnd_n(4);
			const unsigned binding = rnd_n(rnd_n(4) ? 3 : GRANITE_NUM_BINDINGS);
			s_log[0].clear();
			s_log[1].clear();
			int new_push_dirty = 0;
			unsigned op = rnd_n(12);
			if (!new_current && op >= 9)
				op = 0;
			switch (op)
			{
			case 0:
			case 1:
			{
				const unsigned l = rnd_n(NUM_LAYOUTS);
				s_side = 0;
				oc->dirty = 0;
				oc->set_program_layout(&old_layouts[l]);
				s_side = 1;
				new_push_dirty = granite_binder_change_layout(nb, new_current, &new_layouts[l]);
				new_current = &new_layouts[l];
				break;
			}
			case 2:
			{
				const unsigned b = rnd_n(NUM_BUFFERS);
				const VkDeviceSize offset = 64 * rnd_n(3), range = rnd_n(3) ? 64 : buffers[b].info.size;
				s_side = 0;
				if (rnd_n(2))
					oc->set_uniform_buffer(set, binding, buffers[b], offset, range);
				else if (rnd_n(2))
					oc->set_storage_buffer(set, binding, buffers[b], offset, range);
				else
				{
					oc->set_storage_buffer(set, binding, buffers[b]);
					s_side = 1;
					granite_binder_set_buffer(nb, set, binding, buffers[b].get_buffer(), buffers[b].get_cookie(), 0,
					                          buffers[b].info.size);
					break;
				}
				s_side = 1;
				granite_binder_set_buffer(nb, set, binding, buffers[b].get_buffer(), buffers[b].get_cookie(), offset,
				                          range);
				break;
			}
			case 3:
			{
				const unsigned b = rnd_n(NUM_BUFFERS);
				s_side = 0;
				oc->set_buffer_view(set, binding, views[b]);
				s_side = 1;
				granite_binder_set_buffer_view(nb, set, binding, views[b].get_view(), views[b].get_cookie() + 1);
				break;
			}
			case 4:
			case 5:
			{
				/* an image's cookie: a view, or one of its levels */
				const uint64_t cookie = 16 * (1 + rnd_n(NUM_BUFFERS)) | (rnd_n(2) ? (16u << 4) | rnd_n(4) : 0);
				const VkImageView view = (VkImageView)(uintptr_t)(0x800 + (cookie & 0xff));
				const VkImageLayout layout = rnd_n(2) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
				s_side = 0;
				oc->set_texture(set, binding, view, layout, cookie);
				s_side = 1;
				granite_binder_set_image(nb, set, binding, view, layout, cookie);
				break;
			}
			case 6:
			{
				const unsigned stock = rnd_n(6);
				s_side = 0;
				oc->set_sampler(set, binding, (Old::StockSampler)stock);
				s_side = 1;
				granite_binder_set_sampler(nb, set, binding, dev.samplers, stock);
				break;
			}
			case 7:
			{
				Old::BindlessDescriptorSet h;
				h.handle.set = (VkDescriptorSet)(uintptr_t)(0x900 + rnd_n(4));
				h.valid = true;
				s_side = 0;
				oc->set_bindless(set, h);
				s_side = 1;
				granite_binder_set_bindless(nb, set, h.handle.set);
				break;
			}
			case 8:
			{
				/* a new recording */
				s_side = 0;
				oc->begin_context();
				s_side = 1;
				granite_binder_begin(nb);
				new_current = NULL;
				break;
			}
			default:
			{
				const bool graphics = rnd_n(2) != 0;
				oc->actual_render_pass = graphics ? &pass : nullptr;
				s_side = 0;
				oc->flush_descriptor_sets();
				s_side = 1;
				granite_binder_flush(nb, new_current, &table, dev.dev, cmd,
				                     graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
				                     oc->thread_index, dev.frame_context_index);
				flushes++;
				break;
			}
			}
			steps++;
			calls += (unsigned)s_log[0].size();

			const bool old_push_dirty = (op <= 1) && (oc->dirty & Old::COMMAND_BUFFER_DIRTY_PUSH_CONSTANTS_BIT);
			const char *what = NULL;
			if (s_log[0] != s_log[1])
				what = "calls";
			else if (memcmp(oc->bindings.bindings, nb->bindings, sizeof(nb->bindings)))
				what = "bindings";
			else if (memcmp(oc->bindings.cookies, nb->cookies, sizeof(nb->cookies)) ||
			         memcmp(oc->bindings.secondary_cookies, nb->secondary_cookies, sizeof(nb->secondary_cookies)))
				what = "cookies";
			else if (memcmp(oc->allocated_sets, nb->allocated_sets, sizeof(nb->allocated_sets)) ||
			         memcmp(oc->bindless_sets, nb->bindless_sets, sizeof(nb->bindless_sets)))
				what = "sets";
			else if (oc->dirty_sets_realloc != nb->dirty_realloc || oc->dirty_sets_rebind != nb->dirty_rebind)
				what = "dirty sets";
			else if (op <= 1 && old_push_dirty != (new_push_dirty != 0))
				what = "push constants";
			if (what && fails++ < 10)
				printf("FAIL run %u step %u (op %u): %s differ (%zu/%zu words of calls)\n", run, step, op, what,
				       s_log[0].size(), s_log[1].size());
			if (what)
				break;
		}
		delete oc;
		delete nb;
	}

	printf("%s: granite descriptor binder, %u recordings, %u steps, %u flushes, %u words of calls, %u differ\n",
	       fails ? "FAIL" : "PASS", run, steps, flushes, calls, fails);
	return fails != 0;
}
