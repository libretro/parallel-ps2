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


#ifndef GRANITE_OBJECT_CACHE_H
#define GRANITE_OBJECT_CACHE_H

#include "vulkan_headers.h"
#include "granite_limits.h"
#include "resource_layout.h"
#include "descriptor_set.h"
#include "descriptor_binder.h"
#include "pipeline_layout.h"
#include "program_pipelines.h"
#include "pipeline_records.h"
#include "insert_map.h"

/* A program's shader slots, in Vulkan's stage order. */
#define GRANITE_SHADER_STAGE_VERTEX 0
#define GRANITE_SHADER_STAGE_FRAGMENT 4
#define GRANITE_SHADER_STAGE_COMPUTE 5

/* The device's cached objects. Each is found by its hash, its first
 * member, which the insert map reads in place; once made it stays until
 * the caches go. */

/* A shader module and what it binds. */
typedef struct granite_shader
{
	uint64_t hash;
	VkShaderModule module;
	granite_resource_layout layout;
} granite_shader;

/* A descriptor set layout's allocator. */
typedef struct granite_set_allocator
{
	uint64_t hash;
	granite_descriptor_allocator allocator;
} granite_set_allocator;

/* A pipeline layout: what its shaders bind together, the sets' allocators,
 * and what it means to a command buffer's descriptor binder. */
typedef struct granite_layout
{
	uint64_t hash;
	granite_combined_layout layout;
	granite_set_allocator *set_allocators[GRANITE_NUM_DESCRIPTOR_SETS];
	granite_pipeline_layout pipeline_layout; /* (pipeline_layout.c makes it) */
	granite_binder_layout binder_layout;
} granite_layout;

/* A program: its shaders, its layout, and its pipelines (the table and
 * the staged set, program_pipelines.c). */
typedef struct granite_program
{
	uint64_t hash;
	granite_shader *shaders[GRANITE_NUM_SHADER_STAGES_ALL];
	const granite_layout *layout;
	granite_program_pipelines pipelines;
} granite_program;

/* A render pass of one subpass to colour attachments, and what a
 * compatible one is made from. */
typedef struct granite_cached_render_pass
{
	uint64_t hash;
	VkRenderPass render_pass;
	granite_render_pass_signature signature;
	uint32_t samples;
} granite_cached_render_pass;

/* The caches and what making their objects needs. Lookups and inserts
 * never wait (insert_map.h); an object two threads make at once is kept
 * once and the other destroyed. */
typedef struct granite_object_caches
{
	granite_insert_map shaders;
	granite_insert_map programs;
	granite_insert_map layouts;
	granite_insert_map set_allocators;
	granite_insert_map render_passes;

	VkDevice device;
	const struct VulkanDeviceTable *table;
	uint32_t num_threads;          /* the device's thread indices */
	uint32_t num_frames;           /* its frame contexts */
	int descriptor_indexing;
	int push_descriptor;
	int pool_overallocation;
} granite_object_caches;

#ifdef __cplusplus
extern "C" {
#endif

/* Empty caches; nothing made until the device is set (_set_device). */
void granite_object_caches_init(granite_object_caches *caches);
void granite_object_caches_set_device(granite_object_caches *caches, VkDevice device,
	const struct VulkanDeviceTable *table, uint32_t num_threads, int descriptor_indexing, int push_descriptor,
	int pool_overallocation);
/* Every object destroyed: programs, shaders, render passes, allocators,
 * layouts, in that order. No lookup or insert may run alongside. */
void granite_object_caches_deinit(granite_object_caches *caches);

/* The shader for @data (@size bytes), made with @layout (or binding
 * nothing) when there is none. NULL when there is no room. */
granite_shader *granite_caches_request_shader(granite_object_caches *caches, const uint32_t *data, size_t size,
	const granite_resource_layout *layout);
/* The compute program of @compute, or the graphics one of @vertex and
 * @fragment (@compute NULL); its layout made from its shaders'. NULL
 * for a missing shader or no room. */
granite_program *granite_caches_request_program(granite_object_caches *caches, granite_shader *compute,
	granite_shader *vertex, granite_shader *fragment);
const granite_layout *granite_caches_request_layout(granite_object_caches *caches,
	const granite_combined_layout *layout);
granite_set_allocator *granite_caches_request_set_allocator(granite_object_caches *caches,
	const granite_set_layout *set, const uint32_t *stages_for_bindings);
/* The render pass to @num_color attachments of @formats and @samples;
 * with @compatible, one for any clear, load and store (the first one made
 * for these formats). */
const granite_cached_render_pass *granite_caches_request_render_pass(granite_object_caches *caches,
	uint32_t num_color, const uint32_t *formats, const uint32_t *samples, uint32_t clear_mask, uint32_t load_mask,
	uint32_t store_mask, int compatible);

/* A frame starting: every set allocator's states for it (0 when there
 * was no room for one). */
int granite_caches_begin_frame(granite_object_caches *caches, uint32_t frame_index);

#ifdef __cplusplus
}
#endif

#endif
