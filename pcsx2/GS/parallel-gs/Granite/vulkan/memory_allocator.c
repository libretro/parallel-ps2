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

/* The device's memory (memory_allocator.h). */

#include <string.h>

#include "memory_allocator.h"

/* 64 MB blocks, an eighth of a smaller memory heap (the heap's rule). */
#define GRANITE_ALLOCATOR_BLOCK_SIZE ((VkDeviceSize)64 * 1024 * 1024)

/* The heap's classes: low, middle, high. */
static unsigned granite_allocation_priority(unsigned mode)
{
	switch (mode)
	{
	case GRANITE_ALLOCATION_LINEAR_DEVICE_HIGH_PRIORITY:
	case GRANITE_ALLOCATION_OPTIMAL_RENDER_TARGET:
		return 3;
	case GRANITE_ALLOCATION_LINEAR_DEVICE:
	case GRANITE_ALLOCATION_OPTIMAL_RESOURCE:
		return 2;
	default:
		return 1;
	}
}

int granite_device_allocator_init(granite_device_allocator *allocator, VkDevice device, VkPhysicalDevice gpu,
	const struct VulkanDeviceTable *table, const VkPhysicalDeviceMemoryProperties *memory_properties,
	VkDeviceSize non_coherent_atom_size, int memory_priority, int buffer_device_address,
	int supports_memory_budget)
{
	const VkMemoryPropertyFlags pinned = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
	VkMemoryPropertyFlags combined[VK_MAX_MEMORY_HEAPS];
	VkDeviceSize host_heap = 0, device_heap = 0;
	gs_vk_heap_fns_t fns;
	uint32_t i;

	memset(allocator, 0, sizeof(*allocator));
	allocator->device                 = device;
	allocator->gpu                    = gpu;
	allocator->table                  = table;
	allocator->memory_properties      = memory_properties;
	allocator->supports_memory_budget = supports_memory_budget;

	memset(&fns, 0, sizeof(fns));
	fns.allocate_memory   = table->vkAllocateMemory;
	fns.free_memory       = table->vkFreeMemory;
	fns.map_memory        = table->vkMapMemory;
	fns.unmap_memory      = table->vkUnmapMemory;
	fns.flush_ranges      = table->vkFlushMappedMemoryRanges;
	fns.invalidate_ranges = table->vkInvalidateMappedMemoryRanges;
	allocator->initialized = gs_vk_heap_init(&allocator->heap, device, memory_properties, &fns,
		GRANITE_ALLOCATOR_BLOCK_SIZE, non_coherent_atom_size, 0) != 0;

	allocator->heap.use_priority = memory_priority ? 1 : 0;
	if (buffer_device_address)
		allocator->heap.linear_flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

	/* A PCI BAR heap -- device-local and host-visible, smaller than both
	 * the device-only and the host-only heap, so not resizable BAR -- is
	 * shared with the driver and the frontend and goes unstable when
	 * overused: no block past its budget, and buffers that wanted it
	 * fall back to host memory. */
	memset(combined, 0, sizeof(combined));
	for (i = 0; i < memory_properties->memoryTypeCount; i++)
		combined[memory_properties->memoryTypes[i].heapIndex] |= memory_properties->memoryTypes[i].propertyFlags;
	for (i = 0; i < memory_properties->memoryHeapCount; i++)
	{
		if ((combined[i] & pinned) == VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
			&& memory_properties->memoryHeaps[i].size > host_heap)
			host_heap = memory_properties->memoryHeaps[i].size;
		else if ((combined[i] & pinned) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
			&& memory_properties->memoryHeaps[i].size > device_heap)
			device_heap = memory_properties->memoryHeaps[i].size;
	}
	if (host_heap && device_heap)
	{
		granite_heap_budget budgets[VK_MAX_MEMORY_HEAPS];
		granite_device_allocator_get_budget(allocator, budgets);
		for (i = 0; i < memory_properties->memoryHeapCount; i++)
			if ((combined[i] & pinned) == pinned && memory_properties->memoryHeaps[i].size < host_heap
				&& memory_properties->memoryHeaps[i].size < device_heap)
				allocator->heap.heap_limit[i] = budgets[i].budget_size;
	}
	return allocator->initialized;
}

