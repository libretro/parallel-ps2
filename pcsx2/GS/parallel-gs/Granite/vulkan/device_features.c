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

/* The device's extensions, features and properties (device_features.h). */

#include <string.h>

#include "device_features.h"

void pgs_log(int level, const char *fmt, ...);

void granite_device_features_init(granite_device_features *ext)
{
	memset(ext, 0, sizeof(*ext));
	ext->instance_api_core_version = VK_API_VERSION_1_1;
	ext->device_api_core_version = VK_API_VERSION_1_1;
}

static int granite_has_extension(const VkExtensionProperties *available, uint32_t num_available, const char *name)
{
	uint32_t i;
	for (i = 0; i < num_available; i++)
		if (strcmp(available[i].extensionName, name) == 0)
			return 1;
	return 0;
}

static void granite_enable_extension(granite_device_extensions *enabled, const char *name)
{
	if (enabled->count < GRANITE_MAX_DEVICE_EXTENSIONS)
		enabled->names[enabled->count++] = name;
}

/* @s zeroed, typed @type and linked at the end of the chain */
static void granite_chain_add(VkBaseOutStructure ***tail, void *s, size_t size, VkStructureType type)
{
	VkBaseOutStructure *out = (VkBaseOutStructure *)s;
	memset(out, 0, size);
	out->sType = type;
	**tail = out;
	*tail = &out->pNext;
}

#define GRANITE_CHAIN(tail, s, type) granite_chain_add(tail, &(s), sizeof(s), VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ ## type)

