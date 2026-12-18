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

#ifndef GRANITE_MEMORY_ALLOCATOR_H
#define GRANITE_MEMORY_ALLOCATOR_H

#include "vulkan_headers.h"
#include "../../../Renderers/Vulkan/GSVulkanHeap.h"

/* The device's memory (memory_allocator.c): the core's heap
 * (GS/Renderers/Vulkan/GSVulkanHeap.c), the one the Vulkan renderer
 * uses -- blocks taken from the driver and kept, allocations an offset
 * inside one, host-visible blocks mapped once -- and, on top of what
 * that renderer asks of it, memory priorities, device addresses for
 * buffers, dedicated memory where the driver prefers it, and a limit on
 * a small shared PCI BAR heap. */

/* What memory is for: a buffer (linear) or an image, and its priority
 * under pressure (Vulkan::AllocationMode has the same values). */
enum
{
	GRANITE_ALLOCATION_LINEAR_HOST_MAPPABLE = 0,
	GRANITE_ALLOCATION_LINEAR_DEVICE,
	GRANITE_ALLOCATION_LINEAR_DEVICE_HIGH_PRIORITY,
	GRANITE_ALLOCATION_OPTIMAL_RESOURCE,
	GRANITE_ALLOCATION_OPTIMAL_RENDER_TARGET
};

/* how a mapping is used (Vulkan::MemoryAccessFlag the same bits) */
#define GRANITE_MEMORY_ACCESS_WRITE_BIT 1u
#define GRANITE_MEMORY_ACCESS_READ_BIT  2u

typedef struct granite_heap_budget
{
	VkDeviceSize max_size;
	VkDeviceSize budget_size;
	VkDeviceSize tracked_usage;
	VkDeviceSize device_usage;
} granite_heap_budget;

typedef struct granite_device_allocator
{
	gs_vk_heap_t heap;
	VkDevice device;
	VkPhysicalDevice gpu;
	const struct VulkanDeviceTable *table;
	/* (the device's own, lent for the allocator's life) */
	const VkPhysicalDeviceMemoryProperties *memory_properties;
	int supports_memory_budget;
	int initialized;
} granite_device_allocator;

/* A buffer or image handed back with its memory, to go together once
 * the GPU is done with them (alloc all zero: memory not its own). */
typedef struct granite_retired_buffer
{
	VkBuffer buffer;
	gs_vk_alloc_t alloc;
} granite_retired_buffer;

typedef struct granite_retired_image
{
	VkImage image;
	gs_vk_alloc_t alloc;
} granite_retired_image;

#ifdef __cplusplus
extern "C" {
#endif

/* Sets up the heap over the device's memory types, with memory
 * priorities and device-address buffers when the device has them; a
 * PCI BAR heap gets its budget as a limit. 0 when the heap could not
 * be set up (every allocation then fails). */
int granite_device_allocator_init(granite_device_allocator *allocator, VkDevice device, VkPhysicalDevice gpu,
	const struct VulkanDeviceTable *table, const VkPhysicalDeviceMemoryProperties *memory_properties,
	VkDeviceSize non_coherent_atom_size, int memory_priority, int buffer_device_address,
	int supports_memory_budget);
/* Gives every block back. Nothing for one never set up (all zero). */
void granite_device_allocator_deinit(granite_device_allocator *allocator);

/* Memory for a buffer (linear) or an image of one memory type; an image
 * the driver would rather have its own memory for gets it. 0 when none
 * can be had (*alloc then all zero). mode: GRANITE_ALLOCATION_*. */
int granite_device_allocator_allocate_buffer(granite_device_allocator *allocator, VkDeviceSize size,
	VkDeviceSize alignment, unsigned mode, uint32_t memory_type, gs_vk_alloc_t *alloc);
int granite_device_allocator_allocate_image(granite_device_allocator *allocator, VkDeviceSize size,
	VkDeviceSize alignment, unsigned mode, uint32_t memory_type, VkImage image, gs_vk_alloc_t *alloc);
/* Frees and clears; nothing for one all zero. */
void granite_device_allocator_free(granite_device_allocator *allocator, gs_vk_alloc_t *alloc);
/* Destroyed, then its memory freed and cleared. */
void granite_device_allocator_destroy_buffer(granite_device_allocator *allocator, granite_retired_buffer *retired);
void granite_device_allocator_destroy_image(granite_device_allocator *allocator, granite_retired_image *retired);
/* Empty blocks back to the driver. */
void granite_device_allocator_garbage_collect(granite_device_allocator *allocator);

/* A host pointer to offset into an allocation, NULL for memory the host
 * cannot see; reading (GRANITE_MEMORY_ACCESS_READ_BIT) from memory that
 * is not coherent invalidates the range first. unmap flushes a written
 * range of memory that is not coherent; the mapping itself stays. */
void *granite_device_allocator_map(granite_device_allocator *allocator, const gs_vk_alloc_t *alloc,
	uint32_t access, VkDeviceSize offset, VkDeviceSize length);
void granite_device_allocator_unmap(granite_device_allocator *allocator, const gs_vk_alloc_t *alloc,
	uint32_t access, VkDeviceSize offset, VkDeviceSize length);

/* Each memory heap's size, budget and use: the driver's figures with
 * VK_EXT_memory_budget, else three quarters of the heap and what this
 * allocator holds. budgets: one per heap of the device. */
void granite_device_allocator_get_budget(granite_device_allocator *allocator, granite_heap_budget *budgets);

#ifdef __cplusplus
}
#endif

#endif