void granite_device_allocator_deinit(granite_device_allocator *allocator)
{
	if (allocator->initialized)
		gs_vk_heap_shutdown(&allocator->heap);
	allocator->initialized = 0;
}

static int granite_device_allocator_allocate(granite_device_allocator *allocator, VkDeviceSize size,
	VkDeviceSize alignment, unsigned mode, int linear, uint32_t memory_type, VkImage dedicated, gs_vk_alloc_t *alloc)
{
	gs_vk_alloc_request_t request;
	memset(&request, 0, sizeof(request));
	request.req.size           = size;
	request.req.alignment      = alignment;
	request.req.memoryTypeBits = 1u << memory_type;
	request.linear             = linear ? 1 : 0;
	request.priority           = granite_allocation_priority(mode);
	request.dedicated_image    = dedicated;

	memset(alloc, 0, sizeof(*alloc));
	return allocator->initialized && gs_vk_heap_alloc_request(&allocator->heap, &request, alloc) != 0;
}

int granite_device_allocator_allocate_buffer(granite_device_allocator *allocator, VkDeviceSize size,
	VkDeviceSize alignment, unsigned mode, uint32_t memory_type, gs_vk_alloc_t *alloc)
{
	return granite_device_allocator_allocate(allocator, size, alignment, mode, 1, memory_type, VK_NULL_HANDLE,
		alloc);
}

int granite_device_allocator_allocate_image(granite_device_allocator *allocator, VkDeviceSize size,
	VkDeviceSize alignment, unsigned mode, uint32_t memory_type, VkImage image, gs_vk_alloc_t *alloc)
{
	VkMemoryDedicatedRequirements dedicated_req;
	VkImageMemoryRequirementsInfo2 info;
	VkMemoryRequirements2 mem_req;
	memset(&dedicated_req, 0, sizeof(dedicated_req));
	memset(&info, 0, sizeof(info));
	memset(&mem_req, 0, sizeof(mem_req));
	dedicated_req.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
	info.sType          = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
	mem_req.sType       = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
	info.image          = image;
	mem_req.pNext       = &dedicated_req;
	allocator->table->vkGetImageMemoryRequirements2(allocator->device, &info, &mem_req);

	return granite_device_allocator_allocate(allocator, size, alignment, mode, 0, memory_type,
		(dedicated_req.prefersDedicatedAllocation || dedicated_req.requiresDedicatedAllocation) ? image
																									: VK_NULL_HANDLE,
		alloc);
}

void granite_device_allocator_free(granite_device_allocator *allocator, gs_vk_alloc_t *alloc)
{
	if (alloc->memory != VK_NULL_HANDLE)
		gs_vk_heap_free(&allocator->heap, alloc);
	memset(alloc, 0, sizeof(*alloc));
}

void granite_device_allocator_destroy_buffer(granite_device_allocator *allocator, granite_retired_buffer *retired)
{
	if (retired->buffer != VK_NULL_HANDLE)
		allocator->table->vkDestroyBuffer(allocator->device, retired->buffer, NULL);
	retired->buffer = VK_NULL_HANDLE;
	granite_device_allocator_free(allocator, &retired->alloc);
}

void granite_device_allocator_destroy_image(granite_device_allocator *allocator, granite_retired_image *retired)
{
	if (retired->image != VK_NULL_HANDLE)
		allocator->table->vkDestroyImage(allocator->device, retired->image, NULL);
	retired->image = VK_NULL_HANDLE;
	granite_device_allocator_free(allocator, &retired->alloc);
}

void granite_device_allocator_garbage_collect(granite_device_allocator *allocator)
{
	if (allocator->initialized)
		gs_vk_heap_trim(&allocator->heap);
}

