// Memory type choice and image formats in C (Granite/vulkan/memory_select.c,
// image_format.c) against the device code they replaced (reference.hpp,
// from git): random memory property tables as drivers report them, every
// domain and usage, every format, and format queries through a fake driver.
#include <stdio.h>
#include <string.h>
#include "memory_select.h"
#include "image_format.h"
#include "memory_allocator.h"
#include "reference.hpp"

static uint64_t rng = 0x2545f4914f6cdd1dull;
static uint32_t rnd()
{
	rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
	return uint32_t(rng >> 11);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static_assert(int(Old::BufferDomain::UMACachedCoherentPreferDevice) == GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE, "domains");
static_assert(int(Old::AllocationMode::OptimalRenderTarget) == GRANITE_ALLOCATION_OPTIMAL_RENDER_TARGET, "modes");

/* the fake driver's format features: a function of the format, and the
 * chain it was handed */
static unsigned fake_calls;
static const void *fake_next;
static VKAPI_ATTR void VKAPI_CALL fake_props(VkPhysicalDevice gpu, VkFormat format, VkFormatProperties2 *p)
{
	uint32_t h = uint32_t(format) * 0x9e3779b9u ^ uint32_t(uintptr_t(gpu));
	fake_calls++;
	fake_next = p->pNext;
	p->formatProperties.optimalTilingFeatures = h & 0x7fffffu;
	p->formatProperties.linearTilingFeatures = (h >> 7) & 0x7fffffu;
	p->formatProperties.bufferFeatures = (h >> 3) & 0x7fu;
	/* the driver writes properties3 when it is in the chain */
	if (p->pNext && static_cast<const VkBaseInStructure *>(p->pNext)->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3)
	{
		VkFormatProperties3 *p3 = static_cast<VkFormatProperties3 *>(p->pNext);
		p3->optimalTilingFeatures = (uint64_t(h) << 20) ^ h;
		p3->linearTilingFeatures = uint64_t(h) * 3;
		p3->bufferFeatures = h >> 5;
	}
}

int main()
{
	const uint32_t bits[] = { VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
	                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
	                          VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, VK_MEMORY_PROPERTY_PROTECTED_BIT };
	unsigned tables = 200000, choices = 0, differ = 0;

	for (unsigned t = 0; t < tables; t++)
	{
		Old::Device dev;
		memset(&dev, 0, sizeof(dev));
		VkPhysicalDeviceMemoryProperties &props = dev.mem_props;
		props.memoryTypeCount = rnd_n(4) ? 1 + rnd_n(8) : rnd_n(33);
		for (uint32_t i = 0; i < props.memoryTypeCount; i++)
		{
			uint32_t f = 0;
			/* drivers' usual combinations, sometimes anything */
			switch (rnd_n(7))
			{
			case 0: f = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT; break;
			case 1: f = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT; break;
			case 2: f = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT; break;
			case 3: f = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT; break;
			case 4: f = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT; break;
			default:
				for (unsigned b = 0; b < 6; b++)
					if (rnd_n(2))
						f |= bits[b];
			}
			props.memoryTypes[i].propertyFlags = f;
			props.memoryTypes[i].heapIndex = rnd_n(4);
		}
		const VkPhysicalDeviceType types[] = { VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
		                                       VK_PHYSICAL_DEVICE_TYPE_CPU, VK_PHYSICAL_DEVICE_TYPE_OTHER };
		dev.gpu_props.deviceType = types[rnd_n(4)];

		for (unsigned k = 0; k < 8; k++)
		{
			const uint32_t mask = rnd_n(4) ? rnd() : (rnd_n(2) ? 0xffffffffu : 0);
			uint32_t required = 0;
			for (unsigned b = 0; b < 6; b++)
				if (rnd_n(3) == 0)
					required |= bits[b];
			if (dev.find_memory_type(required, mask) != granite_find_memory_type(&props, required, mask))
				differ++;
			/* (the old code took any domain number: an unknown one meant
			 * "any type") */
			for (int d = 0; d <= 6; d++)
				if (dev.find_memory_type(Old::BufferDomain(d), mask) !=
				    granite_find_memory_type_for_domain(&props, dev.gpu_props.deviceType, d, mask))
					differ++;
			if (dev.image_memory_type(mask) != granite_image_memory_type(&props, mask))
				differ++;
			choices += 9;
		}
		for (uint32_t i = 0; i < props.memoryTypeCount; i++)
			if (dev.memory_type_is_host_visible(i) != !!granite_memory_type_host_visible(&props, i))
				differ++;
	}

	/* allocation modes and fallbacks, for every domain and usage bit pattern
	 * that matters */
	for (int d = 0; d < 6; d++)
		for (uint32_t u = 0; u < 4096; u++)
		{
			const VkBufferUsageFlags usage = (u & 0x3ff) | ((u & 0xc00) << 10);
			Old::BufferCreateInfo info = { Old::BufferDomain(d), usage };
			if (int(Old::buffer_mode(info)) != granite_buffer_allocation_mode(d, usage) ||
			    int(Old::fallback(info)) != granite_buffer_fallback_domain(d))
				differ++;
		}
	for (uint32_t u = 0; u < (1u << 10); u++)
		if (int(Old::image_mode(u)) != granite_image_allocation_mode(u))
			differ++;

	/* formats: every core format and a few past them */
	unsigned formats = 0, queries = 0;
	Old::vkGetPhysicalDeviceFormatProperties2 = fake_props;
	for (int f = 0; f <= 300; f++)
	{
		const VkFormat format = VkFormat(f == 300 ? 1000156000 : f);
		formats++;
		if (Old::format_texel_size(format) != granite_format_texel_size(format) ||
		    Old::format_supports_storage_image_read_write_without_format(format) !=
		    !!granite_format_storage_without_format(format))
			differ++;
		for (unsigned s = 0; s < 8; s++)
		{
			Old::DeviceFeatures ext;
			memset(&ext, 0, sizeof(ext));
			ext.supports_format_feature_flags2 = s & 1;
			ext.enabled_features.shaderStorageImageReadWithoutFormat = (s >> 1) & 1;
			ext.enabled_features.shaderStorageImageWriteWithoutFormat = (s >> 2) & 1;
			VkPhysicalDevice gpu = reinterpret_cast<VkPhysicalDevice>(uintptr_t(0x1000 + 16 * s));
			/* a chain behind properties3, as callers may give one */
			VkBaseOutStructure tail = { VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr };
			VkFormatProperties3 old3 = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 }, new3 = old3;
			old3.pNext = new3.pNext = (s & 2) ? &tail : nullptr;
			old3.bufferFeatures = new3.bufferFeatures = 0x5a5a;
			fake_calls = 0;
			Old::get_format_properties(ext, gpu, format, &old3);
			const void *old_next = fake_next;
			const unsigned old_calls = fake_calls;
			fake_calls = 0;
			granite_format_properties(fake_props, gpu, ext.supports_format_feature_flags2,
			                          ext.enabled_features.shaderStorageImageReadWithoutFormat,
			                          ext.enabled_features.shaderStorageImageWriteWithoutFormat, format, &new3);
			const void *want_next = old_next == &old3 ? (const void *)&new3 : old_next;
			if (memcmp(&old3, &new3, sizeof(old3)) != 0 || old_calls != fake_calls || fake_next != want_next)
				differ++;
			queries++;
		}
	}

	printf("%s: granite memory types and formats, %u memory tables (%u choices), %u formats (%u queries), %u differ\n",
	       differ ? "FAIL" : "PASS", tables, choices, formats, queries, differ);
	return differ ? 1 : 0;
}
