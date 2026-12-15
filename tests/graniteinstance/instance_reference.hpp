/* Generated from git (context.cpp before the instance setup and GPU
 * choice moved to instance_setup.c): the API version promotion, the
 * instance extension choice, the GPU score, the surface check and the
 * GPU pick as they were, over stand-in GPUs the test describes.
 * Regenerate rather than edit. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include <algorithm>
#include "vulkan_headers.hpp"

namespace Old
{
#undef LOGE
#undef LOGW
#undef LOGI
#define LOGE(...) ((void)0)
#define LOGW(...) ((void)0)
#define LOGI(...) ((void)0)
enum { VULKAN_MAX_UBO_SIZE = 64 * 1024 };
namespace Util { template <typename T, size_t N = 8> using SmallVector = std::vector<T>; }
using std::begin;
using std::end;

/* the GPUs the test describes: a handle is an index into them */
struct FakeGpu
{
	VkPhysicalDeviceProperties props;
	std::vector<VkQueueFamilyProperties> families;
	std::vector<VkBool32> present;
};
extern std::vector<FakeGpu> s_gpus;
static size_t gpu_index(VkPhysicalDevice g) { return (size_t)(uintptr_t)g - 1; }
static void vkGetPhysicalDeviceProperties(VkPhysicalDevice g, VkPhysicalDeviceProperties *p) { *p = s_gpus[gpu_index(g)].props; }
static void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice g, uint32_t *count, VkQueueFamilyProperties *f)
{
	const FakeGpu &gpu = s_gpus[gpu_index(g)];
	if (f)
		memcpy(f, gpu.families.data(), *count * sizeof(*f));
	else
		*count = (uint32_t)gpu.families.size();
}
static VkResult vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice g, uint32_t i, VkSurfaceKHR, VkBool32 *s)
{
	*s = s_gpus[gpu_index(g)].present[i];
	return VK_SUCCESS;
}

static uint32_t old_api_version(uint32_t app_version, uint32_t supported_instance_version)
{
	VkApplicationInfo app_info = {};
	app_info.apiVersion = app_version;
	/* Vulkan 1.1 at least: what paraLLEl-GS needs of 1.2 (descriptor
	 * indexing, timeline semaphores, buffer device address, scalar
	 * layouts) a 1.1 device has from extensions. */
	app_info.apiVersion = std::max(VK_API_VERSION_1_1, app_info.apiVersion);

	// Target Vulkan 1.4 if available,
	// but the tooling ecosystem isn't quite ready for this yet, so stick to 1.3 for the time being.
	app_info.apiVersion = std::max(app_info.apiVersion, std::min(VK_API_VERSION_1_4, supported_instance_version));

	return app_info.apiVersion;
}

static std::vector<const char *> old_extensions(const std::vector<VkExtensionProperties> &queried_extensions,
                                                VkInstanceCreateFlags &flags)
{
	VkInstanceCreateInfo info = {};
	std::vector<const char *> instance_exts;
	const auto has_extension = [&](const char *name) -> bool {
		auto itr = find_if(begin(queried_extensions), end(queried_extensions), [name](const VkExtensionProperties &e) -> bool {
			return strcmp(e.extensionName, name) == 0;
		});
		return itr != end(queried_extensions);
	};

	if (has_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
	{
		instance_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	}


	if (has_extension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
	{
		// Permit MoltenVK (and other portability drivers) when enumerating drivers via the Vulkan loader.
		info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
		instance_exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);

		// To use drivers which support VK_KHR_portability_subset, we have to enable the portability_subset
		// extension as well, but since that's a provisional extension, it's not safe to ship that.
		// Just ignore this requirement, since only VVL is likely to complain here.
	}

	flags = info.flags;
	return instance_exts;
}

static unsigned device_score(VkPhysicalDevice &gpu)
{
	VkPhysicalDeviceProperties props = {};
	vkGetPhysicalDeviceProperties(gpu, &props);

	if (props.apiVersion < VK_API_VERSION_1_1)
		return 0;

	switch (props.deviceType)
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

static bool physical_device_supports_surface_and_profile(VkPhysicalDevice candidate_gpu, VkSurfaceKHR surface)
{

	if (surface == VK_NULL_HANDLE)
		return true;

	VkPhysicalDeviceProperties dev_props;
	vkGetPhysicalDeviceProperties(candidate_gpu, &dev_props);
	if (dev_props.limits.maxUniformBufferRange < VULKAN_MAX_UBO_SIZE)
	{
		LOGW("Device does not support 64 KiB UBOs. Must be *ancient* mobile driver.\n");
		return false;
	}

	if (dev_props.apiVersion < VK_API_VERSION_1_1)
	{
		LOGW("Device does not support Vulkan 1.1. Skipping.\n");
		return false;
	}

	uint32_t family_count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(candidate_gpu, &family_count, nullptr);
	Util::SmallVector<VkQueueFamilyProperties> props(family_count);
	vkGetPhysicalDeviceQueueFamilyProperties(candidate_gpu, &family_count, props.data());

	for (uint32_t i = 0; i < family_count; i++)
	{
		// A graphics queue candidate must support present for us to select it.
		if ((props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0)
		{
			VkBool32 supported = VK_FALSE;
			if (vkGetPhysicalDeviceSurfaceSupportKHR(candidate_gpu, i, surface, &supported) == VK_SUCCESS && supported)
				return true;
		}
	}

	return false;
}

static int old_pick(std::vector<VkPhysicalDevice> gpus, VkSurfaceKHR surface)
{
	VkPhysicalDevice gpu = VK_NULL_HANDLE;
	{
			unsigned max_score = 0;
			// Prefer earlier entries in list.
			for (size_t i = gpus.size(); i; i--)
			{
				unsigned score = device_score(gpus[i - 1]);
				if (score >= max_score && physical_device_supports_surface_and_profile(gpus[i - 1], surface))
				{
					max_score = score;
					gpu = gpus[i - 1];
				}
			}
		}
	for (size_t i = 0; i < gpus.size(); i++)
		if (gpus[i] == gpu)
			return (int)i;
	return -1;
}
#undef LOGE
#undef LOGW
#undef LOGI
}
