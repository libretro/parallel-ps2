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

/* The instance and the GPU (instance_setup.h). */

#include <string.h>

#include "instance_setup.h"

void pgs_log(int level, const char *fmt, ...);

uint32_t granite_instance_api_version(uint32_t app_version, uint32_t loader_version)
{
	uint32_t version = app_version > VK_API_VERSION_1_1 ? app_version : VK_API_VERSION_1_1;
	const uint32_t reach = loader_version < VK_API_VERSION_1_4 ? loader_version : VK_API_VERSION_1_4;
	return version > reach ? version : reach;
}

static int granite_instance_has(const VkExtensionProperties *available, uint32_t num_available, const char *name)
{
	uint32_t i;
	for (i = 0; i < num_available; i++)
		if (strcmp(available[i].extensionName, name) == 0)
			return 1;
	return 0;
}

uint32_t granite_instance_extensions(const VkExtensionProperties *available, uint32_t num_available,
	const char **names, VkInstanceCreateFlags *flags)
{
	uint32_t count = 0;
	if (granite_instance_has(available, num_available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
		names[count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	if (granite_instance_has(available, num_available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
	{
		/* To use a driver with VK_KHR_portability_subset its extension
		 * would be needed as well, but it is provisional and not safe to
		 * ship; only the validation layers are likely to complain. */
		*flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
		names[count++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
	}
	return count;
}

unsigned granite_gpu_score(const VkPhysicalDeviceProperties *props)
{
	if (props->apiVersion < VK_API_VERSION_1_1)
		return 0;
	switch (props->deviceType)
	{
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
		return 3;
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
		return 2;
	case VK_PHYSICAL_DEVICE_TYPE_CPU:
		return 1;
	default:
		return 0;
	}
}

int granite_gpu_suitable(const VkPhysicalDeviceProperties *props, const VkQueueFamilyProperties *families,
	uint32_t num_families, const VkBool32 *present)
{
	uint32_t i;
	if (props->limits.maxUniformBufferRange < 64 * 1024)
	{
		pgs_log(2, "Device does not support 64 KiB UBOs. Must be *ancient* mobile driver.\n");
		return 0;
	}
	if (props->apiVersion < VK_API_VERSION_1_1)
	{
		pgs_log(2, "Device does not support Vulkan 1.1. Skipping.\n");
		return 0;
	}
	for (i = 0; i < num_families; i++)
		if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && present[i])
			return 1;
	return 0;
}

int granite_gpu_pick(const unsigned *scores, const int *suitable, uint32_t count)
{
	unsigned best = 0;
	int pick = -1;
	uint32_t i;
	/* from the last to the first, an equal score taking over: the
	 * earliest of equals */
	for (i = count; i; i--)
		if (scores[i - 1] >= best && suitable[i - 1])
		{
			best = scores[i - 1];
			pick = (int)(i - 1);
		}
	return pick;
}
