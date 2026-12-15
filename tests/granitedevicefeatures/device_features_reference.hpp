/* Generated from git (context.hpp and context.cpp before the device's
 * extensions and features moved to device_features.c): DeviceFeatures as
 * it was, and Context::create_device's extension choice, feature and
 * property queries and their promotion, as they were, over a stand-in GPU
 * whose queries the test answers. Regenerate rather than edit. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include <algorithm>
#include "vulkan_headers.hpp"

namespace Old
{
#undef LOGE
#undef LOGI
#define LOGE(...) ((void)0)
#define LOGI(...) ((void)0)
struct DeviceFeatures
{
	bool exposes_mesh_shader = false;
	bool supports_memory_budget = false;
	bool supports_format_feature_flags2 = false;
	bool supports_tooling_info = false;

	VkPhysicalDeviceFeatures enabled_features = {};

	VkPhysicalDeviceVulkan11Features vk11_features = {};
	VkPhysicalDeviceVulkan12Features vk12_features = {};
	VkPhysicalDeviceVulkan13Features vk13_features = {};
	VkPhysicalDeviceVulkan14Features vk14_features = {};
	VkPhysicalDeviceVulkan11Properties vk11_props = {};
	VkPhysicalDeviceVulkan12Properties vk12_props = {};
	VkPhysicalDeviceVulkan13Properties vk13_props = {};

	// EXT
	VkPhysicalDeviceMemoryPriorityFeaturesEXT memory_priority_features = {};
	VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable_device_local_memory_features = {};

	// Vendor
	VkPhysicalDeviceDescriptorPoolOverallocationFeaturesNV descriptor_pool_overallocation_features = {};

	/* On a Vulkan 1.1 device, the extensions behind what paraLLEl-GS
	 * needs of 1.2, promoted into vk11_features and vk12_features. */
	VkPhysicalDevice16BitStorageFeatures storage_16bit_features = {};
	VkPhysicalDevice8BitStorageFeatures storage_8bit_features = {};
	VkPhysicalDeviceDescriptorIndexingFeatures descriptor_indexing_features = {};
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline_semaphore_features = {};
	VkPhysicalDeviceBufferDeviceAddressFeatures buffer_device_address_features = {};
	VkPhysicalDeviceScalarBlockLayoutFeatures scalar_block_layout_features = {};

	// Fallback feature structs (Vulkan 1.3)
	VkPhysicalDeviceSubgroupSizeControlFeatures subgroup_size_control_features = {};
	VkPhysicalDeviceSynchronization2Features sync2_features = {};

	VkDriverId driver_id = {};

	// References Vulkan::Context.

	uint32_t instance_api_core_version = VK_API_VERSION_1_1;
	uint32_t device_api_core_version = VK_API_VERSION_1_1;
};

/* the test's answers to the queries */
extern void (*s_features2)(VkPhysicalDeviceFeatures2 *);
extern void (*s_properties2)(VkPhysicalDeviceProperties2 *);
static void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2 *f) { s_features2(f); }
static void vkGetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2 *p) { s_properties2(p); }

struct Result
{
	bool ok;
	std::vector<const char *> extensions;
};

