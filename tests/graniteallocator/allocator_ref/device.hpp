/* A stand-in for Granite's Device with only what DeviceAllocator asks of
 * it, for the reference allocator (tests/graniteallocator). */
#pragma once
#include "memory_allocator.hpp"

namespace Vulkan
{
struct TestDeviceFeatures
{
	struct { VkBool32 memoryPriority; } memory_priority_features;
	struct { VkBool32 bufferDeviceAddress; } vk12_features;
	bool supports_memory_budget;
};

class Device
{
public:
	const VulkanDeviceTable &get_device_table() const { return *table; }
	const TestDeviceFeatures &get_device_features() const { return features; }
	const VkPhysicalDeviceMemoryProperties &get_memory_properties() const { return mem_props; }
	const VkPhysicalDeviceProperties &get_gpu_properties() const { return gpu_props; }
	VkDevice get_device() const { return device; }
	VkPhysicalDevice get_physical_device() const { return gpu; }

	const VulkanDeviceTable *table;
	TestDeviceFeatures features;
	VkPhysicalDeviceMemoryProperties mem_props;
	VkPhysicalDeviceProperties gpu_props;
	VkDevice device;
	VkPhysicalDevice gpu;
};
}
