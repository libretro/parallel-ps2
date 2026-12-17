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


#ifndef GRANITE_LIMITS_H
#define GRANITE_LIMITS_H

/* Granite's fixed limits, one copy for the C and the C++ alike. */
#define GRANITE_NUM_DESCRIPTOR_SETS 4
#define GRANITE_NUM_BINDINGS 32
#define GRANITE_NUM_BINDINGS_BINDLESS_VARYING (16 * 1024)
#define GRANITE_NUM_ATTACHMENTS 8
#define GRANITE_PUSH_CONSTANT_SIZE 128
#define GRANITE_MAX_UBO_SIZE (64 * 1024)
#define GRANITE_NUM_USER_SPEC_CONSTANTS 8

#ifdef __cplusplus
namespace Vulkan
{
constexpr unsigned VULKAN_NUM_DESCRIPTOR_SETS = GRANITE_NUM_DESCRIPTOR_SETS;
constexpr unsigned VULKAN_NUM_BINDINGS = GRANITE_NUM_BINDINGS;
constexpr unsigned VULKAN_NUM_BINDINGS_BINDLESS_VARYING = GRANITE_NUM_BINDINGS_BINDLESS_VARYING;
constexpr unsigned VULKAN_NUM_ATTACHMENTS = GRANITE_NUM_ATTACHMENTS;
constexpr unsigned VULKAN_PUSH_CONSTANT_SIZE = GRANITE_PUSH_CONSTANT_SIZE;
constexpr unsigned VULKAN_MAX_UBO_SIZE = GRANITE_MAX_UBO_SIZE;
constexpr unsigned VULKAN_NUM_USER_SPEC_CONSTANTS = GRANITE_NUM_USER_SPEC_CONSTANTS;
}
#endif

#endif
