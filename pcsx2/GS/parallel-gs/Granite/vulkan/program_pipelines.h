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

#ifndef GRANITE_PROGRAM_PIPELINES_H
#define GRANITE_PROGRAM_PIPELINES_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif
#include "insert_map.h"
#include "flat_map.h"

/* A program's pipelines (program_pipelines.c), by their pipeline key
 * (pipeline_hash.c):
 * - the table: lock-free, read and added to from any thread, never
 *   emptied before the program goes;
 * - the staged set: pipelines built ahead and handed over by the device,
 *   waiting until the recording thread misses on one and moves it into
 *   the table. That thread's alone: nothing locks. */

typedef struct granite_pipeline
{
	VkPipeline pipeline;
	/* the dynamic state it leaves to the command buffer */
	uint32_t dynamic_mask;
} granite_pipeline;

typedef struct granite_program_pipelines
{
	granite_insert_map table;
	granite_flat_map staged;
} granite_program_pipelines;

#ifdef __cplusplus
extern "C" {
#endif

void granite_program_pipelines_init(granite_program_pipelines *pipelines);

/* Every pipeline destroyed, and the room freed. */
void granite_program_pipelines_destroy(granite_program_pipelines *pipelines, VkDevice device,
	const struct VulkanDeviceTable *table);

/* Room for @n pipelines in the table and the staged set, made now, so the
 * ones built ahead go in during play without allocating. Before any is
 * built. */
void granite_program_pipelines_reserve(granite_program_pipelines *pipelines, size_t n);

/* The table's pipeline for @hash, or a null one. */
granite_pipeline granite_program_pipelines_get(const granite_program_pipelines *pipelines, uint64_t hash);

/* Adds @pipeline to the table: returns it, or the one already there for
 * @hash (then @pipeline is the caller's to destroy). A null one when out
 * of memory. */
granite_pipeline granite_program_pipelines_add(granite_program_pipelines *pipelines, uint64_t hash,
	granite_pipeline pipeline);

/* The staged pipeline for @hash, taken out of the staged set, or a null
 * one. */
granite_pipeline granite_program_pipelines_take_staged(granite_program_pipelines *pipelines, uint64_t hash);

/* Keeps @pipeline for a later miss, or destroys it when the table or the
 * staged set already has one for @hash. */
void granite_program_pipelines_stage(granite_program_pipelines *pipelines, uint64_t hash,
	granite_pipeline pipeline, VkDevice device, const struct VulkanDeviceTable *table);

/* Whether the table or the staged set has one for @hash. */
int granite_program_pipelines_has(const granite_program_pipelines *pipelines, uint64_t hash);

/* Whether a build may be told to fail rather than compile
 * (VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT): only where
 * the device has pipeline creation cache control and it works. Without,
 * a build asked not to compile is not tried at all. */
int granite_pipeline_can_fail_on_compile(int cache_control, int broken_cache_control);

/* The pipeline @info describes made (a VkGraphicsPipelineCreateInfo for
 * @graphics, else a VkComputePipelineCreateInfo), with @dynamic_mask the
 * dynamic state it leaves to the command buffer. With @pipelines (a
 * program's table), it goes in under @hash: when another thread put one
 * there first, that one is returned and this one destroyed. Without (built
 * ahead, for the device to hand over), it is returned as made. None
 * (VK_NULL_HANDLE) when the driver made none; an error is logged unless it
 * only refused to compile. */
granite_pipeline granite_pipeline_create(const struct VulkanDeviceTable *table, VkDevice device,
	VkPipelineCache cache, int graphics, const void *info, uint32_t dynamic_mask,
	granite_program_pipelines *pipelines, uint64_t hash);

#ifdef __cplusplus
}
#endif

#endif
