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

#include "../ref_pgs_cxx/intrusive.hpp"
#include "../ref_pgs_cxx/intrusive_hash_map.hpp"
#include "granite_limits.h"
#include "vulkan_headers.h"

namespace Vulkan
{
/* (what granite_limits.h held for C++) */
constexpr unsigned VULKAN_NUM_DESCRIPTOR_SETS = GRANITE_NUM_DESCRIPTOR_SETS;
constexpr unsigned VULKAN_NUM_BINDINGS = GRANITE_NUM_BINDINGS;
constexpr unsigned VULKAN_NUM_BINDINGS_BINDLESS_VARYING = GRANITE_NUM_BINDINGS_BINDLESS_VARYING;
constexpr unsigned VULKAN_NUM_ATTACHMENTS = GRANITE_NUM_ATTACHMENTS;
constexpr unsigned VULKAN_PUSH_CONSTANT_SIZE = GRANITE_PUSH_CONSTANT_SIZE;
constexpr unsigned VULKAN_MAX_UBO_SIZE = GRANITE_MAX_UBO_SIZE;
constexpr unsigned VULKAN_NUM_USER_SPEC_CONSTANTS = GRANITE_NUM_USER_SPEC_CONSTANTS;
using HandleCounter = Util::MultiThreadCounter;

enum QueueIndices
{
	QUEUE_INDEX_GRAPHICS,
	QUEUE_INDEX_TRANSFER,
	QUEUE_INDEX_COUNT
};

}
