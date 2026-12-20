/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The renderer's scratch memory: see pgs_scratch.h. MSVC C89. */

#include <string.h>

#include "pgs_scratch.h"
#include "../Granite/vulkan/buffer_create.h"
#include "../Granite/vulkan/memory_select.h"
#include "../Granite/vulkan/memory_allocator.h"

/* (big enough that the arenas are few, small enough for Granite to
 * suballocate them) */
#define PGS_SCRATCH_DEFAULT_SIZE (32u * 1024u * 1024u)

static VkDeviceSize pgs_scratch_align(VkDeviceSize offset, VkDeviceSize align)
{
	return (offset + align - 1) & ~(align - 1);
}

void pgs_scratch_buffer_release(void *buffer)
{
	granite_buffer_release((struct granite_buffer_handle *)buffer);
}

VkDeviceSize pgs_scratch_alloc(const pgs_scratch_host *host, pgs_scratch_arena *arena, VkDeviceSize size,
	const void *data)
{
	VkDeviceSize offset;

	arena->offset = pgs_scratch_align(arena->offset, host->alignment);
	if (!arena->buffer || arena->offset + size > arena->size)
	{
		struct granite_buffer_info info;
		memset(&info, 0, sizeof(info));
		info.size = size > PGS_SCRATCH_DEFAULT_SIZE ? size : PGS_SCRATCH_DEFAULT_SIZE;
		info.domain = data ? GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST_PREFER_DEVICE : GRANITE_BUFFER_DOMAIN_DEVICE;
		info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
		             VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

		/* the full one set aside (its reference the pool's), one done
		 * with taken back if there is one */
		pgs_scratch_pool_retire(host->retired, arena->buffer, arena->size, (uint32_t)info.domain,
		                        pgs_scratch_buffer_release);
		arena->buffer = (struct granite_buffer_handle *)pgs_scratch_pool_take(host->retired, info.size,
		                                                                       (uint32_t)info.domain, host->done);
		if (!arena->buffer)
			arena->buffer = host->create(host->user, &info);
		arena->offset = 0;
		arena->size = arena->buffer->state.info.size;
	}

	offset = arena->offset;

	if (data)
	{
		uint8_t *mapped = (uint8_t *)host->map(host->user, arena->buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT);
		if (mapped)
			memcpy(mapped + offset, data, (size_t)size);
		else /* (without enough ReBAR, or capturing: through the transfer) */
			memcpy(host->transfer_update(host->user, arena->buffer, offset, size), data, (size_t)size);
	}

	arena->offset += size;
	return offset;
}

void pgs_attribute_scratch_flush(const pgs_scratch_host *host, pgs_attribute_scratch *scratch)
{
	if (!scratch->host.buffer || scratch->host.offset == scratch->flushed_to)
		return;

	/* the CPU's caches flushed where needed, and copied over PCIe where
	 * the GPU's buffer is another */
	host->unmap(host->user, scratch->host.buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT, scratch->flushed_to,
	            scratch->host.offset - scratch->flushed_to);
	if (scratch->gpu_buffer != scratch->host.buffer)
		host->transfer_copy(host->user, scratch->gpu_buffer, scratch->host.buffer, scratch->flushed_to,
		                    scratch->host.offset - scratch->flushed_to);

	scratch->flushed_to = scratch->host.offset;
}

void pgs_attribute_scratch_reserve(const pgs_scratch_host *host, pgs_attribute_scratch *scratch, VkDeviceSize size)
{
	const uint32_t gpu_kind = (uint32_t)GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE;
	const uint32_t host_kind = (uint32_t)GRANITE_BUFFER_DOMAIN_CACHED_HOST;
	struct granite_buffer_info info;
	VkDeviceSize want;

	scratch->host.offset = pgs_scratch_align(scratch->host.offset, host->alignment);
	if (scratch->host.buffer && scratch->host.offset + size <= scratch->host.size)
		return;

	want = size > host->attribute_size ? size : host->attribute_size;
	pgs_attribute_scratch_flush(host, scratch);

	/* The full one set aside, and its host copy if it has one, until the
	 * submissions reading them are done; one set aside before and done
	 * with taken back instead of a new buffer mid-game. */
	if (scratch->host.buffer && scratch->host.buffer != scratch->gpu_buffer)
		pgs_scratch_pool_retire(host->retired_attribute, scratch->host.buffer, scratch->host.size, host_kind,
		                        pgs_scratch_buffer_release);
	else if (scratch->host.buffer) /* (the GPU's own: its second reference) */
		granite_buffer_release(scratch->host.buffer);
	scratch->host.buffer = NULL;
	pgs_scratch_pool_retire(host->retired_attribute, scratch->gpu_buffer, scratch->host.size, gpu_kind,
	                        pgs_scratch_buffer_release);

	memset(&info, 0, sizeof(info));
	info.size = want;
	info.domain = GRANITE_BUFFER_DOMAIN_UMA_CACHED_COHERENT_PREFER_DEVICE;
	info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

	scratch->gpu_buffer = (struct granite_buffer_handle *)pgs_scratch_pool_take(host->retired_attribute, want,
	                                                                             gpu_kind, host->done);
	if (!scratch->gpu_buffer)
		scratch->gpu_buffer = host->create(host->user, &info);
	scratch->host.offset = 0;
	scratch->host.size = scratch->gpu_buffer->state.info.size;
	scratch->flushed_to = 0;

	if (host->map(host->user, scratch->gpu_buffer, 0))
	{
		/* (the CPU writes the GPU's buffer: one more reference to it) */
		granite_buffer_retain(scratch->gpu_buffer);
		scratch->host.buffer = scratch->gpu_buffer;
	}
	else
	{
		info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
		info.domain = GRANITE_BUFFER_DOMAIN_CACHED_HOST;
		info.size = scratch->host.size;
		scratch->host.buffer = (struct granite_buffer_handle *)pgs_scratch_pool_take(
			host->retired_attribute, scratch->host.size, host_kind, host->done);
		if (!scratch->host.buffer)
			scratch->host.buffer = host->create(host->user, &info);
	}
}

void pgs_scratch_arena_release(pgs_scratch_arena *arena)
{
	if (arena->buffer)
		granite_buffer_release(arena->buffer);
	arena->buffer = NULL;
}

void pgs_attribute_scratch_release(pgs_attribute_scratch *scratch)
{
	if (scratch->gpu_buffer)
		granite_buffer_release(scratch->gpu_buffer);
	scratch->gpu_buffer = NULL;
	pgs_scratch_arena_release(&scratch->host);
}
