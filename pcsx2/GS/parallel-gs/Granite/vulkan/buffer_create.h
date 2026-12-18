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


#ifndef GRANITE_BUFFER_CREATE_H
#define GRANITE_BUFFER_CREATE_H

#include "vulkan_headers.h"
#include "memory_allocator.h"
#include "memory_select.h"

/* Zero filled when made (no initial data). */
#define GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT 1u

/* What a buffer is asked for as. */
struct granite_buffer_info
{
	VkDeviceSize size;
	VkBufferUsageFlags usage;
	int domain;    /* GRANITE_BUFFER_DOMAIN_* (memory_select.h) */
	unsigned misc; /* GRANITE_BUFFER_MISC_* */
};

/* A made buffer: its info has the transfer usages added; alloc.type is
 * its memory type. */
struct granite_buffer
{
	VkBuffer buffer;
	VkDeviceAddress bda;
	gs_vk_alloc_t alloc;
	struct granite_buffer_info info;
};

/* A texel buffer view; its cookie tells descriptor sets apart. */
struct granite_buffer_view
{
	VkBufferView view;
	uint64_t cookie;
};

#ifdef __cplusplus
extern "C" {
#endif

/* A buffer as @info asks, in memory of its domain, shared by the queue
 * families of @families (@family_count), its memory taken from
 * @allocator and bound, and its device address read when
 * @device_address. The linked domains are
 * scarce: when they run out, host or device memory is taken instead. 1
 * with *@buffer filled in; 0 with it all zero, nothing left made. */
int granite_buffer_make(VkDevice device, const struct VulkanDeviceTable *table, granite_device_allocator *allocator,
	const VkPhysicalDeviceMemoryProperties *mem_props, VkPhysicalDeviceType device_type,
	VkDeviceSize non_coherent_atom, int device_address, const uint32_t *families, unsigned family_count,
	const struct granite_buffer_info *info, struct granite_buffer *buffer);

/* A view of @format over @buffer's [@offset, @offset + @range). 1 with
 * *@view, 0 with it VK_NULL_HANDLE. */
int granite_buffer_view_make(VkDevice device, const struct VulkanDeviceTable *table, VkBuffer buffer,
	VkFormat format, VkDeviceSize offset, VkDeviceSize range, VkBufferView *view);

#ifdef __cplusplus
}
#endif

#endif
