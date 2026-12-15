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

#define NOMINMAX
#include "thread_prims.hpp"
#include "context.hpp"
#include "queue_plan.h"
#include "device_features.h"
#include "instance_setup.h"

static_assert(GRANITE_QUEUE_COUNT == Vulkan::QUEUE_INDEX_COUNT &&
              GRANITE_QUEUE_GRAPHICS == Vulkan::QUEUE_INDEX_GRAPHICS &&
              GRANITE_QUEUE_TRANSFER == Vulkan::QUEUE_INDEX_TRANSFER, "queue_plan.h's queues are Granite's");
#include "limits.hpp"
#include "small_vector.hpp"
#include "bitops.hpp"
#include <vector>
#include <algorithm>
#include <string.h>


static_assert(Vulkan::VULKAN_MAX_UBO_SIZE == 64 * 1024, "instance_setup.c asks for 64 KiB uniform buffers");

namespace Vulkan
{
void Context::set_instance_factory(InstanceFactory *factory)
{
	instance_factory = factory;
}

void Context::set_device_factory(DeviceFactory *factory)
{
	device_factory = factory;
}

void Context::set_application_info(const VkApplicationInfo *app_info)
{
	user_application_info.copy_assign(app_info);
	VK_ASSERT(!app_info || app_info->apiVersion >= VK_API_VERSION_1_1);
}

CopiedApplicationInfo::CopiedApplicationInfo()
{
	set_default_app();
}

void CopiedApplicationInfo::set_default_app()
{
	engine.clear();
	application.clear();
	app = {
		VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr,
		"Granite", 0, "Granite", 0,
		VK_API_VERSION_1_1,
	};
}

void CopiedApplicationInfo::copy_assign(const VkApplicationInfo *info)
{
	if (info)
	{
		app = *info;

		if (info->pApplicationName)
		{
			application = info->pApplicationName;
			app.pApplicationName = application.c_str();
		}
		else
			application.clear();

		if (info->pEngineName)
		{
			engine = info->pEngineName;
			app.pEngineName = engine.c_str();
		}
		else
			engine.clear();
	}
	else
	{
		set_default_app();
	}
}

const VkApplicationInfo &CopiedApplicationInfo::get_application_info() const
{
	return app;
}

bool Context::init_instance()
{
	destroy_device();
	destroy_instance();

	owned_instance = !instance_factory || !instance_factory->factory_owns_created_instance();
	if (!create_instance())
	{
		destroy_instance();
		LOGE("Failed to create Vulkan instance.\n");
		return false;
	}

	return true;
}

bool Context::init_device(VkPhysicalDevice gpu_, VkSurfaceKHR surface_compat)
{
	owned_device = !device_factory || !device_factory->factory_owns_created_device();
	if (!create_device(gpu_, surface_compat))
	{
		destroy_device();
		LOGE("Failed to create Vulkan device.\n");
		return false;
	}

	return true;
}

/* Set by init_loader, which the renderer calls once as it makes its
 * device (GSRendererPGS), before any other thread can reach Vulkan. */
static bool loader_init_once;
static PFN_vkGetInstanceProcAddr instance_proc_addr;

PFN_vkGetInstanceProcAddr Context::get_instance_proc_addr()
{
	return instance_proc_addr;
}

bool Context::init_loader(PFN_vkGetInstanceProcAddr addr, bool force_reload)
{
	if (loader_init_once && !force_reload && !addr)
		return true;

	/* The frontend's, always: libretro's context negotiation hands it
	 * over with the instance it asks for. */
	if (!addr)
		return false;

	instance_proc_addr = addr;
	gs_vk_init(addr);
	loader_init_once = true;
	return true;
}

void Context::destroy_device()
{
	if (device != VK_NULL_HANDLE)
		device_table.vkDeviceWaitIdle(device);

	if (owned_device && device != VK_NULL_HANDLE)
	{
		device_table.vkDestroyDevice(device, nullptr);
		device = VK_NULL_HANDLE;
		owned_device = false;
	}
}

void Context::destroy_instance()
{

	if (owned_instance && instance != VK_NULL_HANDLE)
	{
		vkDestroyInstance(instance, nullptr);
		instance = VK_NULL_HANDLE;
		owned_instance = false;
	}
}

Context::Context()
{
	granite_device_features_init(&ext);
}

Context::~Context()
{
	destroy_device();
	destroy_instance();
}

const VkApplicationInfo &Context::get_application_info() const
{
	return user_application_info.get_application_info();
}


VkApplicationInfo Context::get_promoted_application_info() const
{
	auto app_info = get_application_info();
	uint32_t supported_instance_version = gs_vk_instance_version();

	app_info.apiVersion = granite_instance_api_version(app_info.apiVersion, supported_instance_version);

	return app_info;
}

bool Context::create_instance()
{
	VkInstanceCreateInfo info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	auto app_info = get_promoted_application_info();
	uint32_t supported_instance_version = gs_vk_instance_version();

	if (supported_instance_version < app_info.apiVersion)
	{
		LOGE("Vulkan loader does not support required Vulkan version.\n");
		return false;
	}

	info.pApplicationInfo = &app_info;

	std::vector<const char *> instance_layers;

	uint32_t ext_count = 0;
	vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr);
	std::vector<VkExtensionProperties> queried_extensions(ext_count);
	if (ext_count)
		vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, queried_extensions.data());

	uint32_t layer_count = 0;
	vkEnumerateInstanceLayerProperties(&layer_count, nullptr);
	std::vector<VkLayerProperties> queried_layers(layer_count);
	if (layer_count)
		vkEnumerateInstanceLayerProperties(&layer_count, queried_layers.data());

	LOGI("Layer count: %u\n", layer_count);
	for (auto &layer: queried_layers)
		LOGI("Found layer: %s.\n", layer.layerName);

	/* (instance_setup.c) */
	const char *instance_ext_names[GRANITE_MAX_INSTANCE_EXTENSIONS];
	info.enabledExtensionCount = granite_instance_extensions(queried_extensions.data(), ext_count, instance_ext_names,
	                                                         &info.flags);
	info.ppEnabledExtensionNames = info.enabledExtensionCount ? instance_ext_names : nullptr;
	info.enabledLayerCount = instance_layers.size();
	info.ppEnabledLayerNames = instance_layers.empty() ? nullptr : instance_layers.data();

	for (uint32_t i = 0; i < info.enabledExtensionCount; i++)
		LOGI("Enabling instance extension: %s.\n", info.ppEnabledExtensionNames[i]);

	// instance != VK_NULL_HANDLE here is deprecated and somewhat broken.
	// For libretro Vulkan context negotiation v1.
	if (instance == VK_NULL_HANDLE)
	{
		if (instance_factory)
		{
			instance = instance_factory->create_instance(&info);
			if (instance == VK_NULL_HANDLE)
				return false;
		}
		else if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS)
			return false;

		// If we have a pre-existing instance, we can only assume Vulkan 1.1 in legacy interface.
		ext.instance_api_core_version = app_info.apiVersion;
	}

	gs_vk_load_instance_functions(instance);


	return true;
}

