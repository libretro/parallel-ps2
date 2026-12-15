/* The instance setup and GPU choice in C (Granite/vulkan/instance_setup.c)
 * against the Context code they replaced (instance_reference.hpp, cut from
 * git): the API version asked for, from every application and loader
 * version; the instance extensions and flags, from random sets; and the
 * GPU picked from 1 to 6 random GPUs (any type and version, uniform buffer
 * limits around 64 KiB, families with and without graphics, presenting or
 * not), with a surface or without, and each GPU's score and surface check
 * on the way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "instance_reference.hpp"
#include "instance_setup.h"

extern "C" void pgs_log(int, const char *, ...) {}
std::vector<Old::FakeGpu> Old::s_gpus;

static uint64_t s_rng = 0x1F83D9ABFB41BD6Bull;
static uint32_t rnd_n(uint32_t n)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16) % n;
}

static const uint32_t s_versions[] = { 0, VK_API_VERSION_1_0, VK_API_VERSION_1_1, VK_API_VERSION_1_2,
                                       VK_API_VERSION_1_3, VK_API_VERSION_1_4, VK_MAKE_API_VERSION(0, 1, 5, 0),
                                       VK_MAKE_API_VERSION(0, 1, 3, 280), VK_MAKE_API_VERSION(0, 2, 0, 0) };

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 100000;
	const unsigned nv = sizeof(s_versions) / sizeof(s_versions[0]);
	unsigned i, fails = 0, picked = 0;

	for (unsigned a = 0; a < nv; a++)
		for (unsigned b = 0; b < nv; b++)
			if (Old::old_api_version(s_versions[a], s_versions[b]) != granite_instance_api_version(s_versions[a], s_versions[b]) &&
			    fails++ < 10)
				printf("FAIL api version %x on a loader of %x\n", s_versions[a], s_versions[b]);

	static const char *const names[] = { VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME,
	                                     "VK_KHR_surface", "VK_EXT_debug_report", "VK_KHR_get_surface_capabilities2" };
	for (i = 0; i < 1024; i++)
	{
		std::vector<VkExtensionProperties> exts;
		for (unsigned k = 0; k < 5; k++)
			if ((i >> k) & 1)
			{
				VkExtensionProperties e = {};
				strcpy(e.extensionName, names[(k + (i >> 5)) % 5]);
				exts.push_back(e);
			}
		/* (flags already set stay set) */
		const VkInstanceCreateFlags before = (VkInstanceCreateFlags)rnd_n(2);
		VkInstanceCreateFlags fa = 0, fb = before;
		std::vector<const char *> ra = Old::old_extensions(exts, fa);
		fa |= before;
		const char *rb[GRANITE_MAX_INSTANCE_EXTENSIONS];
		uint32_t cb = granite_instance_extensions(exts.data(), (uint32_t)exts.size(), rb, &fb);
		bool same = ra.size() == cb && fa == fb;
		for (uint32_t k = 0; same && k < cb; k++)
			same = strcmp(ra[k], rb[k]) == 0;
		if (!same && fails++ < 10)
			printf("FAIL instance extensions %u\n", i);
	}

	for (i = 0; i < n; i++)
	{
		const uint32_t count = 1 + rnd_n(6);
		Old::s_gpus.assign(count, Old::FakeGpu());
		std::vector<VkPhysicalDevice> handles(count);
		for (uint32_t g = 0; g < count; g++)
		{
			Old::FakeGpu &gpu = Old::s_gpus[g];
			memset(&gpu.props, 0, sizeof(gpu.props));
			gpu.props.apiVersion = s_versions[rnd_n(nv)];
			gpu.props.deviceType = (VkPhysicalDeviceType)rnd_n(6);
			gpu.props.limits.maxUniformBufferRange = rnd_n(5) ? 65536 + rnd_n(3) - 1 : rnd_n(1u << 20);
			const uint32_t families = rnd_n(5);
			for (uint32_t f = 0; f < families; f++)
			{
				VkQueueFamilyProperties fp = {};
				fp.queueFlags = rnd_n(16);
				fp.queueCount = rnd_n(3);
				gpu.families.push_back(fp);
				gpu.present.push_back(rnd_n(3) != 0);
			}
			handles[g] = (VkPhysicalDevice)(uintptr_t)(g + 1);
		}
		const VkSurfaceKHR surface = rnd_n(3) ? (VkSurfaceKHR)(uintptr_t)0x5f : VK_NULL_HANDLE;

		std::vector<unsigned> scores(count);
		std::vector<int> suitable(count);
		bool same = true;
		for (uint32_t g = 0; g < count; g++)
		{
			const Old::FakeGpu &gpu = Old::s_gpus[g];
			scores[g] = granite_gpu_score(&gpu.props);
			std::vector<VkBool32> present(gpu.families.size());
			for (size_t f = 0; f < present.size(); f++)
				present[f] = (gpu.families[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) ? gpu.present[f] : VK_FALSE;
			suitable[g] = surface == VK_NULL_HANDLE ||
			              granite_gpu_suitable(&gpu.props, gpu.families.data(), (uint32_t)gpu.families.size(), present.data());
			VkPhysicalDevice h = handles[g];
			same = same && scores[g] == Old::device_score(h) &&
			       (suitable[g] != 0) == Old::physical_device_supports_surface_and_profile(h, surface);
		}
		const int pa = Old::old_pick(handles, surface);
		const int pb = granite_gpu_pick(scores.data(), suitable.data(), count);
		picked += pb >= 0;
		if ((!same || pa != pb) && fails++ < 10)
			printf("FAIL %u: %u GPUs, picked %d/%d%s\n", i, count, pa, pb, same ? "" : ", scores or checks differ");
	}
	printf("%s: granite instance, %u version pairs, 1024 extension sets, %u GPU sets (%u picked), %u differ\n",
	       fails ? "FAIL" : "PASS", nv * nv, n, picked, fails);
	return fails != 0;
}
