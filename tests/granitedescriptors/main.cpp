/* Granite's descriptor sets in C (Granite/vulkan/descriptor_set.c)
 * against the C++ they replaced (descriptor_ref/, cut from git, over a
 * stand-in device), through a fake Vulkan device that writes down every
 * call: set layouts (every binding: number, type, count, stages; flags
 * and the bindless binding-flags chain), descriptor pools (flags, max
 * sets, every pool size), set allocations (pool, count, every layout,
 * the variable-count chain), resets, destroys, and descriptor writes
 * (set, first element, type, every image).
 *
 * Set layouts: every binding type, at random bindings with random array
 * sizes and stages, a binding with two types now and then (aliasing,
 * which Granite asserts against but still makes), the driver refusing
 * pools, sets or layouts now and then, bindless layouts of
 * one unsized binding and of two (refused), with and without descriptor
 * indexing, push descriptors and pool overallocation; 1 to 4 threads and
 * 1 to 3 frames, changed between frames. Sets requested on every thread
 * and frame, past many pools' worth; frames begun; clears. Bindless
 * pools: ranges allocated to past the pool's size, textures pushed,
 * updates, resets. Every set handed out, every range's set and base,
 * and every driver call, in order, must be the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "device.hpp"        /* (descriptor_ref/: the stand-in, the reference) */
#include "descriptor_set.h"
#include "resource_layout.h"  /* (the C) */

namespace Vulkan
{
std::vector<uint64_t> *descriptor_test_log;
}

/* (Granite's log: nothing to show here) */
extern "C" void pgs_log(int, const char *, ...)
{
}

static uint64_t s_rng = 0xA54FF53A5F1D36F1ull;
static uint32_t rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

/* --- the fake device ---------------------------------------------------- */

static int s_side;
static std::vector<uint64_t> s_log[2];
static uint64_t s_next[2];
/* refusals, now and then: every one_in'th pool a side asks for, counted
 * per side so that both are refused at the same call */
static uint32_t s_fail_pool_one_in, s_fail_set_one_in, s_fail_layout_one_in;
static uint32_t s_pool_calls[2], s_set_calls[2], s_layout_calls[2];

static void put(uint64_t v) { s_log[s_side].push_back(v); }
static uint64_t handle(void) { return ++s_next[s_side] | ((uint64_t)s_side << 60); }
/* (both sides' handles compare by their count, not their side bit) */
static uint64_t plain(uint64_t h) { return h & ~(1ull << 60); }

