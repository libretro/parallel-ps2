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

#ifndef GRANITE_PIPELINE_CACHE_H
#define GRANITE_PIPELINE_CACHE_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif

/* The Vulkan pipeline cache as it is kept on disk (pipeline_cache.c): the
 * GPU's pipelineCacheUUID, the hash of the driver's blob, then the blob.
 * A blob from another GPU or driver, or one whose hash does not match, is
 * dropped and the cache starts empty. */

#define GRANITE_PIPELINE_CACHE_HEADER (VK_UUID_SIZE + 8)

#ifdef __cplusplus
extern "C" {
#endif

/* The driver's blob in @data (lent, not copied), or none: *@blob NULL and
 * *@blob_size 0. */
void granite_pipeline_cache_blob(const uint8_t *data, size_t size, const uint8_t *uuid, const void **blob,
	size_t *blob_size);

/* @cache made again from @data (the one there destroyed first). 0 when
 * the driver makes none. */
int granite_pipeline_cache_create(VkDevice device, const struct VulkanDeviceTable *table, const uint8_t *data,
	size_t size, const uint8_t *uuid, VkPipelineCache *cache);

/* What it takes on disk; 0 for no cache or when the driver will not say. */
size_t granite_pipeline_cache_size(VkDevice device, const struct VulkanDeviceTable *table, VkPipelineCache cache);

/* It written into @data, @size long. 0 when there is no cache, too little
 * room, or the driver will not give it. */
int granite_pipeline_cache_write(VkDevice device, const struct VulkanDeviceTable *table, VkPipelineCache cache,
	const uint8_t *uuid, uint8_t *data, size_t size);

#ifdef __cplusplus
}
#endif

#endif
