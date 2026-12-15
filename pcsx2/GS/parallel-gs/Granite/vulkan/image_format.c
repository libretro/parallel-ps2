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

/* Image formats (image_format.h). */

#include "image_format.h"

uint32_t granite_format_texel_size(VkFormat format)
{
	switch (format)
	{
	case VK_FORMAT_R8_UNORM:
	case VK_FORMAT_R8_UINT:
		return 1;
	case VK_FORMAT_R16_UINT:
	case VK_FORMAT_R16_SFLOAT:
	case VK_FORMAT_R8G8_UNORM:
		return 2;
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_B8G8R8A8_UNORM:
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R16G16_UINT:
		return 4;
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R16G16B16A16_UINT:
		return 8;
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SFLOAT:
		return 16;
	default:
		return 0;
	}
}

int granite_format_storage_without_format(VkFormat format)
{
	/* https://registry.khronos.org/vulkan/specs/1.2-extensions/html/vkspec.html#formats-without-shader-storage-format */
	switch (format)
	{
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_SNORM:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
	case VK_FORMAT_R32G32_SFLOAT:
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SINT:
	case VK_FORMAT_R32G32B32A32_SFLOAT:
	case VK_FORMAT_R16G16B16A16_UINT:
	case VK_FORMAT_R16G16B16A16_SINT:
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R16G16_SFLOAT:
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
	case VK_FORMAT_R16_SFLOAT:
	case VK_FORMAT_R16G16B16A16_UNORM:
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
	case VK_FORMAT_R16G16_UNORM:
	case VK_FORMAT_R8G8_UNORM:
	case VK_FORMAT_R16_UNORM:
	case VK_FORMAT_R8_UNORM:
	case VK_FORMAT_R16G16B16A16_SNORM:
	case VK_FORMAT_R16G16_SNORM:
	case VK_FORMAT_R8G8_SNORM:
	case VK_FORMAT_R16_SNORM:
	case VK_FORMAT_R8_SNORM:
	case VK_FORMAT_R16G16_SINT:
	case VK_FORMAT_R8G8_SINT:
	case VK_FORMAT_R16_SINT:
	case VK_FORMAT_R8_SINT:
	case VK_FORMAT_A2B10G10R10_UINT_PACK32:
	case VK_FORMAT_R16G16_UINT:
	case VK_FORMAT_R8G8_UINT:
	case VK_FORMAT_R16_UINT:
	case VK_FORMAT_R8_UINT:
		return 1;
	default:
		return 0;
	}
}

static VkFormatFeatureFlags2 granite_promote_storage(VkFormat format, VkFormatFeatureFlags2 supported,
	int read_without_format, int write_without_format)
{
	if ((supported & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) && granite_format_storage_without_format(format))
	{
		if (read_without_format)
			supported |= VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT;
		if (write_without_format)
			supported |= VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
	}
	return supported;
}

void granite_format_properties(PFN_vkGetPhysicalDeviceFormatProperties2 get_properties,
	VkPhysicalDevice gpu, int flags2, int read_without_format, int write_without_format,
	VkFormat format, VkFormatProperties3 *properties3)
{
	VkFormatProperties2 properties2;
	properties2.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
	properties2.formatProperties.linearTilingFeatures = 0;
	properties2.formatProperties.optimalTilingFeatures = 0;
	properties2.formatProperties.bufferFeatures = 0;

	if (flags2)
	{
		properties2.pNext = properties3;
		get_properties(gpu, format, &properties2);
		return;
	}

	/* skip properties3 and fill it in from the old features */
	properties2.pNext = properties3->pNext;
	get_properties(gpu, format, &properties2);
	properties3->optimalTilingFeatures = granite_promote_storage(format,
		properties2.formatProperties.optimalTilingFeatures, read_without_format, write_without_format);
	properties3->linearTilingFeatures = granite_promote_storage(format,
		properties2.formatProperties.linearTilingFeatures, read_without_format, write_without_format);
	properties3->bufferFeatures = properties2.formatProperties.bufferFeatures;
}