static VkResult VKAPI_CALL fake_create_layout(VkDevice, const VkDescriptorSetLayoutCreateInfo *info,
                                              const VkAllocationCallbacks *, VkDescriptorSetLayout *layout)
{
	put(1); put(info->flags); put(info->bindingCount);
	for (uint32_t i = 0; i < info->bindingCount; i++)
	{
		const VkDescriptorSetLayoutBinding *b = &info->pBindings[i];
		put(b->binding); put(b->descriptorType); put(b->descriptorCount); put(b->stageFlags);
		put(b->pImmutableSamplers != NULL);
	}
	for (const VkBaseInStructure *n = (const VkBaseInStructure *)info->pNext; n; n = n->pNext)
	{
		put(n->sType);
		if (n->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO)
		{
			const VkDescriptorSetLayoutBindingFlagsCreateInfo *f = (const VkDescriptorSetLayoutBindingFlagsCreateInfo *)n;
			put(f->bindingCount);
			for (uint32_t i = 0; i < f->bindingCount; i++)
				put(f->pBindingFlags[i]);
		}
	}
	if (s_fail_layout_one_in && ++s_layout_calls[s_side] % s_fail_layout_one_in == 0)
	{
		put(0xfa12);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*layout = (VkDescriptorSetLayout)(uintptr_t)handle();
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_destroy_layout(VkDevice, VkDescriptorSetLayout layout, const VkAllocationCallbacks *)
{
	put(2); put(plain((uint64_t)(uintptr_t)layout));
}

static VkResult VKAPI_CALL fake_create_pool(VkDevice, const VkDescriptorPoolCreateInfo *info,
                                            const VkAllocationCallbacks *, VkDescriptorPool *pool)
{
	put(3); put(info->flags); put(info->maxSets); put(info->poolSizeCount);
	for (uint32_t i = 0; i < info->poolSizeCount; i++)
	{
		put(info->pPoolSizes[i].type);
		put(info->pPoolSizes[i].descriptorCount);
	}
	put((uint64_t)(uintptr_t)info->pNext);
	if (s_fail_pool_one_in && ++s_pool_calls[s_side] % s_fail_pool_one_in == 0)
	{
		put(0xfa11);
		return VK_ERROR_OUT_OF_POOL_MEMORY;
	}
	*pool = (VkDescriptorPool)(uintptr_t)handle();
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_destroy_pool(VkDevice, VkDescriptorPool pool, const VkAllocationCallbacks *)
{
	put(4); put(plain((uint64_t)(uintptr_t)pool));
}

static VkResult VKAPI_CALL fake_reset_pool(VkDevice, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
	put(5); put(plain((uint64_t)(uintptr_t)pool)); put(flags);
	return VK_SUCCESS;
}

static VkResult VKAPI_CALL fake_allocate_sets(VkDevice, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *sets)
{
	put(6); put(plain((uint64_t)(uintptr_t)info->descriptorPool)); put(info->descriptorSetCount);
	for (uint32_t i = 0; i < info->descriptorSetCount; i++)
		put(plain((uint64_t)(uintptr_t)info->pSetLayouts[i]));
	for (const VkBaseInStructure *n = (const VkBaseInStructure *)info->pNext; n; n = n->pNext)
	{
		put(n->sType);
		if (n->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO)
		{
			const VkDescriptorSetVariableDescriptorCountAllocateInfo *c =
				(const VkDescriptorSetVariableDescriptorCountAllocateInfo *)n;
			put(c->descriptorSetCount);
			for (uint32_t i = 0; i < c->descriptorSetCount; i++)
				put(c->pDescriptorCounts[i]);
		}
	}
	if (s_fail_set_one_in && ++s_set_calls[s_side] % s_fail_set_one_in == 0)
	{
		/* (as the spec has it: every set asked for VK_NULL_HANDLE) */
		put(0xfa13);
		for (uint32_t i = 0; i < info->descriptorSetCount; i++)
			sets[i] = VK_NULL_HANDLE;
		return VK_ERROR_OUT_OF_POOL_MEMORY;
	}
	for (uint32_t i = 0; i < info->descriptorSetCount; i++)
		sets[i] = (VkDescriptorSet)(uintptr_t)handle();
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_update_sets(VkDevice, uint32_t count, const VkWriteDescriptorSet *writes, uint32_t copies,
                                        const VkCopyDescriptorSet *)
{
	put(7); put(count); put(copies);
	for (uint32_t w = 0; w < count; w++)
	{
		const VkWriteDescriptorSet *d = &writes[w];
		put(plain((uint64_t)(uintptr_t)d->dstSet)); put(d->dstBinding); put(d->dstArrayElement);
		put(d->descriptorCount); put(d->descriptorType); put((uint64_t)(uintptr_t)d->pNext);
		put(d->pBufferInfo != NULL); put(d->pTexelBufferView != NULL);
		for (uint32_t i = 0; i < d->descriptorCount; i++)
		{
			put((uint64_t)(uintptr_t)d->pImageInfo[i].sampler);
			put((uint64_t)(uintptr_t)d->pImageInfo[i].imageView);
			put(d->pImageInfo[i].imageLayout);
		}
	}
}

/* --- the run ----------------------------------------------------------- */

static unsigned s_fails, s_checks;
#define CHECK(cond, ...)                               \
	do                                                 \
	{                                                  \
		s_checks++;                                    \
		if (!(cond) && s_fails++ < 10)                 \
		{                                              \
			printf("FAIL case %u: ", c);              \
			printf(__VA_ARGS__);                       \
			printf("\n");                              \
		}                                              \
	} while (0)

static void logs_clear(void)
{
	s_log[0].clear();
	s_log[1].clear();
}

int main(int argc, char **argv)
{
	const unsigned cases = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 3000;
	VulkanDeviceTable table;
	unsigned c, sets_handed = 0, ranges = 0, bindless_cases = 0;

	/* (a failure's lines out before anything can take the process down) */
	setvbuf(stdout, NULL, _IONBF, 0);
	memset(&table, 0, sizeof(table));
	table.vkCreateDescriptorSetLayout = fake_create_layout;
	table.vkDestroyDescriptorSetLayout = fake_destroy_layout;
	table.vkCreateDescriptorPool = fake_create_pool;
	table.vkDestroyDescriptorPool = fake_destroy_pool;
	table.vkResetDescriptorPool = fake_reset_pool;
	table.vkAllocateDescriptorSets = fake_allocate_sets;
	table.vkUpdateDescriptorSets = fake_update_sets;

	for (c = 0; c < cases; c++)
	{
		Vulkan::Device device;
		Vulkan::DescriptorSetLayout layout;
		granite_set_layout bindings;
		uint32_t stages[32];
		const bool bindless = rnd_n(4) == 0;
		granite_descriptor_allocator c_alloc;

		Vulkan::descriptor_test_log = &s_log[0];
		s_next[0] = s_next[1] = 0;
		s_pool_calls[0] = s_pool_calls[1] = 0;
		s_set_calls[0] = s_set_calls[1] = 0;
		s_layout_calls[0] = s_layout_calls[1] = 0;
		logs_clear();
		/* (refusals in some cases: pools, sets, layouts -- the bindless
		 * pool, the first a case asks for, among them) */
		s_fail_pool_one_in = rnd_n(4) == 0 ? 1 + rnd_n(6) : 0;
		s_fail_set_one_in = rnd_n(4) == 0 ? 1 + rnd_n(5) : 0;
		s_fail_layout_one_in = rnd_n(6) == 0 ? 1 + rnd_n(2) : 0;

		device.table = &table;
		device.device = (VkDevice)(uintptr_t)0xd00d;
		device.num_thread_indices = 1 + rnd_n(4);
		device.per_frame.resize(1 + rnd_n(3));
		device.features.vk12_features.descriptorIndexing = rnd_n(8) != 0;
		device.features.vk14_features.pushDescriptor = rnd_n(2);
		device.features.descriptor_pool_overallocation_features.descriptorPoolOverallocation = rnd_n(2);

		/* the bindings */
		memset(stages, 0, sizeof(stages));
		uint32_t *masks[9] = { &layout.sampled_image_mask, &layout.sampled_texel_buffer_mask,
		                       &layout.storage_texel_buffer_mask, &layout.storage_image_mask,
		                       &layout.uniform_buffer_mask, &layout.storage_buffer_mask,
		                       &layout.input_attachment_mask, &layout.separate_image_mask, &layout.sampler_mask };
		if (bindless)
		{
			layout.meta[0].array_size = Vulkan::DescriptorSetLayout::UNSIZED_ARRAY;
			stages[0] = 1 + rnd_n(0x3f);
			*masks[rnd_n(9)] |= 1;
			if (rnd_n(6) == 0)
			{
				/* (a second binding: refused) */
				stages[1] = 1;
				layout.meta[1].array_size = 1;
				*masks[rnd_n(9)] |= 2;
			}
			bindless_cases++;
		}
		else
		{
			const unsigned n = rnd_n(10);
			for (unsigned k = 0; k < n; k++)
			{
				const uint32_t b = rnd_n(32);
				stages[b] = rnd_n(8) ? 1 + rnd_n(0x3f) : 0;
				layout.meta[b].array_size = 1 + rnd_n(rnd_n(4) ? 2 : 64);
				*masks[rnd_n(9)] |= 1u << b;
				if (rnd_n(16) == 0)
					*masks[rnd_n(9)] |= 1u << b; /* (aliasing, now and then) */
			}
		}
		memset(&bindings, 0, sizeof(bindings));
		bindings.sampled_image_mask = layout.sampled_image_mask;
		bindings.storage_image_mask = layout.storage_image_mask;
		bindings.uniform_buffer_mask = layout.uniform_buffer_mask;
		bindings.storage_buffer_mask = layout.storage_buffer_mask;
		bindings.sampled_texel_buffer_mask = layout.sampled_texel_buffer_mask;
		bindings.storage_texel_buffer_mask = layout.storage_texel_buffer_mask;
		bindings.input_attachment_mask = layout.input_attachment_mask;
		bindings.sampler_mask = layout.sampler_mask;
		bindings.separate_image_mask = layout.separate_image_mask;
		/* (the set layout as the bank holds it: the array size in the
		 * metadata's low 7 bits) */
		for (unsigned i = 0; i < 32; i++)
			bindings.meta[i] = layout.meta[i].array_size == Vulkan::DescriptorSetLayout::UNSIZED_ARRAY ?
			                   GRANITE_UNSIZED_ARRAY : uint8_t(layout.meta[i].array_size);

		s_side = 0;
		Vulkan::DescriptorSetAllocator *old_alloc = new Vulkan::DescriptorSetAllocator(0, &device, layout, stages);
		s_side = 1;
		granite_descriptor_allocator_init(&c_alloc, device.device, &table, &bindings, stages, device.num_thread_indices,
		                                  (uint32_t)device.per_frame.size(),
		                                  device.features.vk12_features.descriptorIndexing,
		                                  device.features.vk14_features.pushDescriptor,
		                                  device.features.descriptor_pool_overallocation_features.descriptorPoolOverallocation);
		CHECK(s_log[0] == s_log[1], "init: the driver's calls differ (%zu against %zu)", s_log[0].size(), s_log[1].size());
		if (getenv("DESC_DUMP") && s_log[0] != s_log[1])
		{
			size_t k = 0;
			while (k < s_log[0].size() && k < s_log[1].size() && s_log[0][k] == s_log[1][k])
				k++;
			printf("  first difference at %zu:", k);
			for (size_t j = k > 6 ? k - 6 : 0; j < k + 6; j++)
				printf(" [%llx/%llx]", j < s_log[0].size() ? (unsigned long long)s_log[0][j] : 0ull,
				       j < s_log[1].size() ? (unsigned long long)s_log[1][j] : 0ull);
			printf("\n  threads %u frames %zu bindless %d\n", device.num_thread_indices, device.per_frame.size(), (int)bindless);
			exit(1);
		}
		CHECK(plain((uint64_t)(uintptr_t)old_alloc->get_layout_for_pool()) == plain((uint64_t)(uintptr_t)c_alloc.set_layout_pool) &&
		          plain((uint64_t)(uintptr_t)old_alloc->get_layout_for_push()) == plain((uint64_t)(uintptr_t)c_alloc.set_layout_push),
		      "layouts differ");
		logs_clear();

		if (!c_alloc.bindless && c_alloc.set_layout_pool != VK_NULL_HANDLE)
		{
			/* sets, over frames */
			const unsigned steps = 1 + rnd_n(200);
			for (unsigned s = 0; s < steps; s++)
			{
				const uint32_t kind = rnd_n(10);
				if (kind < 2)
				{
					if (rnd_n(6) == 0)
						device.per_frame.resize(1 + rnd_n(3));
					if (rnd_n(10) == 0)
						device.num_thread_indices = 1 + rnd_n(4);
					device.frame_context_index = rnd_n((uint32_t)device.per_frame.size());
					s_side = 0;
					old_alloc->begin_frame();
					s_side = 1;
					granite_descriptor_allocator_begin_frame(&c_alloc, device.num_thread_indices,
					                                         (uint32_t)device.per_frame.size(), device.frame_context_index);
				}
				else if (kind < 9)
				{
					const uint32_t thread = rnd_n(device.num_thread_indices);
					const uint32_t burst = 1 + rnd_n(rnd_n(4) ? 8 : 150);
					for (uint32_t q = 0; q < burst; q++)
					{
						VkDescriptorSet a, b;
						s_side = 0;
						a = old_alloc->request_descriptor_set(thread, device.frame_context_index);
						s_side = 1;
						b = granite_descriptor_allocator_request(&c_alloc, thread, device.frame_context_index);
						CHECK(plain((uint64_t)(uintptr_t)a) == plain((uint64_t)(uintptr_t)b), "set differs");
						sets_handed++;
					}
				}
				else
				{
					s_side = 0;
					old_alloc->clear();
					s_side = 1;
					granite_descriptor_allocator_clear(&c_alloc);
				}
				CHECK(s_log[0] == s_log[1], "kind %u: the driver's calls differ", kind);
				logs_clear();
			}
		}
		else if (c_alloc.bindless && device.features.vk12_features.descriptorIndexing)
		{
			/* (the device asks for a bindless pool only with descriptor
			 * indexing: without it the old layout had no pool sizes, and
			 * asking read past the end of an empty list) */
			/* bindless pools */
			const uint32_t num_desc = 1 + rnd_n(rnd_n(2) ? 64 : 20000);
			VkDescriptorPool p_old, p_new;
			s_side = 0;
			p_old = old_alloc->allocate_bindless_pool(1, num_desc);
			s_side = 1;
			p_new = granite_descriptor_allocator_bindless_pool(&c_alloc, 1, num_desc);
			CHECK(plain((uint64_t)(uintptr_t)p_old) == plain((uint64_t)(uintptr_t)p_new) && s_log[0] == s_log[1],
			      "bindless pool differs");
			logs_clear();

			s_side = 0;
			Vulkan::BindlessDescriptorPool *b_old = new Vulkan::BindlessDescriptorPool(&device, old_alloc, p_old, 1, num_desc);
			s_side = 1;
			granite_bindless_pool b_new;
			granite_bindless_pool_init(&b_new, &c_alloc, p_new, num_desc);

			const unsigned steps = 1 + rnd_n(60);
			for (unsigned s = 0; s < steps; s++)
			{
				const uint32_t kind = rnd_n(8);
				if (kind < 6)
				{
					const uint32_t count = 1 + rnd_n(rnd_n(3) ? 16 : num_desc + 4);
					bool ok_old;
					int ok_new;
					s_side = 0;
					ok_old = b_old->allocate_descriptors(count);
					s_side = 1;
					ok_new = granite_bindless_pool_allocate(&b_new, count);
					Vulkan::BindlessDescriptorSet set_old = b_old->get_descriptor_set();
					CHECK(ok_old == (ok_new != 0) && bool(set_old) == (b_new.set_valid != 0) &&
					          plain((uint64_t)(uintptr_t)set_old.handle.set) == plain((uint64_t)(uintptr_t)b_new.set) &&
					          b_old->get_descriptor_base() == b_new.descriptor_base,
					      "range of %u: %d against %d", count, (int)ok_old, ok_new);
					ranges += ok_old;
					if (ok_old)
					{
						/* the range's textures, some or all, then written */
						const uint32_t pushes = rnd_n(count + 1);
						for (uint32_t q = 0; q < pushes; q++)
						{
							Vulkan::ImageView view;
							view.v.view = (VkImageView)(uintptr_t)(0x1000 + rnd_n(500));
							s_side = 0;
							b_old->push_texture(view);
							s_side = 1;
							granite_bindless_pool_push_texture(&b_new, view.v.view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL);
						}
						s_side = 0;
						b_old->update();
						s_side = 1;
						granite_bindless_pool_update(&b_new);
					}
				}
				else
				{
					s_side = 0;
					b_old->reset();
					s_side = 1;
					granite_bindless_pool_reset(&b_new);
				}
				CHECK(s_log[0] == s_log[1], "bindless kind %u: the driver's calls differ", kind);
				logs_clear();
			}
			s_side = 0;
			delete b_old;
			s_side = 1;
			/* (the C++ face destroys the pool through the device) */
			if (b_new.pool)
			{
				s_log[1].push_back(0xde5700ull);
				s_log[1].push_back((uint64_t)(uintptr_t)b_new.pool);
			}
			granite_bindless_pool_deinit(&b_new);
			/* (handles differ by side: compare the destroyed pool by count) */
			for (size_t k = 0; k < s_log[0].size(); k++)
				s_log[0][k] = plain(s_log[0][k]);
			for (size_t k = 0; k < s_log[1].size(); k++)
				s_log[1][k] = plain(s_log[1][k]);
			CHECK(s_log[0] == s_log[1], "bindless teardown differs");
			logs_clear();
		}

		s_side = 0;
		delete old_alloc;
		s_side = 1;
		granite_descriptor_allocator_deinit(&c_alloc);
		CHECK(s_log[0] == s_log[1], "teardown: the driver's calls differ");
	}

	printf("%s: granite descriptor sets, %u layouts (%u bindless), %u sets handed out, %u bindless ranges, %u checks, "
	       "%u differ\n",
	       s_fails ? "FAIL" : "PASS", cases, bindless_cases, sets_handed, ranges, s_checks, s_fails);
	return s_fails != 0;
}
