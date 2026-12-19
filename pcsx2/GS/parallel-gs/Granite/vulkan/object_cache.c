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


#include <string.h>

#include "object_cache.h"
#include "render_pass.h"
#include "../util/hash.h"
#include "../util/logging.h"

void granite_object_caches_init(granite_object_caches *caches)
{
	memset(caches, 0, sizeof(*caches));
	granite_insert_map_init(&caches->shaders, 256);
	granite_insert_map_init(&caches->programs, 256);
	granite_insert_map_init(&caches->layouts, 256);
	granite_insert_map_init(&caches->set_allocators, 256);
	granite_insert_map_init(&caches->render_passes, 256);
	caches->num_threads = 1;
	caches->num_frames = 1;
}

void granite_object_caches_set_device(granite_object_caches *caches, VkDevice device,
	const struct VulkanDeviceTable *table, uint32_t num_threads, int descriptor_indexing, int push_descriptor,
	int pool_overallocation)
{
	caches->device = device;
	caches->table = table;
	caches->num_threads = num_threads;
	caches->descriptor_indexing = descriptor_indexing;
	caches->push_descriptor = push_descriptor;
	caches->pool_overallocation = pool_overallocation;
}

/* --- destroying ---------------------------------------------------------- */

static void granite_shader_destroy(void *object, void *user)
{
	granite_object_caches *caches = (granite_object_caches *)user;
	granite_shader *shader = (granite_shader *)object;
	granite_shader_module_destroy(caches->device, caches->table, shader->module);
	granite_insert_map_free_object(&caches->shaders, object);
}

static void granite_program_destroy(void *object, void *user)
{
	granite_object_caches *caches = (granite_object_caches *)user;
	granite_program *program = (granite_program *)object;
	granite_program_pipelines_destroy(&program->pipelines, caches->device, caches->table);
	granite_insert_map_free_object(&caches->programs, object);
}

static void granite_layout_destroy(void *object, void *user)
{
	granite_object_caches *caches = (granite_object_caches *)user;
	granite_layout *layout = (granite_layout *)object;
	granite_pipeline_layout_destroy(caches->device, caches->table, &layout->pipeline_layout);
	granite_insert_map_free_object(&caches->layouts, object);
}

static void granite_set_allocator_destroy(void *object, void *user)
{
	granite_object_caches *caches = (granite_object_caches *)user;
	granite_set_allocator *allocator = (granite_set_allocator *)object;
	granite_descriptor_allocator_deinit(&allocator->allocator);
	granite_insert_map_free_object(&caches->set_allocators, object);
}

static void granite_render_pass_object_destroy(void *object, void *user)
{
	granite_object_caches *caches = (granite_object_caches *)user;
	granite_cached_render_pass *pass = (granite_cached_render_pass *)object;
	granite_render_pass_destroy(caches->device, caches->table, pass->render_pass);
	granite_insert_map_free_object(&caches->render_passes, object);
}

void granite_object_caches_deinit(granite_object_caches *caches)
{
	granite_insert_map_clear(&caches->programs, granite_program_destroy, caches);
	granite_insert_map_clear(&caches->shaders, granite_shader_destroy, caches);
	granite_insert_map_clear(&caches->render_passes, granite_render_pass_object_destroy, caches);
	granite_insert_map_clear(&caches->set_allocators, granite_set_allocator_destroy, caches);
	granite_insert_map_clear(&caches->layouts, granite_layout_destroy, caches);
}

/* --- making ------------------------------------------------------------- */

/* @made (hash set) into @map: the one there if another got in first,
 * @made then destroyed. */
static void *granite_caches_keep(granite_object_caches *caches, granite_insert_map *map, void *made,
	void (*destroy)(void *object, void *user))
{
	void *kept = granite_insert_map_insert(map, made, 0);
	if (kept != made)
		destroy(made, caches);
	return kept;
}

granite_shader *granite_caches_request_shader(granite_object_caches *caches, const uint32_t *data, size_t size,
	const granite_resource_layout *layout)
{
	const uint64_t hash = granite_hash_words(GRANITE_HASH_INIT, data, size);
	granite_shader *shader = (granite_shader *)granite_insert_map_find(&caches->shaders, hash);
	if (shader)
		return shader;

	shader = (granite_shader *)granite_insert_map_alloc(&caches->shaders, sizeof(*shader), sizeof(void *));
	if (!shader)
		return NULL;
	memset(shader, 0, sizeof(*shader));
	shader->hash = hash;
	shader->module = granite_shader_module_create(caches->device, caches->table, data, size);
	if (layout)
		shader->layout = *layout;
	if (shader->layout.bindless_set_mask != 0 && !caches->descriptor_indexing)
		pgs_log(3, "Sufficient features for descriptor indexing is not supported on this device.\n");
	return (granite_shader *)granite_caches_keep(caches, &caches->shaders, shader, granite_shader_destroy);
}

