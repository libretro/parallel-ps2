/* The device's extensions, features and properties in C
 * (Granite/vulkan/device_features.c) against Context::create_device's
 * code and the DeviceFeatures struct it replaced
 * (device_features_reference.hpp, cut from git). Random GPUs: Vulkan 1.1
 * to 1.4, any set of the extensions paraLLEl-GS looks for (and some it
 * does not), every feature and property answered at random (the same
 * for both). The same extensions in the same order, the same failure
 * for a missing create_renderpass2 or synchronization2, the same chains
 * queried in the same order, and every feature, property and flag the
 * same after. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "device_features_reference.hpp"
#include "device_features.h"

extern "C" void pgs_log(int, const char *, ...) {}

static uint64_t s_seed;
static uint64_t mix(uint64_t x)
{
	x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33;
	return x;
}

/* every struct in a chain answered from the seed, by its type: VkBool32
 * words for features, any bytes for properties; the chain's types
 * written down */
static std::vector<uint32_t> s_chain;
static void answer(VkBaseOutStructure *s, size_t header, size_t size, bool features)
{
	unsigned char *p = (unsigned char *)s;
	for (size_t i = header; i + 4 <= size; i += 4)
	{
		uint32_t v = (uint32_t)mix(s_seed ^ ((uint64_t)s->sType << 20) ^ i);
		if (features)
			v &= 1;
		memcpy(p + i, &v, 4);
	}
}
static size_t struct_size(VkStructureType t)
{
	switch (t)
	{
#define S(e, T) case e: return sizeof(T)
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, VkPhysicalDeviceVulkan11Features);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, VkPhysicalDeviceVulkan12Features);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, VkPhysicalDeviceVulkan13Features);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES, VkPhysicalDeviceVulkan14Features);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES, VkPhysicalDevice16BitStorageFeatures);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES, VkPhysicalDevice8BitStorageFeatures);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES, VkPhysicalDeviceDescriptorIndexingFeatures);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, VkPhysicalDeviceTimelineSemaphoreFeatures);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, VkPhysicalDeviceBufferDeviceAddressFeatures);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES, VkPhysicalDeviceScalarBlockLayoutFeatures);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES, VkPhysicalDeviceSubgroupSizeControlFeatures);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, VkPhysicalDeviceSynchronization2Features);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, VkPhysicalDeviceMemoryPriorityFeaturesEXT);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT, VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_POOL_OVERALLOCATION_FEATURES_NV, VkPhysicalDeviceDescriptorPoolOverallocationFeaturesNV);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, VkPhysicalDeviceVulkan11Properties);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, VkPhysicalDeviceVulkan12Properties);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES, VkPhysicalDeviceVulkan13Properties);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, VkPhysicalDeviceSubgroupProperties);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, VkPhysicalDeviceDriverProperties);
	S(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES, VkPhysicalDeviceSubgroupSizeControlProperties);
#undef S
	default: return 0;
	}
}
static void fake_features2(VkPhysicalDeviceFeatures2 *f)
{
	s_chain.push_back(f->sType);
	answer((VkBaseOutStructure *)f, offsetof(VkPhysicalDeviceFeatures2, features), sizeof(*f), true);
	for (VkBaseOutStructure *s = (VkBaseOutStructure *)f->pNext; s; s = s->pNext)
	{
		s_chain.push_back(s->sType);
		size_t size = struct_size(s->sType);
		if (!size)
			s_chain.push_back(0xbad);
		answer(s, sizeof(VkBaseOutStructure), size, true);
	}
}
static void fake_properties2(VkPhysicalDeviceProperties2 *p)
{
	s_chain.push_back(p->sType);
	answer((VkBaseOutStructure *)p, offsetof(VkPhysicalDeviceProperties2, properties), sizeof(*p), false);
	for (VkBaseOutStructure *s = (VkBaseOutStructure *)p->pNext; s; s = s->pNext)
	{
		s_chain.push_back(s->sType);
		size_t size = struct_size(s->sType);
		if (!size)
			s_chain.push_back(0xbad);
		answer(s, sizeof(VkBaseOutStructure), size, false);
	}
}
namespace Old
{
void (*s_features2)(VkPhysicalDeviceFeatures2 *) = fake_features2;
void (*s_properties2)(VkPhysicalDeviceProperties2 *) = fake_properties2;
}

/* a struct's bytes past its header */
template <typename T> static bool same_body(const T &a, const T &b)
{
	return memcmp((const unsigned char *)&a + sizeof(VkBaseOutStructure), (const unsigned char *)&b + sizeof(VkBaseOutStructure),
	              sizeof(T) - sizeof(VkBaseOutStructure)) == 0 && a.sType == b.sType;
}

