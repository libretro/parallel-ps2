/* Generated from git (context.cpp before the queue plan moved to
 * queue_plan.c): Context::create_device's queue choice as it was, over
 * stand-ins for the GPU, the surface and the present query. Regenerate
 * rather than edit. */
#pragma once
#include <stdint.h>
#include <vector>
#include "vulkan_headers.hpp"

namespace Old
{
#undef LOGE
#define LOGE(...) ((void)0)
enum { QUEUE_INDEX_GRAPHICS, QUEUE_INDEX_TRANSFER, QUEUE_INDEX_COUNT };
namespace Util
{
template <typename T, size_t N = 8> using SmallVector = std::vector<T>;
}
static const VkBool32 *s_present;
static unsigned s_present_queries;
static VkResult vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice, uint32_t family, VkSurfaceKHR, VkBool32 *supported)
{
	s_present_queries++;
	*supported = s_present[family];
	return VK_SUCCESS;
}
struct QueueInfo { uint32_t family_indices[QUEUE_INDEX_COUNT]; };
struct Result
{
	bool ok;
	QueueInfo queue_info;
	uint32_t queue_indices[QUEUE_INDEX_COUNT];
	std::vector<VkDeviceQueueCreateInfo> infos;
	std::vector<std::vector<float>> priorities;
};
static Result old_plan(std::vector<VkQueueFamilyProperties2> queue_props, VkSurfaceKHR surface)
{
	Result r = {};
	VkPhysicalDevice gpu = VK_NULL_HANDLE;
	uint32_t queue_family_count = uint32_t(queue_props.size());
	QueueInfo &queue_info = r.queue_info;
	uint32_t (&queue_indices)[QUEUE_INDEX_COUNT] = r.queue_indices;
	do
	{
	Util::SmallVector<uint32_t> queue_offsets(queue_family_count);
	Util::SmallVector<Util::SmallVector<float, QUEUE_INDEX_COUNT>> queue_priorities(queue_family_count);
	/* (the properties are the caller's) */

	queue_info = {};

	const auto find_vacant_queue = [&](uint32_t &family, uint32_t &index,
	                                   VkQueueFlags required, VkQueueFlags ignore_flags,
	                                   float priority) -> bool {
		for (unsigned family_index = 0; family_index < queue_family_count; family_index++)
		{
			if ((queue_props[family_index].queueFamilyProperties.queueFlags & ignore_flags) != 0)
				continue;

			// A graphics queue candidate must support present for us to select it.
			if ((required & VK_QUEUE_GRAPHICS_BIT) != 0 && surface != VK_NULL_HANDLE)
			{
				VkBool32 supported = VK_FALSE;
				if (vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family_index, surface, &supported) != VK_SUCCESS || !supported)
					continue;
			}

			if (queue_props[family_index].queueFamilyProperties.queueCount &&
			    (queue_props[family_index].queueFamilyProperties.queueFlags & required) == required)
			{
				family = family_index;
				queue_props[family_index].queueFamilyProperties.queueCount--;
				index = queue_offsets[family_index]++;
				queue_priorities[family_index].push_back(priority);
				return true;
			}
		}

		return false;
	};

	if (!find_vacant_queue(queue_info.family_indices[QUEUE_INDEX_GRAPHICS],
	                       queue_indices[QUEUE_INDEX_GRAPHICS],
	                       VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, 0, 0.5f))
	{
		LOGE("Could not find suitable graphics queue.\n");
		{ r.ok = false; return r; }
	}

	/* Every pass runs on the graphics queue; uploads go to a second one:
	 * a transfer-only (DMA) family, else a compute family without
	 * graphics, else another graphics queue, else the graphics queue. */
	if (!find_vacant_queue(queue_info.family_indices[QUEUE_INDEX_TRANSFER], queue_indices[QUEUE_INDEX_TRANSFER],
	                       VK_QUEUE_TRANSFER_BIT, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, 0.5f) &&
	    !find_vacant_queue(queue_info.family_indices[QUEUE_INDEX_TRANSFER], queue_indices[QUEUE_INDEX_TRANSFER],
	                       VK_QUEUE_COMPUTE_BIT, VK_QUEUE_GRAPHICS_BIT, 0.5f) &&
	    !find_vacant_queue(queue_info.family_indices[QUEUE_INDEX_TRANSFER], queue_indices[QUEUE_INDEX_TRANSFER],
	                       VK_QUEUE_TRANSFER_BIT, 0, 0.5f))
	{
		queue_info.family_indices[QUEUE_INDEX_TRANSFER] = queue_info.family_indices[QUEUE_INDEX_GRAPHICS];
		queue_indices[QUEUE_INDEX_TRANSFER] = queue_indices[QUEUE_INDEX_GRAPHICS];
	}

	VkDeviceCreateInfo device_info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };

	Util::SmallVector<VkDeviceQueueCreateInfo> queue_infos;
	for (uint32_t family_index = 0; family_index < queue_family_count; family_index++)
	{
		if (queue_offsets[family_index] == 0)
			continue;

		VkDeviceQueueCreateInfo info = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
		info.queueFamilyIndex = family_index;
		info.queueCount = queue_offsets[family_index];
		info.pQueuePriorities = queue_priorities[family_index].data();
		queue_infos.push_back(info);
	}

	device_info.pQueueCreateInfos = queue_infos.data();
	device_info.queueCreateInfoCount = uint32_t(queue_infos.size());
		(void)device_info;
		r.infos = queue_infos;
		for (auto &info : r.infos)
			r.priorities.push_back(std::vector<float>(info.pQueuePriorities, info.pQueuePriorities + info.queueCount));
		r.ok = true;
	} while (0);
	return r;
}
#undef LOGE
}