int granite_device_features_chain(granite_device_features *ext, VkPhysicalDeviceFeatures2 *pdf2,
	const VkExtensionProperties *available, uint32_t num_available, granite_device_extensions *enabled)
{
	VkBaseOutStructure **tail;
	const uint32_t version = ext->device_api_core_version;
#define GRANITE_HAS(name) granite_has_extension(available, num_available, name)

	memset(enabled, 0, sizeof(*enabled));
	enabled->has_descriptor_indexing = GRANITE_HAS(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
	enabled->has_driver_properties = GRANITE_HAS(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
	enabled->has_subgroup_size_control = GRANITE_HAS(VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);

	if (version < VK_API_VERSION_1_2)
	{
		if (!GRANITE_HAS(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME))
		{
			pgs_log(3, "VK_KHR_create_renderpass2 is not supported.\n");
			return 0;
		}
		granite_enable_extension(enabled, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME);
	}

	/* Physical device functionality. */
	ext->supports_format_feature_flags2 = version >= VK_API_VERSION_1_3 ||
	                                      GRANITE_HAS(VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME);
	if (GRANITE_HAS(VK_EXT_TOOLING_INFO_EXTENSION_NAME))
		ext->supports_tooling_info = 1;

	memset(pdf2, 0, sizeof(*pdf2));
	pdf2->sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	tail = (VkBaseOutStructure **)&pdf2->pNext;

	if (version >= VK_API_VERSION_1_2)
	{
		GRANITE_CHAIN(&tail, ext->vk11_features, VULKAN_1_1_FEATURES);
		GRANITE_CHAIN(&tail, ext->vk12_features, VULKAN_1_2_FEATURES);
	}
	else
	{
		GRANITE_CHAIN(&tail, ext->storage_16bit_features, 16BIT_STORAGE_FEATURES);
		if (GRANITE_HAS(VK_KHR_8BIT_STORAGE_EXTENSION_NAME))
		{
			GRANITE_CHAIN(&tail, ext->storage_8bit_features, 8BIT_STORAGE_FEATURES);
			granite_enable_extension(enabled, VK_KHR_8BIT_STORAGE_EXTENSION_NAME);
		}
		if (enabled->has_descriptor_indexing)
		{
			GRANITE_CHAIN(&tail, ext->descriptor_indexing_features, DESCRIPTOR_INDEXING_FEATURES);
			granite_enable_extension(enabled, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
		}
		if (GRANITE_HAS(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
		{
			GRANITE_CHAIN(&tail, ext->timeline_semaphore_features, TIMELINE_SEMAPHORE_FEATURES);
			granite_enable_extension(enabled, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
		}
		if (GRANITE_HAS(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))
		{
			GRANITE_CHAIN(&tail, ext->buffer_device_address_features, BUFFER_DEVICE_ADDRESS_FEATURES);
			granite_enable_extension(enabled, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
		}
		if (GRANITE_HAS(VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME))
		{
			GRANITE_CHAIN(&tail, ext->scalar_block_layout_features, SCALAR_BLOCK_LAYOUT_FEATURES);
			granite_enable_extension(enabled, VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME);
		}
	}

	if (version >= VK_API_VERSION_1_3)
		GRANITE_CHAIN(&tail, ext->vk13_features, VULKAN_1_3_FEATURES);
	else
	{
		if (enabled->has_subgroup_size_control)
		{
			GRANITE_CHAIN(&tail, ext->subgroup_size_control_features, SUBGROUP_SIZE_CONTROL_FEATURES_EXT);
			granite_enable_extension(enabled, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME);
		}
		if (GRANITE_HAS(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))
		{
			GRANITE_CHAIN(&tail, ext->sync2_features, SYNCHRONIZATION_2_FEATURES_KHR);
			granite_enable_extension(enabled, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		}
		else
		{
			pgs_log(3, "KHR_synchronization2 is not supported. This is a hard requirement for Granite.\n");
			return 0;
		}
	}

	if (version >= VK_API_VERSION_1_4)
		GRANITE_CHAIN(&tail, ext->vk14_features, VULKAN_1_4_FEATURES);
	else if (GRANITE_HAS(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME))
	{
		granite_enable_extension(enabled, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
		enabled->push_descriptor = 1;
	}

	if (GRANITE_HAS(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME))
	{
		granite_enable_extension(enabled, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
		GRANITE_CHAIN(&tail, ext->memory_priority_features, MEMORY_PRIORITY_FEATURES_EXT);
	}
	if (GRANITE_HAS(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
	{
		granite_enable_extension(enabled, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
		ext->supports_memory_budget = 1;
	}
	if (GRANITE_HAS(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME))
	{
		granite_enable_extension(enabled, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
		GRANITE_CHAIN(&tail, ext->pageable_device_local_memory_features, PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT);
	}
	if (GRANITE_HAS(VK_NV_DESCRIPTOR_POOL_OVERALLOCATION_EXTENSION_NAME))
	{
		granite_enable_extension(enabled, VK_NV_DESCRIPTOR_POOL_OVERALLOCATION_EXTENSION_NAME);
		GRANITE_CHAIN(&tail, ext->descriptor_pool_overallocation_features, DESCRIPTOR_POOL_OVERALLOCATION_FEATURES_NV);
	}

	/* Looked for and never enabled: the NVIDIA pipeline cache control
	 * workaround in Device::init_workarounds keys on it. */
	ext->exposes_mesh_shader = GRANITE_HAS(VK_EXT_MESH_SHADER_EXTENSION_NAME);
	return 1;
#undef GRANITE_HAS
}

void granite_device_features_settle(granite_device_features *ext, VkPhysicalDeviceFeatures2 *pdf2,
	const granite_device_extensions *enabled)
{
	const VkPhysicalDeviceFeatures *have = &pdf2->features;
	VkPhysicalDeviceFeatures use;

	/* Promote the 1.1 device's extension features to the 1.2 structs,
	 * where the renderer looks. */
	if (ext->device_api_core_version < VK_API_VERSION_1_2)
	{
		ext->vk11_features.storageBuffer16BitAccess = ext->storage_16bit_features.storageBuffer16BitAccess;
		ext->vk12_features.storageBuffer8BitAccess = ext->storage_8bit_features.storageBuffer8BitAccess;
		ext->vk12_features.descriptorIndexing = enabled->has_descriptor_indexing &&
		                                        ext->descriptor_indexing_features.runtimeDescriptorArray;
		ext->vk12_features.timelineSemaphore = ext->timeline_semaphore_features.timelineSemaphore;
		ext->vk12_features.bufferDeviceAddress = ext->buffer_device_address_features.bufferDeviceAddress;
		ext->vk12_features.scalarBlockLayout = ext->scalar_block_layout_features.scalarBlockLayout;
		ext->buffer_device_address_features.bufferDeviceAddressCaptureReplay = VK_FALSE;
		ext->buffer_device_address_features.bufferDeviceAddressMultiDevice = VK_FALSE;
	}

	/* Promote fallback features to core structs. */
	if (ext->subgroup_size_control_features.computeFullSubgroups)
		ext->vk13_features.computeFullSubgroups = VK_TRUE;
	if (ext->subgroup_size_control_features.subgroupSizeControl)
		ext->vk13_features.subgroupSizeControl = VK_TRUE;
	if (ext->sync2_features.synchronization2)
		ext->vk13_features.synchronization2 = VK_TRUE;
	if (enabled->push_descriptor)
		ext->vk14_features.pushDescriptor = VK_TRUE;

	ext->vk11_features.multiviewGeometryShader = VK_FALSE;
	ext->vk11_features.multiviewTessellationShader = VK_FALSE;
	ext->vk11_features.protectedMemory = VK_FALSE;
	ext->vk11_features.variablePointers = VK_FALSE;
	ext->vk11_features.variablePointersStorageBuffer = VK_FALSE;

	ext->vk12_features.bufferDeviceAddressCaptureReplay = VK_FALSE;
	ext->vk12_features.bufferDeviceAddressMultiDevice = VK_FALSE;
	ext->vk12_features.imagelessFramebuffer = VK_FALSE;

	ext->vk13_features.descriptorBindingInlineUniformBlockUpdateAfterBind = VK_FALSE;
	ext->vk13_features.inlineUniformBlock = VK_FALSE;
	ext->vk13_features.privateData = VK_FALSE;

	/* Might be relevant when we move fully to 1.4. */
	ext->vk14_features.dynamicRenderingLocalRead = VK_FALSE;
	ext->vk14_features.globalPriorityQuery = VK_FALSE;
	ext->vk14_features.pipelineProtectedAccess = VK_FALSE;
	ext->vk14_features.pipelineRobustness = VK_FALSE;
	ext->vk14_features.vertexAttributeInstanceRateDivisor = VK_FALSE;
	ext->vk14_features.vertexAttributeInstanceRateZeroDivisor = VK_FALSE;
	ext->vk14_features.stippledBresenhamLines = VK_FALSE;
	ext->vk14_features.stippledRectangularLines = VK_FALSE;
	ext->vk14_features.stippledSmoothLines = VK_FALSE;
	ext->vk14_features.rectangularLines = VK_FALSE;
	ext->vk14_features.smoothLines = VK_FALSE;
	ext->vk14_features.bresenhamLines = VK_FALSE;

	/* The core features paraLLEl-GS's shaders and samplers use. */
	memset(&use, 0, sizeof(use));
#define GRANITE_USE(f) if (have->f) use.f = VK_TRUE
	GRANITE_USE(vertexPipelineStoresAndAtomics);
	GRANITE_USE(fragmentStoresAndAtomics);
	GRANITE_USE(shaderStorageImageExtendedFormats);
	GRANITE_USE(shaderStorageImageMultisample);
	GRANITE_USE(shaderInt16);
	GRANITE_USE(shaderInt64);
	GRANITE_USE(shaderStorageImageWriteWithoutFormat);
	GRANITE_USE(shaderStorageImageReadWithoutFormat);
	GRANITE_USE(shaderSampledImageArrayDynamicIndexing);
	GRANITE_USE(shaderUniformBufferArrayDynamicIndexing);
	GRANITE_USE(shaderStorageBufferArrayDynamicIndexing);
	GRANITE_USE(shaderStorageImageArrayDynamicIndexing);
	GRANITE_USE(shaderImageGatherExtended);
#undef GRANITE_USE
	pdf2->features = use;
	ext->enabled_features = use;
}

void granite_device_properties_chain(granite_device_features *ext, granite_device_properties_query *query,
	const granite_device_extensions *enabled)
{
	VkBaseOutStructure **tail;
	memset(query, 0, sizeof(*query));
	query->props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	tail = (VkBaseOutStructure **)&query->props.pNext;
	if (ext->device_api_core_version >= VK_API_VERSION_1_2)
	{
		GRANITE_CHAIN(&tail, ext->vk11_props, VULKAN_1_1_PROPERTIES);
		GRANITE_CHAIN(&tail, ext->vk12_props, VULKAN_1_2_PROPERTIES);
	}
	else
	{
		GRANITE_CHAIN(&tail, query->subgroup, SUBGROUP_PROPERTIES);
		if (enabled->has_driver_properties)
			GRANITE_CHAIN(&tail, query->driver, DRIVER_PROPERTIES);
	}
	if (ext->device_api_core_version >= VK_API_VERSION_1_3)
		GRANITE_CHAIN(&tail, ext->vk13_props, VULKAN_1_3_PROPERTIES);
	else if (enabled->has_subgroup_size_control)
		GRANITE_CHAIN(&tail, query->size_control, SUBGROUP_SIZE_CONTROL_PROPERTIES);
}

void granite_device_properties_settle(granite_device_features *ext, const granite_device_properties_query *query)
{
	if (ext->device_api_core_version < VK_API_VERSION_1_2)
	{
		ext->vk11_props.subgroupSize = query->subgroup.subgroupSize;
		ext->vk11_props.subgroupSupportedStages = query->subgroup.supportedStages;
		ext->vk11_props.subgroupSupportedOperations = query->subgroup.supportedOperations;
		ext->vk11_props.subgroupQuadOperationsInAllStages = query->subgroup.quadOperationsInAllStages;
		ext->vk12_props.driverID = query->driver.driverID;
	}
	ext->driver_id = ext->vk12_props.driverID;
	if (ext->device_api_core_version < VK_API_VERSION_1_3)
	{
		ext->vk13_props.minSubgroupSize = query->size_control.minSubgroupSize;
		ext->vk13_props.maxSubgroupSize = query->size_control.maxSubgroupSize;
		ext->vk13_props.requiredSubgroupSizeStages = query->size_control.requiredSubgroupSizeStages;
		ext->vk13_props.maxComputeWorkgroupSubgroups = query->size_control.maxComputeWorkgroupSubgroups;
	}
}
