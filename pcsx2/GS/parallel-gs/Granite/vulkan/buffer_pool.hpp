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

#include "buffer_create.h"
#include "vulkan_headers.h"
#include "intrusive.hpp"
#include "buffer_pool.h"

/* The device's upload blocks: buffer_pool.c decides which block a
 * request gets and which are kept, and carves them; a block holds its
 * buffer (the device makes and recycles them, device.cpp). */

namespace Vulkan
{
class Device;
typedef ::granite_buffer_handle Buffer; /* (buffer_create.h) */

struct BufferBlockAllocation
{
	uint8_t *host;
	Util::IntrusivePtr<Buffer> buffer;
	VkDeviceSize offset;
	VkDeviceSize padded_size;
};

class BufferBlock
{
public:
	BufferBlockAllocation allocate(VkDeviceSize allocate_size);
	bool is_mapped() const { return mapped != nullptr; }
	void unmap(Device &device);
	VkDeviceSize get_offset() const { return offset; }
	VkDeviceSize get_size() const { return size; }

private:
	friend class Device;
	Util::IntrusivePtr<Buffer> buffer;
	VkDeviceSize offset = 0;
	VkDeviceSize alignment = 0;
	VkDeviceSize size = 0;
	uint8_t *mapped = nullptr;
};
}
