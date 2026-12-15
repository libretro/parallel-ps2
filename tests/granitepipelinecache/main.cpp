/* The pipeline cache on disk in C (Granite/vulkan/pipeline_cache.c)
 * against the device code it replaced (pipeline_cache_reference.hpp, cut
 * from git), through a fake driver that writes down what each cache is
 * made from and hands out a blob of a random size: blobs short of a
 * header, from another GPU, with their hash off, whole and right, and
 * none; caches written into room too small, just right and larger, and
 * read back. Both must make the same caches from the same bytes, destroy
 * the same ones, give the same sizes, and write the same bytes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "pipeline_cache_reference.hpp"
#include "pipeline_cache.h"

extern "C" void pgs_log(int, const char *, ...) {}

static uint64_t s_rng = 0x6A09E667BB67AE85ull;
static uint32_t rnd_n(uint32_t n)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (uint32_t)(s_rng >> 16) % n;
}

static std::vector<uint64_t> s_log;
static std::vector<uint8_t> s_blob; /* what the driver hands out */
static bool s_refuse;
static uint64_t s_next = 0x100;

static VKAPI_ATTR VkResult VKAPI_CALL fake_create(VkDevice d, const VkPipelineCacheCreateInfo *info,
                                                  const VkAllocationCallbacks *, VkPipelineCache *cache)
{
	s_log.push_back(0xC0); s_log.push_back((uintptr_t)d); s_log.push_back(info->sType); s_log.push_back(info->flags);
	s_log.push_back(info->pNext != NULL); s_log.push_back(info->initialDataSize); s_log.push_back(info->pInitialData != NULL);
	for (size_t i = 0; i < info->initialDataSize; i++)
		s_log.push_back(((const uint8_t *)info->pInitialData)[i]);
	if (s_refuse)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*cache = (VkPipelineCache)(uintptr_t)(s_next++);
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL fake_destroy(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks *)
{
	s_log.push_back(0xDE); s_log.push_back((uintptr_t)d); s_log.push_back((uint64_t)(uintptr_t)c);
}
static VKAPI_ATTR VkResult VKAPI_CALL fake_get(VkDevice, VkPipelineCache, size_t *size, void *data)
{
	if (s_refuse)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	if (!data)
	{
		*size = s_blob.size();
		return VK_SUCCESS;
	}
	const size_t n = *size < s_blob.size() ? *size : s_blob.size();
	memcpy(data, s_blob.data(), n);
	*size = n;
	return n < s_blob.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

int main(int argc, char **argv)
{
	const unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 50000;
	unsigned i, fails = 0, written = 0;
	static VulkanDeviceTable table;
	memset(&table, 0, sizeof(table));
	table.vkCreatePipelineCache = fake_create;
	table.vkDestroyPipelineCache = fake_destroy;
	table.vkGetPipelineCacheData = fake_get;
	const VkDevice dev = (VkDevice)(uintptr_t)0xd00d;

	for (i = 0; i < n; i++)
	{
		Old::OldDevice a;
		a.device = dev;
		a.table = &table;
		memset(&a.gpu_props, 0, sizeof(a.gpu_props));
		for (unsigned k = 0; k < VK_UUID_SIZE; k++)
			a.gpu_props.pipelineCacheUUID[k] = (uint8_t)rnd_n(4);
		VkPipelineCache b = VK_NULL_HANDLE;
		if (rnd_n(3) == 0)
			a.legacy_pipeline_cache = b = (VkPipelineCache)(uintptr_t)0x77;

		/* a blob on disk: of this GPU or not, whole or not */
		s_blob.resize(rnd_n(4) ? rnd_n(200) : 0);
		for (auto &c : s_blob)
			c = (uint8_t)rnd_n(256);
		std::vector<uint8_t> disk(GRANITE_PIPELINE_CACHE_HEADER + s_blob.size());
		memcpy(disk.data(), a.gpu_props.pipelineCacheUUID, VK_UUID_SIZE);
		if (rnd_n(5) == 0)
			disk[rnd_n(VK_UUID_SIZE)] ^= 1;
		const uint64_t h = granite_hash_bytes(GRANITE_HASH_INIT, s_blob.data(), s_blob.size()) ^ (rnd_n(5) == 0 ? 1 : 0);
		memcpy(disk.data() + VK_UUID_SIZE, &h, 8);
		memcpy(disk.data() + GRANITE_PIPELINE_CACHE_HEADER, s_blob.data(), s_blob.size());
		size_t size = disk.size();
		if (rnd_n(6) == 0)
			size = rnd_n((unsigned)size + 1);
		const uint8_t *data = rnd_n(10) ? disk.data() : NULL;
		s_refuse = rnd_n(10) == 0;

		const uint64_t next = s_next;
		s_log.clear();
		const bool ra = a.init_pipeline_cache(data, size);
		std::vector<uint64_t> la = s_log;
		s_log.clear();
		s_next = next; /* (the same handle for both) */
		const bool rb = granite_pipeline_cache_create(dev, &table, data, size, a.gpu_props.pipelineCacheUUID, &b) != 0;
		bool same = ra == rb && la == s_log && a.legacy_pipeline_cache == b;
		if (ra)
			b = a.legacy_pipeline_cache = (VkPipelineCache)(uintptr_t)0x99;

		/* written back: its size, then into room short, right or more */
		s_refuse = rnd_n(10) == 0;
		s_blob.resize(rnd_n(300));
		for (auto &c : s_blob)
			c = (uint8_t)rnd_n(256);
		if (rnd_n(8) == 0)
			a.legacy_pipeline_cache = b = VK_NULL_HANDLE;
		const size_t sa = a.get_pipeline_cache_size();
		const size_t sb = granite_pipeline_cache_size(dev, &table, b);
		same = same && sa == sb;
		size_t room = GRANITE_PIPELINE_CACHE_HEADER + s_blob.size();
		const unsigned how = rnd_n(4);
		if (how == 0)
			room = rnd_n((unsigned)room);
		else if (how == 1)
			room += rnd_n(16);
		std::vector<uint8_t> wa(room + 1, 0x5a), wb(room + 1, 0x5a);
		const bool ga = a.get_pipeline_cache_data(wa.data(), room);
		const bool gb = granite_pipeline_cache_write(dev, &table, b, a.gpu_props.pipelineCacheUUID, wb.data(), room) != 0;
		same = same && ga == gb && wa == wb;
		written += gb;
		if (gb && !s_refuse)
		{
			/* and read back */
			const void *blob;
			size_t blob_size;
			granite_pipeline_cache_blob(wb.data(), GRANITE_PIPELINE_CACHE_HEADER + s_blob.size(),
			                            a.gpu_props.pipelineCacheUUID, &blob, &blob_size);
			same = same && blob_size == s_blob.size() && (!blob_size || !memcmp(blob, s_blob.data(), blob_size));
		}
		if (!same && fails++ < 10)
			printf("FAIL %u: differ (create %d/%d, size %zu/%zu, write %d/%d)\n", i, ra, rb, sa, sb, ga, gb);
	}
	printf("%s: granite pipeline cache, %u caches (%u written), %u differ\n", fails ? "FAIL" : "PASS", n, written, fails);
	return fails != 0;
}