QueueInfo::QueueInfo()
{
	for (auto &index : family_indices)
		index = VK_QUEUE_FAMILY_IGNORED;
}

bool Context::physical_device_supports_surface_and_profile(VkPhysicalDevice candidate_gpu, VkSurfaceKHR surface) const
{
	if (surface == VK_NULL_HANDLE)
		return true;

	/* (instance_setup.c, from the device's properties and which of its
	 * graphics families can present) */
	VkPhysicalDeviceProperties dev_props;
	vkGetPhysicalDeviceProperties(candidate_gpu, &dev_props);
	uint32_t family_count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(candidate_gpu, &family_count, nullptr);
	Util::SmallVector<VkQueueFamilyProperties> props(family_count);
	vkGetPhysicalDeviceQueueFamilyProperties(candidate_gpu, &family_count, props.data());
	Util::SmallVector<VkBool32> present(family_count);
	for (uint32_t i = 0; i < family_count; i++)
	{
		present[i] = VK_FALSE;
		if ((props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 &&
		    vkGetPhysicalDeviceSurfaceSupportKHR(candidate_gpu, i, surface, &present[i]) != VK_SUCCESS)
			present[i] = VK_FALSE;
	}
	return granite_gpu_suitable(&dev_props, props.data(), family_count, present.data()) != 0;
}

bool Context::create_device(VkPhysicalDevice gpu_, VkSurfaceKHR surface)
{
	gpu = gpu_;
	if (gpu == VK_NULL_HANDLE)
	{
		uint32_t gpu_count = 0;
		if (vkEnumeratePhysicalDevices(instance, &gpu_count, nullptr) != VK_SUCCESS)
			return false;

		if (gpu_count == 0)
			return false;

		std::vector<VkPhysicalDevice> gpus(gpu_count);
		if (vkEnumeratePhysicalDevices(instance, &gpu_count, gpus.data()) != VK_SUCCESS)
			return false;

		for (auto &g : gpus)
		{
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(g, &props);
			LOGI("Found Vulkan GPU: %s\n", props.deviceName);
			LOGI("    API: %u.%u.%u\n",
			     VK_VERSION_MAJOR(props.apiVersion),
			     VK_VERSION_MINOR(props.apiVersion),
			     VK_VERSION_PATCH(props.apiVersion));
			LOGI("    Driver: %u.%u.%u\n",
			     VK_VERSION_MAJOR(props.driverVersion),
			     VK_VERSION_MINOR(props.driverVersion),
			     VK_VERSION_PATCH(props.driverVersion));
		}

		/* The suitable one with the best score, the earliest of equals
		 * (instance_setup.c). */
		Util::SmallVector<unsigned> scores(gpu_count);
		Util::SmallVector<int> suitable(gpu_count);
		for (uint32_t i = 0; i < gpu_count; i++)
		{
			VkPhysicalDeviceProperties props = {};
			vkGetPhysicalDeviceProperties(gpus[i], &props);
			scores[i] = granite_gpu_score(&props);
			suitable[i] = physical_device_supports_surface_and_profile(gpus[i], surface);
		}
		const int pick = granite_gpu_pick(scores.data(), suitable.data(), gpu_count);
		if (pick >= 0)
			gpu = gpus[pick];

		if (gpu == VK_NULL_HANDLE)
		{
			LOGE("Found not GPU which supports surface.\n");
			return false;
		}
	}
	else if (!physical_device_supports_surface_and_profile(gpu, surface))
	{
		LOGE("Selected physical device does not support surface.\n");
		return false;
	}

	std::vector<VkExtensionProperties> queried_extensions;

	{
		uint32_t ext_count = 0;
		vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, nullptr);
		queried_extensions.resize(ext_count);
		if (ext_count)
			vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, queried_extensions.data());
	}


	vkGetPhysicalDeviceProperties(gpu, &gpu_props);
	// We can use core device functionality if enabled VkInstance apiVersion and physical device supports it.
	ext.device_api_core_version = std::min(ext.instance_api_core_version, gpu_props.apiVersion);

	LOGI("Using Vulkan GPU: %s\n", gpu_props.deviceName);

	if (ext.device_api_core_version < VK_API_VERSION_1_1)
	{
		LOGE("Found no Vulkan GPU which supports Vulkan 1.1.\n");
		return false;
	}

	vkGetPhysicalDeviceMemoryProperties(gpu, &mem_props);

	uint32_t queue_family_count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties2(gpu, &queue_family_count, nullptr);
	Util::SmallVector<VkQueueFamilyProperties2> queue_props(queue_family_count);

	for (uint32_t i = 0; i < queue_family_count; i++)
		queue_props[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;

	vkGetPhysicalDeviceQueueFamilyProperties2(gpu, &queue_family_count, queue_props.data());

	/* The queues: queue_plan.c, from which families can present. */
	Util::SmallVector<VkBool32> present(surface != VK_NULL_HANDLE ? queue_family_count : 0);
	for (uint32_t i = 0; i < present.size(); i++)
		if (vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, surface, &present[i]) != VK_SUCCESS)
			present[i] = VK_FALSE;
	Util::SmallVector<uint32_t> queue_offsets(queue_family_count);
	Util::SmallVector<float> queue_priorities(queue_family_count * GRANITE_QUEUE_COUNT);
	Util::SmallVector<VkDeviceQueueCreateInfo> queue_infos(queue_family_count);
	granite_queue_plan queue_plan;
	queue_info = {};
	if (!granite_queue_plan_make(&queue_plan, queue_props.data(), queue_family_count,
	                             surface != VK_NULL_HANDLE ? present.data() : nullptr, queue_offsets.data(),
	                             queue_priorities.data(), queue_infos.data()))
	{
		LOGE("Could not find suitable graphics queue.\n");
		return false;
	}
	uint32_t queue_indices[QUEUE_INDEX_COUNT];
	for (unsigned q = 0; q < QUEUE_INDEX_COUNT; q++)
	{
		queue_info.family_indices[q] = queue_plan.family[q];
		queue_indices[q] = queue_plan.index[q];
	}

	VkDeviceCreateInfo device_info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	device_info.pQueueCreateInfos = queue_infos.data();
	device_info.queueCreateInfoCount = queue_plan.num_infos;

	/* The extensions, features and properties: device_features.c. */
	granite_device_extensions enabled_extensions;
	if (!granite_device_features_chain(&ext, &pdf2, queried_extensions.data(), uint32_t(queried_extensions.size()),
	                                   &enabled_extensions))
		return false;
	vkGetPhysicalDeviceFeatures2(gpu, &pdf2);
	granite_device_features_settle(&ext, &pdf2, &enabled_extensions);
	device_info.pNext = &pdf2;

	granite_device_properties_query props;
	granite_device_properties_chain(&ext, &props, &enabled_extensions);
	vkGetPhysicalDeviceProperties2(gpu, &props.props);
	granite_device_properties_settle(&ext, &props);

	device_info.enabledExtensionCount = enabled_extensions.count;
	device_info.ppEnabledExtensionNames = enabled_extensions.count ? enabled_extensions.names : nullptr;

	for (uint32_t i = 0; i < device_info.enabledExtensionCount; i++)
		LOGI("Enabling device extension: %s.\n", device_info.ppEnabledExtensionNames[i]);

	{
		if (device_factory)
		{
			device = device_factory->create_device(gpu, &device_info);
			if (device == VK_NULL_HANDLE)
				return false;
		}
		else if (vkCreateDevice(gpu, &device_info, nullptr, &device) != VK_SUCCESS)
			return false;
	}


	gs_vk_load_device_table(&device_table, device);

	/* A core entry point past the device's version is the extension's. */
