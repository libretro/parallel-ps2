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

#include "intrusive.hpp"
#include "object_pool.hpp"
#include "intrusive_hash_map.hpp"
#include "insert_only_hash_map.hpp"
#include "vulkan_headers.hpp"

namespace Vulkan
{
using HandleCounter = Util::MultiThreadCounter;

template <typename T>
using VulkanObjectPool = Util::ThreadSafeObjectPool<T>;
template <typename T>
using VulkanCache = Util::InsertOnlyHashMap<T>;

class Device;

/* An object's number among all the device made, for the binder to tell
 * what is bound apart (Device::allocate_cookie, in device.cpp) */
class Cookie
{
public:
	Cookie(Device *device);

	uint64_t get_cookie() const
	{
		return cookie;
	}

private:
	uint64_t cookie;
};

template <typename T>
using HashedObject = Util::IntrusiveHashMapEnabled<T>;

enum QueueIndices
{
	QUEUE_INDEX_GRAPHICS,
	QUEUE_INDEX_TRANSFER,
	QUEUE_INDEX_COUNT
};

}
