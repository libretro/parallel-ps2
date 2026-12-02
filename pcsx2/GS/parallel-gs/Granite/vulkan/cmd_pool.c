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

#include <stddef.h>

#include "cmd_pool.h"

/* Granite's log (logging.hpp), the frontend's from any thread. */
void pgs_log(int level, const char *fmt, ...);

void granite_command_pool_init(granite_command_pool *p, VkDevice device, uint32_t queue_family_index,
                               PFN_vkCreateCommandPool create_command_pool,
                               PFN_vkDestroyCommandPool destroy_command_pool,
                               PFN_vkAllocateCommandBuffers allocate_command_buffers,
                               PFN_vkFreeCommandBuffers free_command_buffers,
                               PFN_vkResetCommandPool reset_command_pool,
                               PFN_vkTrimCommandPool trim_command_pool)
{
	VkCommandPoolCreateInfo info;
	p->device = device;
	p->allocate_command_buffers = allocate_command_buffers;
	p->free_command_buffers = free_command_buffers;
	p->reset_command_pool = reset_command_pool;
	p->trim_command_pool = trim_command_pool;
	p->destroy_command_pool = destroy_command_pool;
	p->pool = VK_NULL_HANDLE;
	p->count = 0;
	p->index = 0;
	if (queue_family_index == VK_QUEUE_FAMILY_IGNORED)
		return;
	info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	info.pNext = NULL;
	info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	info.queueFamilyIndex = queue_family_index;
	if (create_command_pool(device, &info, NULL, &p->pool) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to create command pool.\n");
		p->pool = VK_NULL_HANDLE;
	}
}

void granite_command_pool_deinit(granite_command_pool *p)
{
	if (p->pool == VK_NULL_HANDLE)
		return;
	if (p->count)
		p->free_command_buffers(p->device, p->pool, p->count, p->buffers);
	p->destroy_command_pool(p->device, p->pool, NULL);
	p->pool = VK_NULL_HANDLE;
	p->count = 0;
	p->index = 0;
}

void granite_command_pool_begin(granite_command_pool *p)
{
	if (p->pool == VK_NULL_HANDLE)
		return;
	if (p->index > 0)
		p->reset_command_pool(p->device, p->pool, 0);
	p->index = 0;
}

void granite_command_pool_trim(granite_command_pool *p)
{
	if (p->pool == VK_NULL_HANDLE)
		return;
	p->reset_command_pool(p->device, p->pool, VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT);
	if (p->count)
		p->free_command_buffers(p->device, p->pool, p->count, p->buffers);
	p->count = 0;
	p->index = 0;
	p->trim_command_pool(p->device, p->pool, 0);
}

VkCommandBuffer granite_command_pool_request(granite_command_pool *p)
{
	VkCommandBufferAllocateInfo info;
	VkCommandBuffer cmd = VK_NULL_HANDLE;

	if (p->pool == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;
	if (p->index < p->count)
		return p->buffers[p->index++];

	info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	info.pNext = NULL;
	info.commandPool = p->pool;
	info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	info.commandBufferCount = 1;
	if (p->allocate_command_buffers(p->device, &info, &cmd) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to allocate a command buffer.\n");
		return VK_NULL_HANDLE;
	}
	if (p->count < GRANITE_COMMAND_POOL_ROOM)
		p->buffers[p->count++] = cmd;
	else if (p->index == GRANITE_COMMAND_POOL_ROOM)
		pgs_log(3, "More than %u command buffers in one frame on one thread; the rest are not kept.\n",
		        (unsigned)GRANITE_COMMAND_POOL_ROOM);
	p->index++;
	return cmd;
}