/* A range of an allocation, on nonCoherentAtomSize, within its block. */
static void granite_device_allocator_range(const granite_device_allocator *allocator, const gs_vk_alloc_t *alloc,
	VkDeviceSize offset, VkDeviceSize length, VkMappedMemoryRange *out)
{
	const VkDeviceSize atom  = allocator->heap.atom_size;
	const VkDeviceSize block = allocator->heap.blocks[alloc->block].size;
	VkDeviceSize begin       = alloc->offset + offset;
	VkDeviceSize end         = begin + length;

	begin &= ~(atom - 1);
	end = (end + atom - 1) & ~(atom - 1);
	if (end > block)
		end = block;

	memset(out, 0, sizeof(*out));
	out->sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
	out->memory = alloc->memory;
	out->offset = begin;
	out->size   = end - begin;
}

static int granite_device_allocator_coherent(const granite_device_allocator *allocator, const gs_vk_alloc_t *alloc)
{
	return (allocator->heap.props.memoryTypes[alloc->type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
}

void *granite_device_allocator_map(granite_device_allocator *allocator, const gs_vk_alloc_t *alloc,
	uint32_t access, VkDeviceSize offset, VkDeviceSize length)
{
	/* device-local memory, which cannot be mapped */
	if (!alloc->mapped)
		return NULL;
	if ((access & GRANITE_MEMORY_ACCESS_READ_BIT) && !granite_device_allocator_coherent(allocator, alloc))
	{
		VkMappedMemoryRange r;
		granite_device_allocator_range(allocator, alloc, offset, length, &r);
		allocator->table->vkInvalidateMappedMemoryRanges(allocator->device, 1, &r);
	}
	return (uint8_t *)alloc->mapped + offset;
}

void granite_device_allocator_unmap(granite_device_allocator *allocator, const gs_vk_alloc_t *alloc,
	uint32_t access, VkDeviceSize offset, VkDeviceSize length)
{
	if (!alloc->mapped)
		return;
	if ((access & GRANITE_MEMORY_ACCESS_WRITE_BIT) && !granite_device_allocator_coherent(allocator, alloc))
	{
		VkMappedMemoryRange r;
		granite_device_allocator_range(allocator, alloc, offset, length, &r);
		allocator->table->vkFlushMappedMemoryRanges(allocator->device, 1, &r);
	}
}

void granite_device_allocator_get_budget(granite_device_allocator *allocator, granite_heap_budget *budgets)
{
	const VkPhysicalDeviceMemoryProperties *const props = allocator->memory_properties;
	const uint32_t num_heaps = props->memoryHeapCount;
	uint32_t i;

	if (allocator->supports_memory_budget)
	{
		VkPhysicalDeviceMemoryProperties2 props2;
		VkPhysicalDeviceMemoryBudgetPropertiesEXT budget_props;
		memset(&props2, 0, sizeof(props2));
		memset(&budget_props, 0, sizeof(budget_props));
		props2.sType       = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
		budget_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
		props2.pNext       = &budget_props;
		vkGetPhysicalDeviceMemoryProperties2(allocator->gpu, &props2);
		for (i = 0; i < num_heaps; i++)
		{
			budgets[i].max_size      = props->memoryHeaps[i].size;
			budgets[i].budget_size   = budget_props.heapBudget[i];
			budgets[i].device_usage  = budget_props.heapUsage[i];
			budgets[i].tracked_usage = allocator->heap.heap_reserved[i];
		}
	}
	else
	{
		for (i = 0; i < num_heaps; i++)
		{
			budgets[i].max_size = props->memoryHeaps[i].size;
			/* three quarters */
			budgets[i].budget_size   = budgets[i].max_size - (budgets[i].max_size / 4);
			budgets[i].tracked_usage = allocator->heap.heap_reserved[i];
			budgets[i].device_usage  = allocator->heap.heap_reserved[i];
		}
	}
}
