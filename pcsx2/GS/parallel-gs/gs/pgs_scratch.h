/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The renderer's scratch memory (pgs_scratch.c, was GSRenderer's
 * allocate_device_scratch and *_attribute_scratch): linear arenas over
 * device buffers, full ones set aside in a pgs_scratch_pool until the
 * GPU is done with them and taken back instead of new buffers, and the
 * attribute scratches the CPU writes primitives into (mapped where the
 * device lets the CPU write it, else a host copy the frame's transfer
 * copies over). What needs the device comes through pgs_scratch_host.
 * MSVC C89. */

#ifndef PGS_SCRATCH_H_
#define PGS_SCRATCH_H_

#include <stddef.h>
#include <stdint.h>
#include "../Granite/vulkan/vulkan_headers.h"
#include "pgs_scratch_pool.h"

struct granite_buffer_handle;
struct granite_buffer_info;

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* A linear arena: its buffer (a reference held; NULL before the first
 * allocation), the next free byte and the buffer's size. */
typedef struct pgs_scratch_arena
{
	struct granite_buffer_handle *buffer;
	VkDeviceSize offset;
	VkDeviceSize size;
} pgs_scratch_arena;

/* An attribute scratch: the arena the CPU writes (its buffer the GPU's
 * when that is mapped, else a host copy), the GPU's buffer (a reference
 * held), and how far the GPU's copy is up to date. */
typedef struct pgs_attribute_scratch
{
	pgs_scratch_arena host;
	struct granite_buffer_handle *gpu_buffer;
	VkDeviceSize flushed_to;
} pgs_attribute_scratch;

typedef struct pgs_scratch_host
{
	/* a new buffer (its reference the caller's), NULL when none */
	struct granite_buffer_handle *(*create)(void *user, const struct granite_buffer_info *info);
	/* @buffer mapped for @access (GRANITE_MEMORY_ACCESS_*), NULL when it
	 * cannot be; [@offset, + @size) written by the CPU made visible */
	void *(*map)(void *user, struct granite_buffer_handle *buffer, uint32_t access);
	void (*unmap)(void *user, struct granite_buffer_handle *buffer, uint32_t access, VkDeviceSize offset,
		VkDeviceSize size);
	/* the frame's transfer: @size bytes for it to write at @offset of
	 * @buffer, and a copy from @src to @dst */
	void *(*transfer_update)(void *user, struct granite_buffer_handle *buffer, VkDeviceSize offset, VkDeviceSize size);
	void (*transfer_copy)(void *user, struct granite_buffer_handle *dst, struct granite_buffer_handle *src,
		VkDeviceSize offset, VkDeviceSize size);
	void *user;

	/* full buffers set aside: the device scratches', the attribute
	 * scratches'; @done the last submission the GPU is done with */
	pgs_scratch_pool *retired;
	pgs_scratch_pool *retired_attribute;
	uint64_t done;
	VkDeviceSize alignment;          /* storage buffer offsets */
	VkDeviceSize attribute_size;     /* an attribute scratch's buffers at least */
} pgs_scratch_host;

/* @size bytes of @arena (a new buffer when they do not fit: of the
 * device, or with @data one the CPU may write, @data written into it).
 * Returns their offset. */
VkDeviceSize pgs_scratch_alloc(const pgs_scratch_host *host, pgs_scratch_arena *arena, VkDeviceSize size,
	const void *data);

/* Room for @size bytes in @scratch: new buffers when they do not fit
 * (what was written of the full ones flushed first). */
void pgs_attribute_scratch_reserve(const pgs_scratch_host *host, pgs_attribute_scratch *scratch, VkDeviceSize size);

/* What the CPU wrote since the last flush made the GPU's. */
void pgs_attribute_scratch_flush(const pgs_scratch_host *host, pgs_attribute_scratch *scratch);

/* The arenas' references let go (at teardown). */
void pgs_scratch_arena_release(pgs_scratch_arena *arena);
void pgs_attribute_scratch_release(pgs_attribute_scratch *scratch);

/* (a buffer reference let go: for the pools) */
void pgs_scratch_buffer_release(void *buffer);

#ifdef __cplusplus
}
}
#endif

#endif
