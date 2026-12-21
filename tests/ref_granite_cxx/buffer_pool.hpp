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
#include "../ref_pgs_cxx/intrusive.hpp"
#include "buffer_pool.h"

/* The device's upload blocks: buffer_pool.c decides which block a
 * request gets and which are kept, and carves them; buffer_block.c gives
 * them out and back. A BufferBlockAllocation holds a reference to its
 * block's buffer, for a caller that keeps it past its command buffer. */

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

}
