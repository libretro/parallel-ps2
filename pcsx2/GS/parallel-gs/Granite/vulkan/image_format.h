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

#ifndef GRANITE_IMAGE_FORMAT_H
#define GRANITE_IMAGE_FORMAT_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* Image formats (image_format.c). Every image is colour: no depth or
 * stencil format is made. */

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes a texel of an uncompressed colour format takes; 0 for any other. */
uint32_t granite_format_texel_size(VkFormat format);

/* Whether a storage image of @format may be read and written without a
 * format in the shader (the Vulkan spec's list). */
int granite_format_storage_without_format(VkFormat format);

/* A format's features. Without VK_KHR_format_feature_flags2 (@flags2 0)
 * they are read the old way and storage images of the formats above are
 * promoted to read/write without a format where the device enabled that
 * (@read_without_format, @write_without_format). */
void granite_format_properties(PFN_vkGetPhysicalDeviceFormatProperties2 get_properties,
	VkPhysicalDevice gpu, int flags2, int read_without_format, int write_without_format,
	VkFormat format, VkFormatProperties3 *properties3);

#ifdef __cplusplus
}
#endif

#endif
