/* Granite's device allocator in C (memory_allocator.c) against the C++
 * DeviceAllocator it replaces (allocator_ref/, cut from git), both on the
 * core's real heap (GSVulkanHeap.c), over a fake Vulkan device that
 * hands out memory, maps it, and records every call made of it.
 *
 * Six memory layouts: a discrete card with a small PCI BAR heap (which
 * the allocator limits to its budget), first or last among the heaps;
 * the same card with resizable BAR, or a BAR heap as large as the host
 * heap, or no host-only heap (no limit, all three); an integrated GPU
 * with one heap; coherent and
 * non-coherent host memory; with and without memory priorities, device
 * addresses and VK_EXT_memory_budget. On each, a long run of buffer and
 * image allocations of every mode and memory type (images the driver
 * wants dedicated memory for among them, and sizes past what a heap
 * holds, which fail), frees, maps and unmaps for reading and writing at
 * offsets, garbage collections and budget queries. Both sides must give
 * the same answers -- memory, offsets, sizes, where a map points -- and
 * make the same driver calls in the same order: allocations with their
 * flags and priorities, frees, maps, and every range flushed or
 * invalidated. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <map>

#include "memory_allocator.hpp" /* (the reference: allocator_ref/) */
#include "device.hpp"          /* (its stand-in device) */
#include "memory_allocator.h"   /* (the C: Granite/vulkan/) */

static uint64_t s_rng = 0x510E527FADE682D1ull;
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
static uint64_t s_next_memory[2];
static std::map<uint64_t, std::vector<uint8_t> > s_backing[2];
static VkPhysicalDeviceMemoryProperties s_props;
static VkDeviceSize s_heap_used[2][VK_MAX_MEMORY_HEAPS];
/* each memory's heap and size, to give back when it is freed */
static std::map<uint64_t, std::pair<uint32_t, VkDeviceSize> > s_memory[2];
static VkDeviceSize s_budget[VK_MAX_MEMORY_HEAPS], s_usage[VK_MAX_MEMORY_HEAPS];

static void record(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
	s_log[s_side].push_back(a);
	s_log[s_side].push_back(b);
	s_log[s_side].push_back(c);
	s_log[s_side].push_back(d);
}