static const char *const s_names[] = {
	VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME,
	VK_EXT_TOOLING_INFO_EXTENSION_NAME, VK_KHR_8BIT_STORAGE_EXTENSION_NAME, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
	VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME,
	VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME,
	VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
	VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME,
	VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME, VK_NV_DESCRIPTOR_POOL_OVERALLOCATION_EXTENSION_NAME,
	VK_EXT_MESH_SHADER_EXTENSION_NAME, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME,
	"VK_KHR_swapchain", "VK_EXT_not_this_one", "VK_KHR_synchronization",
};

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 100000;
	unsigned i, fails = 0, made = 0;
	static const uint32_t versions[] = { VK_API_VERSION_1_1, VK_API_VERSION_1_2, VK_API_VERSION_1_3, VK_API_VERSION_1_4 };
	const unsigned num_names = sizeof(s_names) / sizeof(s_names[0]);
	for (i = 0; i < n; i++)
	{
		s_seed = mix(i + 1);
		std::vector<VkExtensionProperties> exts;
		for (unsigned k = 0; k < num_names; k++)
			if (mix(s_seed + k) % 4 != 0)
			{
				VkExtensionProperties e = {};
				strcpy(e.extensionName, s_names[(k + (unsigned)(s_seed % num_names)) % num_names]);
				exts.push_back(e);
			}
		const uint32_t version = versions[mix(s_seed * 3) % 4];

		static Old::DeviceFeatures a;
		a = Old::DeviceFeatures();
		a.device_api_core_version = version;
		VkPhysicalDeviceFeatures2 pa;
		s_chain.clear();
		Old::Result ra = Old::old_setup(a, pa, exts);
		std::vector<uint32_t> chain_a = s_chain;

		static granite_device_features b;
		granite_device_features_init(&b);
		b.device_api_core_version = version;
		VkPhysicalDeviceFeatures2 pb;
		granite_device_extensions en;
		s_chain.clear();
		bool ok = granite_device_features_chain(&b, &pb, exts.data(), uint32_t(exts.size()), &en) != 0;
		if (ok)
		{
			fake_features2(&pb);
			granite_device_features_settle(&b, &pb, &en);
			granite_device_properties_query q;
			granite_device_properties_chain(&b, &q, &en);
			fake_properties2(&q.props);
			granite_device_properties_settle(&b, &q);
		}

		bool same = ok == ra.ok && chain_a == s_chain;
		if (same && ok)
		{
			made++;
			same = ra.extensions.size() == en.count;
			for (uint32_t k = 0; same && k < en.count; k++)
				same = strcmp(ra.extensions[k], en.names[k]) == 0;
			same = same && memcmp(&pa.features, &pb.features, sizeof(pa.features)) == 0 &&
			       memcmp(&a.enabled_features, &b.enabled_features, sizeof(a.enabled_features)) == 0;
#define F(m) same = same && same_body(a.m, b.m)
			F(vk11_features); F(vk12_features); F(vk13_features); F(vk14_features);
			F(vk11_props); F(vk12_props); F(vk13_props);
			F(memory_priority_features); F(pageable_device_local_memory_features);
			F(descriptor_pool_overallocation_features); F(storage_16bit_features); F(storage_8bit_features);
			F(descriptor_indexing_features); F(timeline_semaphore_features); F(buffer_device_address_features);
			F(scalar_block_layout_features); F(subgroup_size_control_features); F(sync2_features);
#undef F
			same = same && a.exposes_mesh_shader == (b.exposes_mesh_shader != 0) &&
			       a.supports_memory_budget == (b.supports_memory_budget != 0) &&
			       a.supports_format_feature_flags2 == (b.supports_format_feature_flags2 != 0) &&
			       a.supports_tooling_info == (b.supports_tooling_info != 0) && a.driver_id == b.driver_id &&
			       a.device_api_core_version == b.device_api_core_version;
		}
		if (!same && fails++ < 10)
			printf("FAIL %u: version 1.%u, %zu extensions: differ (ok %d/%d, chains %zu/%zu)\n", i,
			       VK_API_VERSION_MINOR(version), exts.size(), ok, ra.ok, chain_a.size(), s_chain.size());
	}
	printf("%s: granite device features, %u GPUs (%u made), %u differ\n", fails ? "FAIL" : "PASS", n, made, fails);
	return fails != 0;
}
