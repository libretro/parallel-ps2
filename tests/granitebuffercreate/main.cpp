// Buffer creation in C (Granite/vulkan/buffer_create.c) against the
// Device::create_buffer code it replaced (reference.hpp, from git): random
// sizes, usages, domains, family sets and memory type masks through a fake
// driver that runs out of memory, refuses buffers and fails binds, both
// sides over their own C allocator; and texel views as the old
// Device::create_buffer_view made them. The driver's calls, in order, and what
// comes back must match.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "buffer_create.h"
#include "reference.hpp"

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return uint32_t(rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static int side;
static std::vector<uint64_t> calls[2];
static uint64_t next_handle[2];
static VkPhysicalDeviceMemoryProperties props;
static VkDeviceSize type_left[VK_MAX_MEMORY_TYPES][2];
static VkDeviceSize req_size, req_align;
static uint32_t req_bits;
static int fail_create, fail_bind;

static void log4(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
	calls[side].push_back(a); calls[side].push_back(b); calls[side].push_back(c); calls[side].push_back(d);
}

static VkResult VKAPI_CALL f_create_buffer(VkDevice, const VkBufferCreateInfo *info, const VkAllocationCallbacks *,
                                           VkBuffer *buffer)
{
	log4(1, info->size, info->usage, info->flags);
	log4(info->sharingMode, info->queueFamilyIndexCount,
	     info->queueFamilyIndexCount ? info->pQueueFamilyIndices[0] : 99,
	     info->queueFamilyIndexCount > 1 ? info->pQueueFamilyIndices[1] : 99);
	if (fail_create)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	*buffer = (VkBuffer)(uintptr_t)(0x1000 + ++next_handle[side]);
	return VK_SUCCESS;
}
static void VKAPI_CALL f_reqs2(VkDevice, const VkBufferMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *reqs)
{
	log4(2, (uint64_t)(uintptr_t)info->buffer, reqs->sType, 0);
	reqs->memoryRequirements.size = req_size;
	reqs->memoryRequirements.alignment = req_align;
	reqs->memoryRequirements.memoryTypeBits = req_bits;
}
static void VKAPI_CALL f_destroy_buffer(VkDevice, VkBuffer buffer, const VkAllocationCallbacks *)
{
	log4(3, (uint64_t)(uintptr_t)buffer, 0, 0);
}
static void VKAPI_CALL f_destroy_image(VkDevice, VkImage image, const VkAllocationCallbacks *)
{
	log4(11, (uint64_t)(uintptr_t)image, 0, 0);
}
static VkResult VKAPI_CALL f_bind(VkDevice, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
	log4(4, (uint64_t)(uintptr_t)buffer, (uint64_t)(uintptr_t)memory, offset);
	return fail_bind ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static VkDeviceAddress VKAPI_CALL f_bda(VkDevice, const VkBufferDeviceAddressInfo *info)
{
	log4(5, (uint64_t)(uintptr_t)info->buffer, info->sType, 0);
	return ((uint64_t)(uintptr_t)info->buffer) << 20;
}
static int fail_view;
static VkResult VKAPI_CALL f_create_view(VkDevice, const VkBufferViewCreateInfo *info, const VkAllocationCallbacks *,
                                         VkBufferView *view)
{
	log4(10, info->sType, (uint64_t)(uintptr_t)info->pNext, info->flags);
	log4((uint64_t)(uintptr_t)info->buffer, info->format, info->offset, info->range);
	if (fail_view)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*view = (VkBufferView)(uintptr_t)(0x9000 + ++next_handle[side]);
	return VK_SUCCESS;
}
static VkResult VKAPI_CALL f_allocate(VkDevice, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *,
                                      VkDeviceMemory *memory)
{
	log4(6, info->allocationSize, info->memoryTypeIndex, 0);
	if (type_left[info->memoryTypeIndex][side] < info->allocationSize)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	type_left[info->memoryTypeIndex][side] -= info->allocationSize;
	*memory = (VkDeviceMemory)(uintptr_t)(0x100000 + ++next_handle[side]);
	return VK_SUCCESS;
}
static void VKAPI_CALL f_free(VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks *)
{
	log4(7, (uint64_t)(uintptr_t)memory, 0, 0);
}
static VkResult VKAPI_CALL f_map(VkDevice, VkDeviceMemory memory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags,
                                 void **data)
{
	static unsigned char backing[16];
	log4(8, (uint64_t)(uintptr_t)memory, 0, 0);
	*data = backing;
	return VK_SUCCESS;
}
static void VKAPI_CALL f_unmap(VkDevice, VkDeviceMemory memory) { log4(9, (uint64_t)(uintptr_t)memory, 0, 0); }

extern "C" void VKAPI_CALL fake_memory_properties2(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties2 *p)
{
	p->memoryProperties = props;
}
extern "C" {
PFN_vkGetPhysicalDeviceMemoryProperties2 pcsx2_vkGetPhysicalDeviceMemoryProperties2 = fake_memory_properties2;
}

static unsigned warnings;
extern "C" void pgs_log(int level, const char *, ...)
{
	if (level == 2)
		warnings++;
}

static const VkDeviceSize MiB = 1024ull * 1024;

static void layout(unsigned which)
{
	memset(&props, 0, sizeof(props));
	if (which == 0) /* discrete, small PCI BAR */
	{
		props.memoryHeapCount = 3;
		props.memoryHeaps[0].size = 1024 * MiB;
		props.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		props.memoryHeaps[1].size = 2048 * MiB;
		props.memoryHeaps[2].size = 256 * MiB;
		props.memoryHeaps[2].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		props.memoryTypeCount = 4;
		props.memoryTypes[0].heapIndex = 0;
		props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		props.memoryTypes[1].heapIndex = 1;
		props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		props.memoryTypes[2].heapIndex = 1;
		props.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
		props.memoryTypes[3].heapIndex = 2;
		props.memoryTypes[3].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	}
	else /* integrated, one heap */
	{
		props.memoryHeapCount = 1;
		props.memoryHeaps[0].size = 2048 * MiB;
		props.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
		props.memoryTypeCount = 2;
		props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		props.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	}
}

#define CHECK(c, ...) do { if (!(c)) { printf("granitebuffercreate: " __VA_ARGS__); printf("\n"); return 1; } } while (0)

int main()
{
	VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkCreateBuffer = f_create_buffer;
	table.vkGetBufferMemoryRequirements2 = f_reqs2;
	table.vkDestroyBuffer = f_destroy_buffer;
	table.vkDestroyImage = f_destroy_image;
	table.vkBindBufferMemory = f_bind;
	table.vkGetBufferDeviceAddress = f_bda;
	table.vkAllocateMemory = f_allocate;
	table.vkFreeMemory = f_free;
	table.vkMapMemory = f_map;
	table.vkUnmapMemory = f_unmap;
	table.vkCreateBufferView = f_create_view;

	const VkDevice device = (VkDevice)(uintptr_t)0x77;
	unsigned cases = 0, made = 0, fallbacks = 0, failed = 0;
	for (unsigned round = 0; round < 64; round++)
	{
		const unsigned which = round & 1;
		const VkPhysicalDeviceType type = which ? VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU : VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
		const int bda = int(rnd_n(2));
		const VkDeviceSize atom = VkDeviceSize(1) << rnd_n(13);
		layout(which);
		granite_device_allocator alloc[2];
		for (side = 0; side < 2; side++)
		{
			memset(&alloc[side], 0, sizeof(alloc[side]));
			CHECK(granite_device_allocator_init(&alloc[side], device, VK_NULL_HANDLE, &table, &props, atom, 0, bda, 0),
			      "allocator init");
		}
		for (unsigned t = 0; t < props.memoryTypeCount; t++)
			type_left[t][0] = type_left[t][1] = rnd_n(4) ? VkDeviceSize(rnd_n(512)) * MiB : 0;

		for (unsigned n = 0; n < 200; n++, cases++)
		{
			const uint32_t families[2] = { rnd_n(3), rnd_n(3) };
			const unsigned family_count = 1 + rnd_n(2);
			const VkDeviceSize size = rnd_n(4) ? 1 + rnd_n(1 << 20) : 1 + VkDeviceSize(rnd_n(64)) * MiB;
			const VkBufferUsageFlags usage = rnd() & 0x3ff;
			const int domain = int(rnd_n(GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE + 1));
			req_size = size + rnd_n(64);
			req_align = VkDeviceSize(1) << rnd_n(4);
			req_bits = rnd_n(4) ? (1u << props.memoryTypeCount) - 1 : rnd() & ((1u << props.memoryTypeCount) - 1);
			fail_create = rnd_n(16) == 0;
			fail_bind = rnd_n(16) == 0;

			VkBuffer old_buffer = VK_NULL_HANDLE;
			gs_vk_alloc_t a[2];
			uint32_t old_type = 0;
			VkDeviceAddress old_bda = 0;
			int ok[2];
			const granite_buffer_info info = { size, usage, domain, unsigned(rnd_n(2)) };
			granite_buffer buf;
			memset(a, 0, sizeof(a));
			memset(&buf, 0x5a, sizeof(buf));
			side = 0;
			ok[0] = Old::create_buffer(device, &table, &alloc[0], props, type, atom, bda, families, family_count, size,
			                           usage, domain, old_buffer, a[0], old_type, old_bda);
			side = 1;
			ok[1] = granite_buffer_make(device, &table, &alloc[1], &props, type, atom, bda, families, family_count, &info,
			                            &buf);
			a[1] = buf.alloc;
			CHECK(calls[0] == calls[1], "case %u: the driver's calls differ", cases);
			CHECK(ok[0] == ok[1], "case %u: made %d against %d", cases, ok[1], ok[0]);
			if (ok[0])
			{
				CHECK(old_buffer == buf.buffer && old_type == buf.alloc.type && old_bda == buf.bda,
				      "case %u: what was made differs", cases);
				CHECK(buf.info.size == size && buf.info.domain == domain && buf.info.misc == info.misc &&
				      buf.info.usage == (usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT),
				      "case %u: the info kept differs", cases);
				CHECK(a[0].memory == a[1].memory && a[0].offset == a[1].offset && a[0].size == a[1].size &&
				      a[0].type == a[1].type && a[0].block == a[1].block, "case %u: the allocations differ", cases);
				made++;
				if (buf.alloc.type != (uint32_t)granite_find_memory_type_for_domain(&props, type, domain, req_bits))
					fallbacks++;
				/* handed back: destroyed then freed, as the device's
				 * separate lists did, against the one call; as a buffer,
				 * or as an image over the same memory, or the memory
				 * not its own */
				const unsigned how = rnd_n(4);
				if (how)
				{
					const int as_image = how == 2;
					const int own = how != 3;
					side = 0;
					if (as_image)
						table.vkDestroyImage(device, (VkImage)(uintptr_t)old_buffer, nullptr);
					else
						table.vkDestroyBuffer(device, old_buffer, nullptr);
					if (own)
						granite_device_allocator_free(&alloc[0], &a[0]);
					side = 1;
					if (as_image)
					{
						granite_retired_image ri = { (VkImage)(uintptr_t)buf.buffer, buf.alloc };
						if (!own)
							memset(&ri.alloc, 0, sizeof(ri.alloc));
						granite_device_allocator_destroy_image(&alloc[1], &ri);
						CHECK(ri.image == VK_NULL_HANDLE && ri.alloc.memory == VK_NULL_HANDLE, "case %u: image left", cases);
					}
					else
					{
						granite_retired_buffer rb = { buf.buffer, buf.alloc };
						if (!own)
							memset(&rb.alloc, 0, sizeof(rb.alloc));
						granite_device_allocator_destroy_buffer(&alloc[1], &rb);
						CHECK(rb.buffer == VK_NULL_HANDLE && rb.alloc.memory == VK_NULL_HANDLE, "case %u: buffer left",
						      cases);
					}
					if (!own) /* (freed on both sides, to keep the heaps alike) */
						for (side = 0; side < 2; side++)
							granite_device_allocator_free(&alloc[side], &a[side]);
					CHECK(calls[0] == calls[1], "case %u: handing back differs", cases);
				}
			}
			else
			{
				granite_buffer zero;
				memset(&zero, 0, sizeof(zero));
				CHECK(!memcmp(&buf, &zero, sizeof(buf)), "case %u: left over after failing", cases);
				failed++;
			}
		}
		for (side = 0; side < 2; side++)
			granite_device_allocator_deinit(&alloc[side]);
		CHECK(calls[0] == calls[1], "round %u: teardown differs", round);
	}
	CHECK(warnings, "no fallback warning");

	/* the texel views */
	unsigned views = 0;
	for (unsigned n = 0; n < 2000; n++, views++)
	{
		static const VkFormat formats[] = { VK_FORMAT_R8_UINT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R16_UINT };
		const VkBuffer b = (VkBuffer)(uintptr_t)(1 + rnd_n(1000));
		const VkFormat f = formats[rnd_n(3)];
		const VkDeviceSize offset = VkDeviceSize(rnd_n(64)) * 256;
		const VkDeviceSize range = rnd_n(2) ? VK_WHOLE_SIZE : 1 + rnd_n(4096);
		VkBufferView v[2] = { VK_NULL_HANDLE, (VkBufferView)(uintptr_t)0x5a5a };
		int ok[2];
		fail_view = rnd_n(8) == 0;
		side = 0;
		ok[0] = Old::create_buffer_view(device, &table, b, f, offset, range, v[0]);
		side = 1;
		ok[1] = granite_buffer_view_make(device, &table, b, f, offset, range, &v[1]);
		CHECK(calls[0] == calls[1] && ok[0] == ok[1] && v[0] == v[1], "view %u differs", views);
	}
	CHECK(made && fallbacks && failed, "a path untested: %u made, %u fell back, %u failed", made, fallbacks, failed);
	printf("granitebuffercreate: %u buffers as before (%u made, %u in fallback memory, %u failed), %u views\n", cases,
	       made, fallbacks, failed, views);
	return 0;
}