#define USE_KHR(n) device_table.vk##n = device_table.vk##n##KHR
	if (ext.device_api_core_version < VK_API_VERSION_1_2)
	{
		USE_KHR(CreateRenderPass2);
		USE_KHR(GetBufferDeviceAddress);
		USE_KHR(GetSemaphoreCounterValue);
		USE_KHR(WaitSemaphores);
	}
	if (ext.device_api_core_version < VK_API_VERSION_1_3)
	{
		USE_KHR(QueueSubmit2);
		USE_KHR(CmdPipelineBarrier2);
	}
	if (ext.device_api_core_version < VK_API_VERSION_1_4)
		USE_KHR(CmdPushDescriptorSetWithTemplate);
#undef USE_KHR

	for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
	{
		if (queue_info.family_indices[i] != VK_QUEUE_FAMILY_IGNORED)
		{
			queue_info.queues[i] = device_factory ?
				device_factory->get_queue(queue_info.family_indices[i], queue_indices[i]) : VK_NULL_HANDLE;

			if (!queue_info.queues[i])
			{
				device_table.vkGetDeviceQueue(device, queue_info.family_indices[i], queue_indices[i],
											  &queue_info.queues[i]);
			}

		}
		else
		{
			queue_info.queues[i] = VK_NULL_HANDLE;
		}
	}


	return true;
}

bool DeviceFactory::factory_owns_created_device()
{
	return false;
}

VkQueue DeviceFactory::get_queue(uint32_t, uint32_t)
{
	return VK_NULL_HANDLE;
}

bool InstanceFactory::factory_owns_created_instance()
{
	return false;
}

}