static Result old_setup(DeviceFeatures &ext, VkPhysicalDeviceFeatures2 &pdf2,
                        const std::vector<VkExtensionProperties> &queried_extensions)
{
	Result r = {};
	VkPhysicalDevice gpu = VK_NULL_HANDLE;
	VkDeviceCreateInfo device_info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	using std::begin;
	using std::end;
	const auto has_extension = [&](const char *name) -> bool {
		auto itr = find_if(begin(queried_extensions), end(queried_extensions), [name](const VkExtensionProperties &e) -> bool {
			return strcmp(e.extensionName, name) == 0;
		});
		return itr != end(queried_extensions);
	};
	do
	{
	std::vector<const char *> enabled_extensions;

	if (ext.device_api_core_version < VK_API_VERSION_1_2)
	{
		if (!has_extension(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME))
		{
			LOGE("VK_KHR_create_renderpass2 is not supported.\n");
			{ r.ok = false; return r; }
		}
		enabled_extensions.push_back(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
	}

	// Physical device functionality.
	ext.supports_format_feature_flags2 = ext.device_api_core_version >= VK_API_VERSION_1_3 ||
	                                     has_extension(VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME);

	if (has_extension(VK_EXT_TOOLING_INFO_EXTENSION_NAME))
		ext.supports_tooling_info = true;

	pdf2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	auto **ppNext = reinterpret_cast<VkBaseOutStructure **>(&pdf2.pNext);

	const auto add_chain = [&](void *pnext, size_t size, VkStructureType type) {
		auto *sout = static_cast<VkBaseOutStructure *>(pnext);
		memset(sout, 0, size);
		sout->sType = type;
		*ppNext = sout;
		ppNext = &sout->pNext;
	};

#define ADD_CHAIN(s, type) add_chain(&(s), sizeof(s), VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ ## type)

	if (ext.device_api_core_version >= VK_API_VERSION_1_2)
	{
		ADD_CHAIN(ext.vk11_features, VULKAN_1_1_FEATURES);
		ADD_CHAIN(ext.vk12_features, VULKAN_1_2_FEATURES);
	}
	else
	{
		ADD_CHAIN(ext.storage_16bit_features, 16BIT_STORAGE_FEATURES);

		if (has_extension(VK_KHR_8BIT_STORAGE_EXTENSION_NAME))
		{
			ADD_CHAIN(ext.storage_8bit_features, 8BIT_STORAGE_FEATURES);
			enabled_extensions.push_back(VK_KHR_8BIT_STORAGE_EXTENSION_NAME);
		}

		if (has_extension(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME))
		{
			ADD_CHAIN(ext.descriptor_indexing_features, DESCRIPTOR_INDEXING_FEATURES);
			enabled_extensions.push_back(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
		}

		if (has_extension(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
		{
			ADD_CHAIN(ext.timeline_semaphore_features, TIMELINE_SEMAPHORE_FEATURES);
			enabled_extensions.push_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
		}

		if (has_extension(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))
		{
			ADD_CHAIN(ext.buffer_device_address_features, BUFFER_DEVICE_ADDRESS_FEATURES);
			enabled_extensions.push_back(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
		}

		if (has_extension(VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME))
		{
			ADD_CHAIN(ext.scalar_block_layout_features, SCALAR_BLOCK_LAYOUT_FEATURES);
			enabled_extensions.push_back(VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME);
		}
	}

	if (ext.device_api_core_version >= VK_API_VERSION_1_3)
	{
		ADD_CHAIN(ext.vk13_features, VULKAN_1_3_FEATURES);
	}
	else
	{
		if (has_extension(VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME))
		{
			ADD_CHAIN(ext.subgroup_size_control_features, SUBGROUP_SIZE_CONTROL_FEATURES_EXT);
			enabled_extensions.push_back(VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);
		}

		if (has_extension(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))
		{
			ADD_CHAIN(ext.sync2_features, SYNCHRONIZATION_2_FEATURES_KHR);
			enabled_extensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		}
		else
		{
			LOGE("KHR_synchronization2 is not supported. This is a hard requirement for Granite.\n");
			{ r.ok = false; return r; }
		}
	}

	bool supports_khr_push_descriptor = false;

	if (ext.device_api_core_version >= VK_API_VERSION_1_4)
	{
		ADD_CHAIN(ext.vk14_features, VULKAN_1_4_FEATURES);
	}
	else
	{
		if (has_extension(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME))
		{
			enabled_extensions.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
			supports_khr_push_descriptor = true;
		}
	}

	if (has_extension(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME))
	{
		enabled_extensions.push_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
		ADD_CHAIN(ext.memory_priority_features, MEMORY_PRIORITY_FEATURES_EXT);
	}

	if (has_extension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
	{
		enabled_extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
		ext.supports_memory_budget = true;
	}

	if (has_extension(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME))
	{
		enabled_extensions.push_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
		ADD_CHAIN(ext.pageable_device_local_memory_features, PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT);
	}

	if (has_extension(VK_NV_DESCRIPTOR_POOL_OVERALLOCATION_EXTENSION_NAME))
	{
		enabled_extensions.push_back(VK_NV_DESCRIPTOR_POOL_OVERALLOCATION_EXTENSION_NAME);
		ADD_CHAIN(ext.descriptor_pool_overallocation_features, DESCRIPTOR_POOL_OVERALLOCATION_FEATURES_NV);
	}

	/* Looked for and never enabled: the NVIDIA pipeline cache control
	 * workaround in Device::init_workarounds keys on it. */
	ext.exposes_mesh_shader = has_extension(VK_EXT_MESH_SHADER_EXTENSION_NAME);

	vkGetPhysicalDeviceFeatures2(gpu, &pdf2);

	/* Promote the 1.1 device's extension features to the 1.2 structs,
	 * where the renderer looks. */
	if (ext.device_api_core_version < VK_API_VERSION_1_2)
	{
		ext.vk11_features.storageBuffer16BitAccess = ext.storage_16bit_features.storageBuffer16BitAccess;
		ext.vk12_features.storageBuffer8BitAccess = ext.storage_8bit_features.storageBuffer8BitAccess;
		ext.vk12_features.descriptorIndexing = has_extension(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME) &&
		                                       ext.descriptor_indexing_features.runtimeDescriptorArray;
		ext.vk12_features.timelineSemaphore = ext.timeline_semaphore_features.timelineSemaphore;
		ext.vk12_features.bufferDeviceAddress = ext.buffer_device_address_features.bufferDeviceAddress;
		ext.vk12_features.scalarBlockLayout = ext.scalar_block_layout_features.scalarBlockLayout;
		ext.buffer_device_address_features.bufferDeviceAddressCaptureReplay = VK_FALSE;
		ext.buffer_device_address_features.bufferDeviceAddressMultiDevice = VK_FALSE;
	}

	// Promote fallback features to core structs.

	if (ext.subgroup_size_control_features.computeFullSubgroups)
		ext.vk13_features.computeFullSubgroups = VK_TRUE;
	if (ext.subgroup_size_control_features.subgroupSizeControl)
		ext.vk13_features.subgroupSizeControl = VK_TRUE;

	if (ext.sync2_features.synchronization2)
		ext.vk13_features.synchronization2 = VK_TRUE;

	if (supports_khr_push_descriptor)
		ext.vk14_features.pushDescriptor = VK_TRUE;
	///

	ext.vk11_features.multiviewGeometryShader = VK_FALSE;
	ext.vk11_features.multiviewTessellationShader = VK_FALSE;
	ext.vk11_features.protectedMemory = VK_FALSE;
	ext.vk11_features.variablePointers = VK_FALSE;
	ext.vk11_features.variablePointersStorageBuffer = VK_FALSE;

	ext.vk12_features.bufferDeviceAddressCaptureReplay = VK_FALSE;
	ext.vk12_features.bufferDeviceAddressMultiDevice = VK_FALSE;
	ext.vk12_features.imagelessFramebuffer = VK_FALSE;

	ext.vk13_features.descriptorBindingInlineUniformBlockUpdateAfterBind = VK_FALSE;
	ext.vk13_features.inlineUniformBlock = VK_FALSE;
	ext.vk13_features.privateData = VK_FALSE;

	// Might be relevant when we move fully to 1.4.
	ext.vk14_features.dynamicRenderingLocalRead = VK_FALSE;
	ext.vk14_features.globalPriorityQuery = VK_FALSE;
	ext.vk14_features.pipelineProtectedAccess = VK_FALSE;
	ext.vk14_features.pipelineRobustness = VK_FALSE;
	ext.vk14_features.vertexAttributeInstanceRateDivisor = VK_FALSE;
	ext.vk14_features.vertexAttributeInstanceRateZeroDivisor = VK_FALSE;
	ext.vk14_features.stippledBresenhamLines = VK_FALSE;
	ext.vk14_features.stippledRectangularLines = VK_FALSE;
	ext.vk14_features.stippledSmoothLines = VK_FALSE;
	ext.vk14_features.rectangularLines = VK_FALSE;
	ext.vk14_features.smoothLines = VK_FALSE;
	ext.vk14_features.bresenhamLines = VK_FALSE;

	/* The core features paraLLEl-GS's shaders and samplers use. */
	{
		VkPhysicalDeviceFeatures enabled_features = {};
		if (pdf2.features.vertexPipelineStoresAndAtomics)
			enabled_features.vertexPipelineStoresAndAtomics = VK_TRUE;
		if (pdf2.features.fragmentStoresAndAtomics)
			enabled_features.fragmentStoresAndAtomics = VK_TRUE;
		if (pdf2.features.shaderStorageImageExtendedFormats)
			enabled_features.shaderStorageImageExtendedFormats = VK_TRUE;
		if (pdf2.features.shaderStorageImageMultisample)
			enabled_features.shaderStorageImageMultisample = VK_TRUE;
		if (pdf2.features.shaderInt16)
			enabled_features.shaderInt16 = VK_TRUE;
		if (pdf2.features.shaderInt64)
			enabled_features.shaderInt64 = VK_TRUE;
		if (pdf2.features.shaderStorageImageWriteWithoutFormat)
			enabled_features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
		if (pdf2.features.shaderStorageImageReadWithoutFormat)
			enabled_features.shaderStorageImageReadWithoutFormat = VK_TRUE;

		if (pdf2.features.shaderSampledImageArrayDynamicIndexing)
			enabled_features.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
		if (pdf2.features.shaderUniformBufferArrayDynamicIndexing)
			enabled_features.shaderUniformBufferArrayDynamicIndexing = VK_TRUE;
		if (pdf2.features.shaderStorageBufferArrayDynamicIndexing)
			enabled_features.shaderStorageBufferArrayDynamicIndexing = VK_TRUE;
		if (pdf2.features.shaderStorageImageArrayDynamicIndexing)
			enabled_features.shaderStorageImageArrayDynamicIndexing = VK_TRUE;
		if (pdf2.features.shaderImageGatherExtended)
			enabled_features.shaderImageGatherExtended = VK_TRUE;


		pdf2.features = enabled_features;
		ext.enabled_features = enabled_features;
	}

	device_info.pNext = &pdf2;

	VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	VkPhysicalDeviceSubgroupSizeControlProperties size_control_props = {};
	VkPhysicalDeviceSubgroupProperties subgroup_properties = {};
	VkPhysicalDeviceDriverProperties driver_properties = {};

	ppNext = reinterpret_cast<VkBaseOutStructure **>(&props.pNext);
	if (ext.device_api_core_version >= VK_API_VERSION_1_2)
	{
		ADD_CHAIN(ext.vk11_props, VULKAN_1_1_PROPERTIES);
		ADD_CHAIN(ext.vk12_props, VULKAN_1_2_PROPERTIES);
	}
	else
	{
		ADD_CHAIN(subgroup_properties, SUBGROUP_PROPERTIES);
		if (has_extension(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME))
			ADD_CHAIN(driver_properties, DRIVER_PROPERTIES);
	}

	if (ext.device_api_core_version >= VK_API_VERSION_1_3)
		ADD_CHAIN(ext.vk13_props, VULKAN_1_3_PROPERTIES);
	else if (has_extension(VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME))
		ADD_CHAIN(size_control_props, SUBGROUP_SIZE_CONTROL_PROPERTIES);


	vkGetPhysicalDeviceProperties2(gpu, &props);

	if (ext.device_api_core_version < VK_API_VERSION_1_2)
	{
		ext.vk11_props.subgroupSize = subgroup_properties.subgroupSize;
		ext.vk11_props.subgroupSupportedStages = subgroup_properties.supportedStages;
		ext.vk11_props.subgroupSupportedOperations = subgroup_properties.supportedOperations;
		ext.vk11_props.subgroupQuadOperationsInAllStages = subgroup_properties.quadOperationsInAllStages;
		ext.vk12_props.driverID = driver_properties.driverID;
	}
	ext.driver_id = ext.vk12_props.driverID;

	if (ext.device_api_core_version < VK_API_VERSION_1_3)
	{
		ext.vk13_props.minSubgroupSize = size_control_props.minSubgroupSize;
		ext.vk13_props.maxSubgroupSize = size_control_props.maxSubgroupSize;
		ext.vk13_props.requiredSubgroupSizeStages = size_control_props.requiredSubgroupSizeStages;
		ext.vk13_props.maxComputeWorkgroupSubgroups = size_control_props.maxComputeWorkgroupSubgroups;
	}

	device_info.enabledExtensionCount = enabled_extensions.size();
	device_info.ppEnabledExtensionNames = enabled_extensions.empty() ? nullptr : enabled_extensions.data();
		r.extensions.assign(device_info.ppEnabledExtensionNames,
		                    device_info.ppEnabledExtensionNames + device_info.enabledExtensionCount);
		r.ok = true;
	} while (0);
	return r;
}
#undef LOGE
#undef LOGI
}
