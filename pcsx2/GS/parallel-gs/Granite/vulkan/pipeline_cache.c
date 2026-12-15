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

/* The pipeline cache on disk (pipeline_cache.h). */

#include <string.h>

#include "pipeline_cache.h"
#include "hash.h"

void pgs_log(int level, const char *fmt, ...);

void granite_pipeline_cache_blob(const uint8_t *data, size_t size, const uint8_t *uuid, const void **blob,
	size_t *blob_size)
{
	granite_hash reference;
	*blob = NULL;
	*blob_size = 0;
	if (!data || size < GRANITE_PIPELINE_CACHE_HEADER)
	{
		pgs_log(1, "Creating a fresh pipeline cache.\n");
		return;
	}
	if (memcmp(data, uuid, VK_UUID_SIZE) != 0)
	{
		pgs_log(1, "Pipeline cache UUID changed.\n");
		return;
	}
	memcpy(&reference, data + VK_UUID_SIZE, sizeof(reference));
	data += GRANITE_PIPELINE_CACHE_HEADER;
	size -= GRANITE_PIPELINE_CACHE_HEADER;
	if (granite_hash_bytes(GRANITE_HASH_INIT, data, size) != reference)
	{
		pgs_log(2, "Pipeline cache is corrupt, creating a fresh cache.\n");
		return;
	}
	pgs_log(1, "Initializing pipeline cache.\n");
	*blob = data;
	*blob_size = size;
}

int granite_pipeline_cache_create(VkDevice device, const struct VulkanDeviceTable *table, const uint8_t *data,
	size_t size, const uint8_t *uuid, VkPipelineCache *cache)
{
	VkPipelineCacheCreateInfo info;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	granite_pipeline_cache_blob(data, size, uuid, &info.pInitialData, &info.initialDataSize);
	if (*cache != VK_NULL_HANDLE)
		table->vkDestroyPipelineCache(device, *cache, NULL);
	*cache = VK_NULL_HANDLE;
	return table->vkCreatePipelineCache(device, &info, NULL, cache) == VK_SUCCESS;
}

size_t granite_pipeline_cache_size(VkDevice device, const struct VulkanDeviceTable *table, VkPipelineCache cache)
{
	size_t size = 0;
	if (cache == VK_NULL_HANDLE)
		return 0;
	if (table->vkGetPipelineCacheData(device, cache, &size, NULL) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to get pipeline cache data.\n");
		return 0;
	}
	return size + GRANITE_PIPELINE_CACHE_HEADER;
}

int granite_pipeline_cache_write(VkDevice device, const struct VulkanDeviceTable *table, VkPipelineCache cache,
	const uint8_t *uuid, uint8_t *data, size_t size)
{
	uint8_t *blob;
	granite_hash hash;
	if (cache == VK_NULL_HANDLE || size < GRANITE_PIPELINE_CACHE_HEADER)
		return 0;
	memcpy(data, uuid, VK_UUID_SIZE);
	blob = data + GRANITE_PIPELINE_CACHE_HEADER;
	size -= GRANITE_PIPELINE_CACHE_HEADER;
	if (table->vkGetPipelineCacheData(device, cache, &size, blob) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to get pipeline cache data.\n");
		return 0;
	}
	hash = granite_hash_bytes(GRANITE_HASH_INIT, blob, size);
	memcpy(data + VK_UUID_SIZE, &hash, sizeof(hash));
	return 1;
}
