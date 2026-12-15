/* The device's queue plan in C (Granite/vulkan/queue_plan.c) against
 * Context::create_device's queue choice it replaced
 * (queue_plan_reference.hpp, cut from git). Random GPUs of 1 to 8 queue
 * families, each with any of graphics, compute and transfer and 0 to 3
 * queues, presenting to the surface or not, with a surface or without:
 * the same graphics and upload queues, the same queue create infos
 * and priorities, and no graphics queue the same way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "queue_plan_reference.hpp"
#include "queue_plan.h"

static uint64_t s_rng = 0x9B05688C2B3E6C1Full;
static uint32_t rnd_n(uint32_t n)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16) % n;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200000;
	unsigned i, fails = 0, made = 0, shared = 0;
	for (i = 0; i < n; i++)
	{
		const uint32_t count = 1 + rnd_n(8);
		std::vector<VkQueueFamilyProperties2> props(count);
		std::vector<VkBool32> present(count);
		for (uint32_t f = 0; f < count; f++)
		{
			memset(&props[f], 0, sizeof(props[f]));
			props[f].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
			props[f].queueFamilyProperties.queueFlags = rnd_n(8) | (rnd_n(4) == 0 ? VK_QUEUE_SPARSE_BINDING_BIT : 0);
			props[f].queueFamilyProperties.queueCount = rnd_n(4);
			present[f] = rnd_n(3) != 0;
		}
		const bool with_surface = rnd_n(2) != 0;
		const VkSurfaceKHR surface = with_surface ? (VkSurfaceKHR)(uintptr_t)0x5f : VK_NULL_HANDLE;
		Old::s_present = present.data();
		Old::Result r = Old::old_plan(props, surface);

		granite_queue_plan plan;
		std::vector<uint32_t> offsets(count);
		std::vector<float> priorities(count * GRANITE_QUEUE_COUNT, -1.0f);
		std::vector<VkDeviceQueueCreateInfo> infos(count);
		const int ok = granite_queue_plan_make(&plan, props.data(), count, with_surface ? present.data() : NULL,
		                                       offsets.data(), priorities.data(), infos.data());
		bool same = (ok != 0) == r.ok;
		if (same && ok)
		{
			made++;
			shared += plan.family[1] == plan.family[0] && plan.index[1] == plan.index[0];
			for (int q = 0; q < GRANITE_QUEUE_COUNT; q++)
				same = same && plan.family[q] == r.queue_info.family_indices[q] && plan.index[q] == r.queue_indices[q];
			same = same && plan.num_infos == r.infos.size();
			for (uint32_t k = 0; same && k < plan.num_infos; k++)
			{
				const VkDeviceQueueCreateInfo &a = r.infos[k], &b = infos[k];
				same = a.sType == b.sType && a.pNext == b.pNext && a.flags == b.flags &&
				       a.queueFamilyIndex == b.queueFamilyIndex && a.queueCount == b.queueCount;
				for (uint32_t q = 0; same && q < b.queueCount; q++)
					same = b.pQueuePriorities[q] == r.priorities[k][q];
			}
		}
		if (!same && fails++ < 10)
			printf("FAIL %u: %u families, surface %d: plans differ (ok %d/%d)\n", i, count, with_surface, ok, r.ok);
	}
	printf("%s: granite queue plan, %u GPUs (%u with a graphics queue, %u uploading on it), %u differ\n",
	       fails ? "FAIL" : "PASS", n, made, shared, fails);
	return fails != 0;
}