static VkResult VKAPI_CALL fake_allocate_memory(VkDevice, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *,
                                                VkDeviceMemory *memory)
{
	uint64_t flags = 0, priority_bits = 0, dedicated = 0;
	const VkBaseInStructure *next = (const VkBaseInStructure *)info->pNext;
	const uint32_t heap = s_props.memoryTypes[info->memoryTypeIndex].heapIndex;
	for (; next; next = next->pNext)
	{
		if (next->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO)
			flags = ((const VkMemoryAllocateFlagsInfo *)next)->flags;
		else if (next->sType == VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT)
		{
			const float p = ((const VkMemoryPriorityAllocateInfoEXT *)next)->priority;
			memcpy(&priority_bits, &p, sizeof(p));
		}
		else if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO)
			dedicated = (uint64_t)((const VkMemoryDedicatedAllocateInfo *)next)->image;
	}
	record(1, info->allocationSize, info->memoryTypeIndex, flags ^ (priority_bits << 8) ^ (dedicated << 40));
	if (s_heap_used[s_side][heap] + info->allocationSize > s_props.memoryHeaps[heap].size)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	s_heap_used[s_side][heap] += info->allocationSize;
	*memory = (VkDeviceMemory)(uintptr_t)++s_next_memory[s_side];
	s_memory[s_side][(uint64_t)(uintptr_t)*memory] = std::make_pair(heap, info->allocationSize);
	/* (host-visible memory gets something to map: a page per MB stands in) */
	if (s_props.memoryTypes[info->memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
		s_backing[s_side][(uint64_t)(uintptr_t)*memory].resize(1);
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_free_memory(VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks *)
{
	const std::pair<uint32_t, VkDeviceSize> m = s_memory[s_side][(uint64_t)(uintptr_t)memory];
	record(2, (uint64_t)(uintptr_t)memory, 0, 0);
	s_heap_used[s_side][m.first] -= m.second;
	s_memory[s_side].erase((uint64_t)(uintptr_t)memory);
}

/* A mapping's address: the memory's handle in the high bits, so that
 * both sides' pointers compare as offsets into the same memory. */
static VkResult VKAPI_CALL fake_map_memory(VkDevice, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size,
                                           VkMemoryMapFlags, void **data)
{
	record(3, (uint64_t)(uintptr_t)memory, offset, size);
	*data = (void *)(uintptr_t)(((uint64_t)(uintptr_t)memory << 40) + offset);
	return VK_SUCCESS;
}

static void VKAPI_CALL fake_unmap_memory(VkDevice, VkDeviceMemory memory)
{
	record(4, (uint64_t)(uintptr_t)memory, 0, 0);
}

static VkResult VKAPI_CALL fake_flush(VkDevice, uint32_t count, const VkMappedMemoryRange *ranges)
{
	for (uint32_t i = 0; i < count; i++)
		record(5, (uint64_t)(uintptr_t)ranges[i].memory, ranges[i].offset, ranges[i].size);
	return VK_SUCCESS;
}

static VkResult VKAPI_CALL fake_invalidate(VkDevice, uint32_t count, const VkMappedMemoryRange *ranges)
{
	for (uint32_t i = 0; i < count; i++)
		record(6, (uint64_t)(uintptr_t)ranges[i].memory, ranges[i].offset, ranges[i].size);
	return VK_SUCCESS;
}

/* An image wants its own memory when its handle's low bits say so:
 * 1 prefers, 2 requires. */
static void VKAPI_CALL fake_image_requirements2(VkDevice, const VkImageMemoryRequirementsInfo2 *info,
                                                VkMemoryRequirements2 *req)
{
	const uint64_t image = (uint64_t)(uintptr_t)info->image;
	VkBaseOutStructure *next = (VkBaseOutStructure *)req->pNext;
	/* (a chain the driver would follow: nothing hangs off the query) */
	record(7, image, (uint64_t)(uintptr_t)info->pNext, info->sType);
	for (; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
		{
			VkMemoryDedicatedRequirements *d = (VkMemoryDedicatedRequirements *)next;
			d->prefersDedicatedAllocation = (image & 1) != 0;
			d->requiresDedicatedAllocation = (image & 2) != 0;
		}
}

static VkResult VKAPI_CALL fake_bind_image(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }

extern "C" void VKAPI_CALL fake_memory_properties2(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties2 *props)
{
	VkBaseOutStructure *next = (VkBaseOutStructure *)props->pNext;
	record(8, 0, 0, 0);
	props->memoryProperties = s_props;
	for (; next; next = next->pNext)
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT)
		{
			VkPhysicalDeviceMemoryBudgetPropertiesEXT *b = (VkPhysicalDeviceMemoryBudgetPropertiesEXT *)next;
			memcpy(b->heapBudget, s_budget, sizeof(s_budget));
			memcpy(b->heapUsage, s_usage, sizeof(s_usage));
		}
}
extern "C" {
PFN_vkGetPhysicalDeviceMemoryProperties2 pcsx2_vkGetPhysicalDeviceMemoryProperties2 = fake_memory_properties2;
}

/* --- the layouts ------------------------------------------------------- */

static const VkDeviceSize MiB = 1024ull * 1024;

static void layout(unsigned which)
{
	memset(&s_props, 0, sizeof(s_props));
	switch (which)
	{
	case 0: /* discrete, small PCI BAR */
	case 1: /* discrete, resizable BAR */
		s_props.memoryHeapCount = 3;
		s_props.memoryHeaps[0].size = 1024 * MiB;
		s_props.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryHeaps[1].size = 2048 * MiB;
		s_props.memoryHeaps[2].size = which == 0 ? 256 * MiB : 1024 * MiB;
		s_props.memoryHeaps[2].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryTypeCount = 4;
		s_props.memoryTypes[0].heapIndex = 0;
		s_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		s_props.memoryTypes[1].heapIndex = 1;
		s_props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		s_props.memoryTypes[2].heapIndex = 1;
		s_props.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
		s_props.memoryTypes[3].heapIndex = 2;
		s_props.memoryTypes[3].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		                                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		break;
	case 3: /* the small BAR heap first, the host heap last */
		s_props.memoryHeapCount = 3;
		s_props.memoryHeaps[0].size = 256 * MiB;
		s_props.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryHeaps[1].size = 1024 * MiB;
		s_props.memoryHeaps[1].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryHeaps[2].size = 2048 * MiB;
		s_props.memoryTypeCount = 3;
		s_props.memoryTypes[0].heapIndex = 0;
		s_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		                                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		s_props.memoryTypes[1].heapIndex = 1;
		s_props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		s_props.memoryTypes[2].heapIndex = 2;
		s_props.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
		break;
	case 4: /* a device heap and a BAR heap, no host-only heap: no limit */
		s_props.memoryHeapCount = 2;
		s_props.memoryHeaps[0].size = 1024 * MiB;
		s_props.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryHeaps[1].size = 256 * MiB;
		s_props.memoryHeaps[1].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryTypeCount = 2;
		s_props.memoryTypes[0].heapIndex = 0;
		s_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		s_props.memoryTypes[1].heapIndex = 1;
		s_props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		break;
	case 5: /* a BAR heap as large as the host heap: no limit */
		s_props.memoryHeapCount = 3;
		s_props.memoryHeaps[0].size = 2048 * MiB;
		s_props.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryHeaps[1].size = 512 * MiB;
		s_props.memoryHeaps[2].size = 512 * MiB;
		s_props.memoryHeaps[2].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryTypeCount = 3;
		s_props.memoryTypes[0].heapIndex = 0;
		s_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		s_props.memoryTypes[1].heapIndex = 1;
		s_props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		s_props.memoryTypes[2].heapIndex = 2;
		s_props.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		break;
	default: /* integrated: one heap (case 2) */
		s_props.memoryHeapCount = 1;
		s_props.memoryHeaps[0].size = 1536 * MiB;
		s_props.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		s_props.memoryTypeCount = 2;
		s_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		                                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		s_props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		                                       VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
		break;
	}
	for (uint32_t i = 0; i < s_props.memoryHeapCount; i++)
	{
		s_budget[i] = s_props.memoryHeaps[i].size - s_props.memoryHeaps[i].size / (2 + rnd_n(6));
		s_usage[i] = rnd_n(64) * MiB;
	}
}

/* --- the run ----------------------------------------------------------- */

static unsigned s_fails, s_checks;
#define CHECK(cond, ...)                                    \
	do                                                      \
	{                                                       \
		s_checks++;                                         \
		if (!(cond) && s_fails++ < 10)                      \
		{                                                   \
			printf("FAIL layout %u op %u: ", which, op);   \
			printf(__VA_ARGS__);                            \
			printf("\n");                                   \
		}                                                   \
	} while (0)

struct Live
{
	Vulkan::DeviceAllocation old_alloc;
	gs_vk_alloc_t new_alloc;
	bool host;
};

int main(int argc, char **argv)
{
	const unsigned ops = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 20000;
	unsigned which, round, allocs = 0, failed = 0, flushes = 0;

	for (round = 0; round < 8; round++)
		for (which = 0; which < 6; which++)
		{
			VulkanDeviceTable table;
			Vulkan::Device device;
			std::vector<Live> live;
			granite_device_allocator c_alloc;
			unsigned op;

			memset(&table, 0, sizeof(table));
			table.vkAllocateMemory = fake_allocate_memory;
			table.vkFreeMemory = fake_free_memory;
			table.vkMapMemory = fake_map_memory;
			table.vkUnmapMemory = fake_unmap_memory;
			table.vkFlushMappedMemoryRanges = fake_flush;
			table.vkInvalidateMappedMemoryRanges = fake_invalidate;
			table.vkGetImageMemoryRequirements2 = fake_image_requirements2;
			table.vkBindImageMemory = fake_bind_image;

			layout(which);
			memset(&device, 0, sizeof(device));
			device.table = &table;
			device.mem_props = s_props;
			device.gpu_props.limits.nonCoherentAtomSize = 1u << rnd_n(9);
			device.features.memory_priority_features.memoryPriority = rnd_n(2);
			device.features.vk12_features.bufferDeviceAddress = rnd_n(2);
			device.features.supports_memory_budget = rnd_n(2) != 0;
			device.device = (VkDevice)(uintptr_t)0x1234;
			device.gpu = (VkPhysicalDevice)(uintptr_t)0x5678;
			memset(s_heap_used, 0, sizeof(s_heap_used));
			s_next_memory[0] = s_next_memory[1] = 0;
			s_backing[0].clear();
			s_backing[1].clear();
			s_memory[0].clear();
			s_memory[1].clear();
			s_log[0].clear();
			s_log[1].clear();

			{
				Vulkan::DeviceAllocator *old_alloc = new Vulkan::DeviceAllocator();
				s_side = 0;
				old_alloc->init(&device);
				s_side = 1;
				granite_device_allocator_init(&c_alloc, device.device, device.gpu, &table, &device.mem_props,
				                              device.gpu_props.limits.nonCoherentAtomSize,
				                              device.features.memory_priority_features.memoryPriority,
				                              device.features.vk12_features.bufferDeviceAddress,
				                              device.features.supports_memory_budget);
				op = 0;
				CHECK(s_log[0] == s_log[1], "init: the driver's calls differ");

				for (op = 1; op <= ops; op++)
				{
					const uint32_t kind = rnd_n(20);
					s_log[0].clear();
					s_log[1].clear();

					if (kind < 8 || live.empty())
					{
						/* an allocation: a buffer, or an image */
						const bool image = kind & 1;
						const VkDeviceSize size = rnd_n(4) ? 1 + rnd_n(4 * (uint32_t)MiB)
						                                   : (VkDeviceSize)(1 + rnd_n(600)) * MiB;
						const VkDeviceSize align = (VkDeviceSize)1 << rnd_n(17);
						const uint32_t mode = rnd_n(5);
						const uint32_t type = rnd_n(s_props.memoryTypeCount);
						const VkImage vk_image = (VkImage)(uintptr_t)(((uint64_t)op << 4) | rnd_n(4));
						Live l;
						bool ok_old;
						int ok_new;
						memset(&l.new_alloc, 0xcd, sizeof(l.new_alloc));
						s_side = 0;
						ok_old = image ? old_alloc->allocate_image_memory(size, align, Vulkan::AllocationMode(mode), type,
						                                                    vk_image, &l.old_alloc)
						               : old_alloc->allocate_generic_memory(size, align, Vulkan::AllocationMode(mode),
						                                                    type, &l.old_alloc);
						s_side = 1;
						ok_new = image ? granite_device_allocator_allocate_image(&c_alloc, size, align, mode, type,
						                                                         vk_image, &l.new_alloc)
						               : granite_device_allocator_allocate_buffer(&c_alloc, size, align, mode, type,
						                                                          &l.new_alloc);
						CHECK(ok_old == (ok_new != 0) && l.old_alloc.get_memory() == l.new_alloc.memory &&
						          l.old_alloc.get_offset() == l.new_alloc.offset &&
						          l.old_alloc.get_size() == l.new_alloc.size,
						      "allocation of %llu (%s, mode %u, type %u): %d against %d",
						      (unsigned long long)size, image ? "image" : "buffer", mode, type, (int)ok_old, ok_new);
						allocs++;
						if (ok_old)
						{
							l.host = (s_props.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
							live.push_back(l);
						}
						else
							failed++;
					}
					else if (kind < 12)
					{
						/* a free */
						const size_t k = rnd_n((uint32_t)live.size());
						s_side = 0;
						old_alloc->free(live[k].old_alloc);
						s_side = 1;
						granite_device_allocator_free(&c_alloc, &live[k].new_alloc);
						CHECK(live[k].old_alloc.get_memory() == VK_NULL_HANDLE &&
						          live[k].new_alloc.memory == VK_NULL_HANDLE && live[k].new_alloc.size == 0,
						      "free: not cleared");
						live[k] = live.back();
						live.pop_back();
					}
					else if (kind < 17)
					{
						/* a map and an unmap, for reading, writing or both */
						const size_t k = rnd_n((uint32_t)live.size());
						const uint32_t access = 1 + rnd_n(3);
						const VkDeviceSize size = live[k].old_alloc.get_size();
						const VkDeviceSize offset = rnd_n((uint32_t)(size > 1 ? size - 1 : 1));
						const VkDeviceSize length = 1 + rnd_n((uint32_t)(size - offset));
						void *p_old, *p_new;
						s_side = 0;
						p_old = old_alloc->map_memory(live[k].old_alloc, access, offset, length);
						old_alloc->unmap_memory(live[k].old_alloc, access, offset, length);
						s_side = 1;
						p_new = granite_device_allocator_map(&c_alloc, &live[k].new_alloc, access, offset, length);
						granite_device_allocator_unmap(&c_alloc, &live[k].new_alloc, access, offset, length);
						CHECK(p_old == p_new && (p_old != NULL) == live[k].host, "map: %p against %p", p_old, p_new);
					}
					else if (kind < 18)
					{
						s_side = 0;
						old_alloc->garbage_collect();
						s_side = 1;
						granite_device_allocator_garbage_collect(&c_alloc);
					}
					else
					{
						Vulkan::HeapBudget b_old[VK_MAX_MEMORY_HEAPS];
						granite_heap_budget b_new[VK_MAX_MEMORY_HEAPS];
						memset(b_old, 0, sizeof(b_old));
						memset(b_new, 0xcd, sizeof(b_new));
						s_side = 0;
						old_alloc->get_memory_budget(b_old);
						s_side = 1;
						granite_device_allocator_get_budget(&c_alloc, b_new);
						CHECK(memcmp(b_old, b_new, s_props.memoryHeapCount * sizeof(b_new[0])) == 0, "budgets differ");
					}

					for (size_t e = 0; e < s_log[0].size(); e += 4)
						flushes += s_log[0][e] == 5 || s_log[0][e] == 6;
					CHECK(s_log[0] == s_log[1], "kind %u: the driver's calls differ (%zu against %zu)", kind,
					      s_log[0].size() / 4, s_log[1].size() / 4);
				}

				/* everything given back, the same way */
				s_log[0].clear();
				s_log[1].clear();
				s_side = 0;
				for (size_t k = 0; k < live.size(); k++)
					old_alloc->free(live[k].old_alloc);
				delete old_alloc;
				s_side = 1;
				for (size_t k = 0; k < live.size(); k++)
					granite_device_allocator_free(&c_alloc, &live[k].new_alloc);
				granite_device_allocator_deinit(&c_alloc);
				CHECK(s_log[0] == s_log[1], "teardown: the driver's calls differ");
			}
		}

	printf("%s: granite device allocator, %u allocations (%u failed), %u ranges flushed or invalidated, %u checks, "
	       "%u differ\n",
	       s_fails ? "FAIL" : "PASS", allocs, failed, flushes, s_checks, s_fails);
	return s_fails != 0;
}