granite_set_allocator *granite_caches_request_set_allocator(granite_object_caches *caches,
	const granite_set_layout *set, const uint32_t *stages_for_bindings)
{
	const uint64_t hash = granite_set_allocator_hash(set, stages_for_bindings);
	granite_set_allocator *allocator =
		(granite_set_allocator *)granite_insert_map_find(&caches->set_allocators, hash);
	if (allocator)
		return allocator;

	allocator = (granite_set_allocator *)granite_insert_map_alloc(&caches->set_allocators, sizeof(*allocator),
	                                                              sizeof(void *));
	if (!allocator)
		return NULL;
	memset(allocator, 0, sizeof(*allocator));
	allocator->hash = hash;
	if (!granite_descriptor_allocator_init(&allocator->allocator, caches->device, caches->table, set,
	                                       stages_for_bindings, caches->num_threads, caches->num_frames,
	                                       caches->descriptor_indexing, caches->push_descriptor,
	                                       caches->pool_overallocation))
		pgs_log(3, "No room for the descriptor set states.\n");
	return (granite_set_allocator *)granite_caches_keep(caches, &caches->set_allocators, allocator,
	                                                     granite_set_allocator_destroy);
}

const granite_layout *granite_caches_request_layout(granite_object_caches *caches,
	const granite_combined_layout *combined)
{
	VkDescriptorSetLayout pool_layouts[GRANITE_NUM_DESCRIPTOR_SETS];
	VkDescriptorSetLayout push_layouts[GRANITE_NUM_DESCRIPTOR_SETS];
	granite_descriptor_allocator *allocators[GRANITE_NUM_DESCRIPTOR_SETS];
	const uint64_t hash = granite_combined_layout_hash(combined);
	granite_layout *layout = (granite_layout *)granite_insert_map_find(&caches->layouts, hash);
	unsigned i;
	if (layout)
		return layout;

	layout = (granite_layout *)granite_insert_map_alloc(&caches->layouts, sizeof(*layout), sizeof(void *));
	if (!layout)
		return NULL;
	memset(layout, 0, sizeof(*layout));
	layout->hash = hash;
	layout->layout = *combined;
	for (i = 0; i < GRANITE_NUM_DESCRIPTOR_SETS; i++)
	{
		granite_set_allocator *set_allocator = granite_caches_request_set_allocator(
			caches, &layout->layout.sets[i], layout->layout.stages_for_bindings[i]);
		layout->set_allocators[i] = set_allocator;
		pool_layouts[i] = set_allocator ? set_allocator->allocator.set_layout_pool : VK_NULL_HANDLE;
		push_layouts[i] = set_allocator ? set_allocator->allocator.set_layout_push : VK_NULL_HANDLE;
		allocators[i] = set_allocator ? &set_allocator->allocator : NULL;
	}
	granite_pipeline_layout_create(caches->device, caches->table, layout->layout.descriptor_set_mask,
	                               layout->layout.bindless_descriptor_set_mask, pool_layouts, push_layouts,
	                               layout->layout.sets, layout->layout.stages_for_sets,
	                               &layout->layout.push_constant_range, &layout->pipeline_layout);
	granite_binder_layout_init(&layout->binder_layout, hash, layout->layout.push_constant_layout_hash,
	                           &layout->pipeline_layout, allocators, layout->layout.descriptor_set_mask,
	                           layout->layout.bindless_descriptor_set_mask);
	return (const granite_layout *)granite_caches_keep(caches, &caches->layouts, layout, granite_layout_destroy);
}

