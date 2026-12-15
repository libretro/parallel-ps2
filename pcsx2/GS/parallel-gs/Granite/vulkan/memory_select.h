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

#ifndef GRANITE_MEMORY_SELECT_H
#define GRANITE_MEMORY_SELECT_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* Which memory type a buffer or an image goes in, and how the allocator
 * treats it (memory_select.c). */

/* What a buffer's memory is for (Vulkan::BufferDomain, in its order). */
enum
{
	GRANITE_BUFFER_DOMAIN_DEVICE = 0,                   /* device local, perhaps not visible to the CPU */
	GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST,           /* on desktop, VRAM mapped over PCI */
	GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST_PREFER_DEVICE,
	GRANITE_BUFFER_DOMAIN_HOST,                         /* host memory, synced to the GPU */
	GRANITE_BUFFER_DOMAIN_CACHED_HOST,
	GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE
};

#ifdef __cplusplus
extern "C" {
#endif

/* The first memory type in @mask with all of @required, UINT32_MAX for
 * none. When @required does not ask for device local memory, a host type
 * that is not device local is preferred (NVK lists DEVICE | COHERENT
 * before COHERENT | CACHED). */
uint32_t granite_find_memory_type(const VkPhysicalDeviceMemoryProperties *props,
	uint32_t required, uint32_t mask);

/* The best memory type in @mask for a buffer domain, UINT32_MAX for none;
 * @device_type decides the last choice for the UMA domain. */
uint32_t granite_find_memory_type_for_domain(const VkPhysicalDeviceMemoryProperties *props,
	VkPhysicalDeviceType device_type, int domain, uint32_t mask);

/* An image's memory type: device local, else any in @mask. */
uint32_t granite_image_memory_type(const VkPhysicalDeviceMemoryProperties *props, uint32_t mask);

int granite_memory_type_host_visible(const VkPhysicalDeviceMemoryProperties *props, uint32_t type);

/* How the allocator treats a buffer's or an image's memory
 * (GRANITE_ALLOCATION_*). */
int granite_buffer_allocation_mode(int domain, VkBufferUsageFlags usage);
int granite_image_allocation_mode(VkImageUsageFlags usage);

/* Where a buffer goes when its domain's memory runs out: the scarce linked
 * domains fall back to host or device, the others nowhere (@domain). */
int granite_buffer_fallback_domain(int domain);

#ifdef __cplusplus
}
#endif

#endif
