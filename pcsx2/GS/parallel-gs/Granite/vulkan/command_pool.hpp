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

#pragma once

#include "cmd_pool.h"

namespace Vulkan
{
class Device;

/* cmd_pool.h, set up for a device and let go with it. */
class CommandPool : granite_command_pool
{
public:
	CommandPool(Device *device, uint32_t queue_family_index);
	~CommandPool()
	{
		granite_command_pool_deinit(this);
	}

	CommandPool(CommandPool &&other) noexcept
	    : granite_command_pool(other)
	{
		other.pool = VK_NULL_HANDLE;
		other.count = 0;
		other.index = 0;
	}
	CommandPool &operator=(CommandPool &&) = delete;
	CommandPool(const CommandPool &) = delete;
	void operator=(const CommandPool &) = delete;

	void begin()
	{
		granite_command_pool_begin(this);
	}
	void trim()
	{
		granite_command_pool_trim(this);
	}
	VkCommandBuffer request_command_buffer()
	{
		return granite_command_pool_request(this);
	}
};
}
