/* A stand-in for Granite's Device with only what the descriptor set code
 * asks of it, for the reference (tests/granitedescriptors). */
#pragma once
#include <vector>
#include <stdint.h>
#include "descriptor_set.hpp"

namespace Vulkan
{
struct CachedImageViewStub
{
	VkImageView view;
};
class ImageView
{
public:
	CachedImageViewStub v;
	const CachedImageViewStub &get_view() const { return v; }
};

struct TestFeatures
{
	struct { VkBool32 descriptorIndexing; } vk12_features;
	struct { VkBool32 pushDescriptor; } vk14_features;
	struct { VkBool32 descriptorPoolOverallocation; } descriptor_pool_overallocation_features;
};

extern std::vector<uint64_t> *descriptor_test_log;

class Device
{
public:
	struct PerFrameStub {};
	unsigned num_thread_indices = 1;
	std::vector<PerFrameStub> per_frame;
	unsigned frame_context_index = 0;
	TestFeatures features = {};
	const VulkanDeviceTable *table = nullptr;
	VkDevice device = VK_NULL_HANDLE;

	const TestFeatures &get_device_features() const { return features; }
	const VulkanDeviceTable &get_device_table() const { return *table; }
	VkDevice get_device() const { return device; }
	void destroy_descriptor_pool(VkDescriptorPool pool)
	{
		/* (the device destroys it later: written down here) */
		descriptor_test_log->push_back(0xde5700ull);
		descriptor_test_log->push_back((uint64_t)(uintptr_t)pool);
	}
	struct
	{
		struct
		{
			void free(BindlessDescriptorPool *p) { delete p; }
		} bindless_descriptor_pool;
	} handle_pool;
};
}