granite_program *granite_caches_request_program(granite_object_caches *caches, granite_shader *compute,
	granite_shader *vertex, granite_shader *fragment)
{
	const granite_resource_layout *stages[GRANITE_NUM_SHADER_STAGES_ALL];
	granite_combined_layout combined;
	granite_program *program;
	uint64_t hash;
	unsigned i;

	if (compute)
		hash = granite_program_hash(compute->hash, 0, 0);
	else if (vertex && fragment)
		hash = granite_program_hash(vertex->hash, fragment->hash, 1);
	else
		return NULL;

	program = (granite_program *)granite_insert_map_find(&caches->programs, hash);
	if (program)
		return program;

	program = (granite_program *)granite_insert_map_alloc(&caches->programs, sizeof(*program), sizeof(void *));
	if (!program)
		return NULL;
	memset(program, 0, sizeof(*program));
	program->hash = hash;
	if (compute)
		program->shaders[GRANITE_SHADER_STAGE_COMPUTE] = compute;
	else
	{
		program->shaders[GRANITE_SHADER_STAGE_VERTEX] = vertex;
		program->shaders[GRANITE_SHADER_STAGE_FRAGMENT] = fragment;
	}
	granite_program_pipelines_init(&program->pipelines);

	/* its layout from its shaders' (resource_layout.c) */
	for (i = 0; i < GRANITE_NUM_SHADER_STAGES_ALL; i++)
		stages[i] = program->shaders[i] ? &program->shaders[i]->layout : NULL;
	granite_combined_layout_merge(&combined, stages);
	program->layout = granite_caches_request_layout(caches, &combined);
	return (granite_program *)granite_caches_keep(caches, &caches->programs, program, granite_program_destroy);
}

const granite_cached_render_pass *granite_caches_request_render_pass(granite_object_caches *caches,
	uint32_t num_color, const uint32_t *formats, const uint32_t *samples, uint32_t clear_mask, uint32_t load_mask,
	uint32_t store_mask, int compatible)
{
	/* (the formats as values at their own width: VkFormat is never
	 * negative, so each hashes as its u32) */
	uint64_t hash = GRANITE_HASH_INIT;
	granite_cached_render_pass *pass;
	uint32_t i;

	for (i = 0; i < num_color; i++)
		hash = granite_hash_u32(hash, formats[i]);
	hash = granite_hash_u32(hash, num_color);
	/* compatible passes do not care about load and store */
	if (!compatible)
	{
		hash = granite_hash_u32(hash, clear_mask);
		hash = granite_hash_u32(hash, load_mask);
		hash = granite_hash_u32(hash, store_mask);
	}

	pass = (granite_cached_render_pass *)granite_insert_map_find(&caches->render_passes, hash);
	if (pass)
		return pass;
	if (!num_color || num_color > GRANITE_RECORD_ATTACHMENTS)
		return NULL;

	pass = (granite_cached_render_pass *)granite_insert_map_alloc(&caches->render_passes, sizeof(*pass),
	                                                              sizeof(void *));
	if (!pass)
		return NULL;
	memset(pass, 0, sizeof(*pass));
	pass->hash = hash;
	pass->signature.num_color = num_color;
	for (i = 0; i < num_color; i++)
	{
		pass->signature.formats[i] = formats[i];
		pass->signature.samples[i] = samples[i];
	}
	pass->samples = samples[0];
	pass->render_pass = granite_render_pass_create(caches->device, caches->table, num_color,
	                                               pass->signature.formats, pass->signature.samples, clear_mask,
	                                               load_mask, store_mask);
	if (pass->render_pass == VK_NULL_HANDLE)
		pgs_log(3, "Failed to create render pass.");
	return (const granite_cached_render_pass *)granite_caches_keep(caches, &caches->render_passes, pass,
	                                                               granite_render_pass_object_destroy);
}

struct granite_caches_frame
{
	const granite_object_caches *caches;
	uint32_t frame_index;
	int ok;
};

static void granite_set_allocator_begin_frame(void *object, void *user)
{
	struct granite_caches_frame *frame = (struct granite_caches_frame *)user;
	granite_set_allocator *allocator = (granite_set_allocator *)object;
	if (!granite_descriptor_allocator_begin_frame(&allocator->allocator, frame->caches->num_threads,
	                                              frame->caches->num_frames, frame->frame_index))
	{
		pgs_log(3, "No room for the descriptor set states.\n");
		frame->ok = 0;
	}
}

int granite_caches_begin_frame(granite_object_caches *caches, uint32_t frame_index)
{
	struct granite_caches_frame frame;
	frame.caches = caches;
	frame.frame_index = frame_index;
	frame.ok = 1;
	granite_insert_map_for_each(&caches->set_allocators, granite_set_allocator_begin_frame, &frame);
	return frame.ok;
}
