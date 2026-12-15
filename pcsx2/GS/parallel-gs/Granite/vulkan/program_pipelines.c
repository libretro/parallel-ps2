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

/* A program's pipelines (program_pipelines.h). */

#include <string.h>

#include "program_pipelines.h"

void pgs_log(int level, const char *fmt, ...);

/* a table entry: its key first, as the insert map reads it */
typedef struct granite_program_pipeline_entry
{
	uint64_t key;
	granite_pipeline pipeline;
} granite_program_pipeline_entry;

/* (the staged set's entries are the same) */
typedef granite_program_pipeline_entry granite_program_staged_entry;

#define GRANITE_PIPELINE_ENTRY_ALIGN 8

void granite_program_pipelines_init(granite_program_pipelines *pipelines)
{
	/* (the table's first segment as the device's caches have it, so a
	 * program's pipelines rarely spill into a second) */
	granite_insert_map_init(&pipelines->table, 256);
	granite_flat_map_init(&pipelines->staged, sizeof(granite_program_staged_entry));
	/* A pipeline built ahead is staged here during play. */
	granite_flat_map_reserve(&pipelines->staged, 0);
}

typedef struct granite_program_destroy_ctx
{
	granite_program_pipelines *pipelines;
	VkDevice device;
	const struct VulkanDeviceTable *table;
} granite_program_destroy_ctx;

static void granite_program_destroy_entry(void *object, void *user)
{
	granite_program_destroy_ctx *ctx = (granite_program_destroy_ctx *)user;
	granite_program_pipeline_entry *entry = (granite_program_pipeline_entry *)object;
	ctx->table->vkDestroyPipeline(ctx->device, entry->pipeline.pipeline, NULL);
	granite_insert_map_free_object(&ctx->pipelines->table, object);
}

void granite_program_pipelines_destroy(granite_program_pipelines *pipelines, VkDevice device,
	const struct VulkanDeviceTable *table)
{
	granite_program_destroy_ctx ctx;
	size_t cursor = 0;
	granite_program_staged_entry *staged;
	/* (one taken left the set: what is here was never used) */
	while ((staged = (granite_program_staged_entry *)granite_flat_map_next(&pipelines->staged, &cursor)) != NULL)
		table->vkDestroyPipeline(device, staged->pipeline.pipeline, NULL);
	granite_flat_map_free(&pipelines->staged);
	ctx.pipelines = pipelines;
	ctx.device = device;
	ctx.table = table;
	granite_insert_map_clear(&pipelines->table, granite_program_destroy_entry, &ctx);
}

void granite_program_pipelines_reserve(granite_program_pipelines *pipelines, size_t n)
{
	granite_insert_map_reserve(&pipelines->table, n, sizeof(granite_program_pipeline_entry),
		GRANITE_PIPELINE_ENTRY_ALIGN);
	granite_flat_map_reserve(&pipelines->staged, n);
}

granite_pipeline granite_program_pipelines_get(const granite_program_pipelines *pipelines, uint64_t hash)
{
	const granite_program_pipeline_entry *entry =
		(const granite_program_pipeline_entry *)granite_insert_map_find(&pipelines->table, hash);
	granite_pipeline none;
	if (entry)
		return entry->pipeline;
	none.pipeline = VK_NULL_HANDLE;
	none.dynamic_mask = 0;
	return none;
}

granite_pipeline granite_program_pipelines_add(granite_program_pipelines *pipelines, uint64_t hash,
	granite_pipeline pipeline)
{
	granite_program_pipeline_entry *entry = (granite_program_pipeline_entry *)granite_insert_map_alloc(
		&pipelines->table, sizeof(*entry), GRANITE_PIPELINE_ENTRY_ALIGN);
	granite_program_pipeline_entry *ret;
	if (!entry)
	{
		pipeline.pipeline = VK_NULL_HANDLE;
		pipeline.dynamic_mask = 0;
		return pipeline;
	}
	entry->key = hash;
	entry->pipeline = pipeline;
	ret = (granite_program_pipeline_entry *)granite_insert_map_insert(&pipelines->table, entry, 0);
	if (ret != entry)
		granite_insert_map_free_object(&pipelines->table, entry);
	if (!ret)
	{
		pipeline.pipeline = VK_NULL_HANDLE;
		pipeline.dynamic_mask = 0;
		return pipeline;
	}
	return ret->pipeline;
}

granite_pipeline granite_program_pipelines_take_staged(granite_program_pipelines *pipelines, uint64_t hash)
{
	granite_program_staged_entry *entry =
		(granite_program_staged_entry *)granite_flat_map_find(&pipelines->staged, hash);
	granite_pipeline pipeline;
	if (!entry)
	{
		pipeline.pipeline = VK_NULL_HANDLE;
		pipeline.dynamic_mask = 0;
		return pipeline;
	}
	pipeline = entry->pipeline;
	granite_flat_map_erase(&pipelines->staged, hash);
	return pipeline;
}

void granite_program_pipelines_stage(granite_program_pipelines *pipelines, uint64_t hash,
	granite_pipeline pipeline, VkDevice device, const struct VulkanDeviceTable *table)
{
	int created;
	granite_program_staged_entry *entry;
	if (granite_program_pipelines_has(pipelines, hash))
	{
		table->vkDestroyPipeline(device, pipeline.pipeline, NULL);
		return;
	}
	entry = (granite_program_staged_entry *)granite_flat_map_insert(&pipelines->staged, hash, &created);
	if (entry)
		entry->pipeline = pipeline;
	else
		table->vkDestroyPipeline(device, pipeline.pipeline, NULL);
}

int granite_program_pipelines_has(const granite_program_pipelines *pipelines, uint64_t hash)
{
	return granite_insert_map_find(&pipelines->table, hash) != NULL ||
	       granite_flat_map_find(&pipelines->staged, hash) != NULL;
}

int granite_pipeline_can_fail_on_compile(int cache_control, int broken_cache_control)
{
	return cache_control && !broken_cache_control;
}

granite_pipeline granite_pipeline_create(const struct VulkanDeviceTable *table, VkDevice device,
	VkPipelineCache cache, int graphics, const void *info, uint32_t dynamic_mask,
	granite_program_pipelines *pipelines, uint64_t hash)
{
	granite_pipeline made;
	VkResult res;
	made.pipeline = VK_NULL_HANDLE;
	made.dynamic_mask = dynamic_mask;

	if (graphics)
		res = table->vkCreateGraphicsPipelines(device, cache, 1, (const VkGraphicsPipelineCreateInfo *)info, NULL,
			&made.pipeline);
	else
		res = table->vkCreateComputePipelines(device, cache, 1, (const VkComputePipelineCreateInfo *)info, NULL,
			&made.pipeline);

	if (res != VK_SUCCESS || made.pipeline == VK_NULL_HANDLE)
	{
		/* (VK_PIPELINE_COMPILE_REQUIRED is a success code) */
		if (res < 0)
			pgs_log(3, graphics ? "Failed to create graphics pipeline!\n" : "Failed to create compute pipeline!\n");
		made.pipeline = VK_NULL_HANDLE;
		made.dynamic_mask = 0;
		return made;
	}

	if (pipelines)
	{
		const granite_pipeline kept = granite_program_pipelines_add(pipelines, hash, made);
		if (kept.pipeline != made.pipeline)
			table->vkDestroyPipeline(device, made.pipeline, NULL);
		return kept;
	}
	return made;
}
