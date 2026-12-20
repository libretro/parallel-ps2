/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The texture uploads queued for the next cache upload: see
 * pgs_upload_queue.h. MSVC C89. */

#include <stdlib.h>
#include <string.h>

#include "pgs_upload_queue.h"
#include "../Granite/vulkan/cmdbuf.h"
#include "../Granite/vulkan/buffer_create.h"
#include "../Granite/vulkan/image_make.h"

static int pgs_upload_queue_grow(pgs_upload_queue *queue, uint32_t capacity)
{
	pgs_texture_upload_source *uploads;
	VkImageMemoryBarrier2 *pre, *post;

	uploads = (pgs_texture_upload_source *)realloc(queue->uploads, capacity * sizeof(*uploads));
	if (!uploads)
		return 0;
	queue->uploads = uploads;
	pre = (VkImageMemoryBarrier2 *)realloc(queue->pre, capacity * sizeof(*pre));
	if (!pre)
		return 0;
	queue->pre = pre;
	post = (VkImageMemoryBarrier2 *)realloc(queue->post, capacity * sizeof(*post));
	if (!post)
		return 0;
	queue->post = post;
	queue->capacity = capacity;
	return 1;
}

int pgs_upload_queue_init(pgs_upload_queue *queue, uint32_t capacity)
{
	memset(queue, 0, sizeof(*queue));
	return pgs_upload_queue_grow(queue, capacity ? capacity : 1);
}

/* (an upload's references let go) */
static void pgs_upload_release(pgs_texture_upload_source *upload)
{
	granite_image_release((struct granite_image_handle *)upload->image);
	if (upload->scratch.buffer)
		granite_buffer_release((struct granite_buffer_handle *)upload->scratch.buffer);
	if (upload->indirection.buffer)
		granite_buffer_release((struct granite_buffer_handle *)upload->indirection.buffer);
	if (upload->indirect)
		granite_buffer_release((struct granite_buffer_handle *)upload->indirect);
}

static void pgs_upload_queue_clear(pgs_upload_queue *queue)
{
	uint32_t i;
	for (i = 0; i < queue->count; i++)
		pgs_upload_release(&queue->uploads[i]);
	queue->count = 0;
}

void pgs_upload_queue_free(pgs_upload_queue *queue)
{
	pgs_upload_queue_clear(queue);
	free(queue->uploads);
	free(queue->pre);
	free(queue->post);
	memset(queue, 0, sizeof(*queue));
}

pgs_texture_upload_source *pgs_upload_queue_push(pgs_upload_queue *queue, struct granite_image_handle *image)
{
	pgs_texture_upload_source *upload;
	VkImageMemoryBarrier2 barrier;

	if (queue->count == queue->capacity && !pgs_upload_queue_grow(queue, queue->capacity * 2))
		return NULL;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
	barrier.image = image->state.image;
	barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
	barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
	barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.baseMipLevel = 0;
	barrier.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
	barrier.subresourceRange.baseArrayLayer = 0;
	barrier.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
	queue->pre[queue->count] = barrier;

	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
	barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
	queue->post[queue->count] = barrier;

	upload = &queue->uploads[queue->count++];
	memset(upload, 0, sizeof(*upload));
	granite_image_retain(image);
	upload->image = image;
	return upload;
}

pgs_texture_upload_source *pgs_upload_queue_back(pgs_upload_queue *queue)
{
	return queue->count ? &queue->uploads[queue->count - 1] : NULL;
}

void pgs_upload_set_scratch(pgs_texture_upload_source *upload, struct granite_buffer_handle *buffer,
	VkDeviceSize offset, VkDeviceSize size)
{
	granite_buffer_retain(buffer);
	if (upload->scratch.buffer)
		granite_buffer_release((struct granite_buffer_handle *)upload->scratch.buffer);
	upload->scratch.buffer = buffer;
	upload->scratch.offset = offset;
	upload->scratch.size = size;
}

void pgs_upload_set_indirection(pgs_texture_upload_source *upload, struct granite_buffer_handle *buffer,
	VkDeviceSize offset, VkDeviceSize size, struct granite_buffer_handle *indirect, VkDeviceSize indirect_offset)
{
	granite_buffer_retain(buffer);
	granite_buffer_retain(indirect);
	if (upload->indirection.buffer)
		granite_buffer_release((struct granite_buffer_handle *)upload->indirection.buffer);
	if (upload->indirect)
		granite_buffer_release((struct granite_buffer_handle *)upload->indirect);
	upload->indirection.buffer = buffer;
	upload->indirection.offset = offset;
	upload->indirection.size = size;
	upload->indirect = indirect;
	upload->indirect_offset = indirect_offset;
}

void pgs_upload_queue_flush(pgs_upload_queue *queue, const pgs_dispatch_ctx *ctx,
	struct granite_program *const *programs)
{
	granite_cmdbuf *cmd = ctx->cmd;
	VkDependencyInfo dep;
	uint32_t i;

	if (!queue->count)
		return;

	memset(&dep, 0, sizeof(dep));
	dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	dep.imageMemoryBarrierCount = queue->count;
	dep.pImageMemoryBarriers = queue->pre;
	granite_cmdbuf_barrier_dep(cmd, &dep);

	granite_cmdbuf_begin_region(cmd, "cache-upload", NULL);
	for (i = 0; i < queue->count; i++)
		pgs_dispatch_upload_texture(ctx, programs[queue->uploads[i].samples > 1], &queue->uploads[i]);
	granite_cmdbuf_end_region(cmd);

	dep.pImageMemoryBarriers = queue->post;
	granite_cmdbuf_barrier_dep(cmd, &dep);

	pgs_upload_queue_clear(queue);
}
