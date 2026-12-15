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

#ifndef GRANITE_DEVICE_FEATURES_H
#define GRANITE_DEVICE_FEATURES_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* What the device is made with, and what it reports (device_features.c):
 * the device extensions paraLLEl-GS enables, the feature structs it
 * queries and enables (a Vulkan 1.1 or 1.2 device's extension structs
 * promoted into the core ones, where the renderer looks), and the
 * properties it reads. */

typedef struct granite_device_features
{
	int exposes_mesh_shader;
	int supports_memory_budget;
	int supports_format_feature_flags2;
	int supports_tooling_info;

	VkPhysicalDeviceFeatures enabled_features;

	VkPhysicalDeviceVulkan11Features vk11_features;
	VkPhysicalDeviceVulkan12Features vk12_features;
	VkPhysicalDeviceVulkan13Features vk13_features;
	VkPhysicalDeviceVulkan14Features vk14_features;
	VkPhysicalDeviceVulkan11Properties vk11_props;
	VkPhysicalDeviceVulkan12Properties vk12_props;
	VkPhysicalDeviceVulkan13Properties vk13_props;

	/* EXT */
	VkPhysicalDeviceMemoryPriorityFeaturesEXT memory_priority_features;
	VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable_device_local_memory_features;

	/* Vendor */
	VkPhysicalDeviceDescriptorPoolOverallocationFeaturesNV descriptor_pool_overallocation_features;

	/* On a Vulkan 1.1 device, the extensions behind what paraLLEl-GS
	 * needs of 1.2, promoted into vk11_features and vk12_features. */
	VkPhysicalDevice16BitStorageFeatures storage_16bit_features;
	VkPhysicalDevice8BitStorageFeatures storage_8bit_features;
	VkPhysicalDeviceDescriptorIndexingFeatures descriptor_indexing_features;
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline_semaphore_features;
	VkPhysicalDeviceBufferDeviceAddressFeatures buffer_device_address_features;
	VkPhysicalDeviceScalarBlockLayoutFeatures scalar_block_layout_features;

	/* Fallback feature structs (Vulkan 1.3) */
	VkPhysicalDeviceSubgroupSizeControlFeatures subgroup_size_control_features;
	VkPhysicalDeviceSynchronization2Features sync2_features;

	VkDriverId driver_id;

	uint32_t instance_api_core_version;
	uint32_t device_api_core_version;
} granite_device_features;

#define GRANITE_MAX_DEVICE_EXTENSIONS 16

/* The extensions chosen, and which of those not enabled the device has. */
typedef struct granite_device_extensions
{
	const char *names[GRANITE_MAX_DEVICE_EXTENSIONS];
	uint32_t count;
	int push_descriptor;
	int has_descriptor_indexing;
	int has_driver_properties;
	int has_subgroup_size_control;
} granite_device_extensions;

/* What the properties are queried into. */
typedef struct granite_device_properties_query
{
	VkPhysicalDeviceProperties2 props;
	VkPhysicalDeviceSubgroupSizeControlProperties size_control;
	VkPhysicalDeviceSubgroupProperties subgroup;
	VkPhysicalDeviceDriverProperties driver;
} granite_device_properties_query;

#ifdef __cplusplus
extern "C" {
#endif

/* Nothing yet: every struct zero, the API versions 1.1. */
void granite_device_features_init(granite_device_features *ext);

/* The extensions to enable, from the @num_available the device has, and
 * @pdf2's chain through @ext's feature structs for
 * vkGetPhysicalDeviceFeatures2. 0 when the device lacks one paraLLEl-GS
 * cannot do without (create_renderpass2 on 1.1, synchronization2 before
 * 1.3). */
int granite_device_features_chain(granite_device_features *ext, VkPhysicalDeviceFeatures2 *pdf2,
	const VkExtensionProperties *available, uint32_t num_available, granite_device_extensions *enabled);

/* After vkGetPhysicalDeviceFeatures2: the extension structs promoted into
 * the core ones, what paraLLEl-GS never uses turned off, and the core
 * features it does use left on, in @pdf2 and @ext. */
void granite_device_features_settle(granite_device_features *ext, VkPhysicalDeviceFeatures2 *pdf2,
	const granite_device_extensions *enabled);

/* @query's chain for vkGetPhysicalDeviceProperties2. */
void granite_device_properties_chain(granite_device_features *ext, granite_device_properties_query *query,
	const granite_device_extensions *enabled);

/* After vkGetPhysicalDeviceProperties2: a 1.1 or 1.2 device's properties
 * promoted into the core structs, and the driver's ID. */
void granite_device_properties_settle(granite_device_features *ext, const granite_device_properties_query *query);

#ifdef __cplusplus
}
#endif

#endif
