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


/* The device: see device.h. MSVC C89. */

#include <stdlib.h>
#include <string.h>

#include "device.h"
#include "cmdbuf_handles.h"
#include "render_pass.h"
#include "pipeline_cache.h"
#include "resource_layout.h"
#include "image_format.h"
#include "memory_select.h"
#include "program_pipelines.h"
#include "../util/logging.h"
#include "../util/thread_id.h"
#include "../util/owned.h"

#ifdef GRANITE_OWNERSHIP_CHECK
granite_owned_state granite_owned;
#endif

#ifdef ENABLE_PCSX2_PROFILER
void pcsx2_profile_pipeline_handover(void);
#endif

#define GRANITE_ALIGNOF(T) offsetof(struct { char c; T t; }, t)

static uint64_t granite_device_cookie(granite_device *d)
{
	/* (the lower bits kept for special purposes) */
	return (uint64_t)retro_atomic_fetch_add_64(&d->cookie, 32) + 32;
}

/* --- what goes back to the frame's lists (any thread, no lock) --------- */

static void granite_device_hand_back(granite_device *d, granite_deferred_list *list, const void *value)
{
	granite_deferred_list_push(list, value);
	(void)d;
}

/* The last reference to a buffer or image gone (granite_handles.h): what
 * it holds goes to the frame's lists, destroyed once the GPU is done, and
 * its slot back to the pool. */
static void granite_device_retire_buffer(void *self, granite_buffer_handle *handle)
{
	granite_device *d = (granite_device *)self;
	granite_retired_buffer retired;
	retired.buffer = handle->state.buffer;
	retired.alloc = handle->state.alloc;
	granite_device_hand_back(d, &d->frames.handed_back.buffers, &retired);
	granite_slot_pool_give(&d->buffers, handle);
}

static void granite_device_retire_image(void *self, granite_image_handle *handle)
{
	granite_device *d = (granite_device *)self;
	granite_retired_image retired;
	unsigned i;
	retired.image = handle->state.image;
	retired.alloc = handle->state.alloc;
	granite_device_hand_back(d, &d->frames.handed_back.images, &retired);
	if (handle->framebuffer != VK_NULL_HANDLE)
		granite_device_hand_back(d, &d->frames.handed_back.framebuffers, &handle->framebuffer);
	if (handle->views.view != VK_NULL_HANDLE)
		granite_device_hand_back(d, &d->frames.handed_back.image_views, &handle->views.view);
	for (i = 0; i < handle->views.mip_view_count; i++)
		if (handle->views.mip_views[i] != VK_NULL_HANDLE)
			granite_device_hand_back(d, &d->frames.handed_back.image_views, &handle->views.mip_views[i]);
	granite_slot_pool_give(&d->images, handle);
}

/* --- the hooks command buffers and upload blocks reach the device by -- */

static void granite_device_stage_built(void *program, uint64_t hash, granite_pipeline pipeline, void *self)
{
	granite_device_stage_pipeline((granite_device *)self, (granite_program *)program, hash, pipeline);
}

static void granite_device_hook_collect(void *self)
{
	granite_device_collect_built_pipelines((granite_device *)self);
}

static void granite_device_hook_record_compute(void *self, const granite_pipeline_compile *compile)
{
	granite_device_record_compute_pipeline((granite_device *)self, compile);
}

static void granite_device_hook_record_graphics(void *self, const granite_pipeline_compile *compile)
{
	granite_device_record_graphics_pipeline((granite_device *)self, compile);
}

static void granite_device_hook_request_block(void *self, granite_buffer_block *block, VkDeviceSize size,
	int staging)
{
	granite_device *d = (granite_device *)self;
	granite_frame *frame = granite_frames_current(&d->frames);
	if (!granite_buffer_block_request(&d->block_host, block, size, staging ? &d->staging : &d->ubo,
	                                  staging ? &frame->staging_blocks : &frame->ubo_blocks))
		pgs_log(3, "No room to keep a used upload block: let go early.\n");
}

static granite_buffer_handle *granite_device_block_create(void *self, const struct granite_buffer_info *info)
{
	granite_device *d = (granite_device *)self;
	granite_buffer_handle *buffer = granite_device_create_buffer(d, info, NULL);
	if (buffer)
		granite_device_name_buffer(d, buffer, "chain-allocated-block");
	return buffer;
}

static void *granite_device_block_map(void *self, granite_buffer_handle *buffer)
{
	/* (fails unless the memory is host visible) */
	return granite_device_map_buffer((granite_device *)self, buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT);
}

static void granite_device_block_unmap(void *self, granite_buffer_handle *buffer)
{
	granite_device_unmap_buffer((granite_device *)self, buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT);
}

/* --- life ---------------------------------------------------------------- */

void granite_device_init(granite_device *d)
{
	memset(d, 0, sizeof(*d));
	d->num_thread_indices = 1;
	granite_device_features_init(&d->ext);
	granite_queue_info_init(&d->queue_info);
	granite_slot_pool_init(&d->buffers, sizeof(granite_buffer_handle), GRANITE_ALIGNOF(granite_buffer_handle));
	granite_slot_pool_init(&d->images, sizeof(granite_image_handle), GRANITE_ALIGNOF(granite_image_handle));
	granite_slot_pool_init(&d->bindless_pools, sizeof(granite_bindless_pool), GRANITE_ALIGNOF(granite_bindless_pool));
	d->records = granite_pipeline_records_create();
	granite_object_caches_init(&d->caches);
	d->handle_owner.device = d;
	d->handle_owner.retire_buffer = granite_device_retire_buffer;
	d->handle_owner.retire_image = granite_device_retire_image;
	retro_atomic_64_init(&d->cookie, 0);
	if (!granite_frames_init(&d->frames))
		pgs_log(3, "No room for the frame contexts' state.\n");
	/* (what wait_idle empties and the caches told of each frame: the
	 * device's own, set up later) */
	d->frames.memory = &d->memory;
	d->frames.ubo = &d->ubo;
	d->frames.staging = &d->staging;
	d->frames.caches = &d->caches;
	d->frames.builder = &d->pipeline_builder;
	d->frames.hooks = &d->cmdbuf_hooks;
	d->frames.stock_samplers = d->stock_samplers;
	d->frames.submitter.sync = &d->sync;
}

static void granite_device_deinit_timelines(granite_device *d)
{
	unsigned i, q;
	for (q = 0; q < GRANITE_QUEUE_COUNT; q++)
	{
		granite_queue_state *data = &d->frames.submitter.queue[q];
		if (data->timeline_semaphore != VK_NULL_HANDLE)
			d->table->vkDestroySemaphore(d->device, data->timeline_semaphore, NULL);
		data->timeline_semaphore = VK_NULL_HANDLE;
	}

	/* (none waited for after they are gone) */
	for (i = 0; i < d->frames.num_frames; i++)
		for (q = 0; q < GRANITE_QUEUE_COUNT; q++)
		{
			d->frames.frames[i].timeline_fences[q] = 0;
			d->frames.frames[i].timeline_semaphores[q] = VK_NULL_HANDLE;
		}
}

void granite_device_free(granite_device *d)
{
	unsigned i;

	/* (whoever opened it has joined its builders by now) */
	granite_device_close_pipeline_handoff(d);

	granite_device_wait_idle(d);

	for (i = 0; i < GRANITE_STOCK_SAMPLER_COUNT; i++)
		if (d->stock_samplers[i] != VK_NULL_HANDLE)
			d->table->vkDestroySampler(d->device, d->stock_samplers[i], NULL);

	if (d->table)
	{
		d->table->vkDestroyPipelineCache(d->device, d->pipeline_cache, NULL);
		granite_device_deinit_timelines(d);
	}
	granite_pipeline_records_free(d->records);
	d->records = NULL;

	/* (the frames reach the managers, let go after them) */
	granite_frames_free(&d->frames);
	granite_object_caches_deinit(&d->caches);

	granite_buffer_pool_deinit(&d->staging);
	granite_buffer_pool_deinit(&d->ubo);
	granite_sync_pool_deinit(&d->sync);
	granite_device_allocator_deinit(&d->memory);

	granite_slot_pool_clear(&d->buffers);
	granite_slot_pool_clear(&d->images);
	granite_slot_pool_clear(&d->bindless_pools);
}

static void granite_device_init_workarounds(granite_device *d)
{
	d->broken_pipeline_cache_control = 0;

#ifndef __APPLE__
	/* Pipeline cache control hangs Pascal cards (parallel-rdp found it):
	 * mesh shaders are the sentinel, as Pascal does not expose them (the
	 * extension only looked for, never enabled). */
	if (d->ext.driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY &&
	    (VK_VERSION_MAJOR(d->gpu_props.driverVersion) < 535 || !d->ext.exposes_mesh_shader))
	{
		pgs_log(2, "Disabling pipeline cache control.\n");
		d->broken_pipeline_cache_control = 1;
	}
	else if (d->ext.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY_KHR)
	{
		/* (broken there too: compilation stutter) */
		pgs_log(2, "Disabling pipeline cache control.\n");
		d->broken_pipeline_cache_control = 1;
	}
#endif

	if (d->ext.supports_tooling_info && vkGetPhysicalDeviceToolPropertiesEXT)
	{
		uint32_t count = 0, i;
		VkPhysicalDeviceToolPropertiesEXT *tools;
		vkGetPhysicalDeviceToolPropertiesEXT(d->gpu, &count, NULL);
		tools = (VkPhysicalDeviceToolPropertiesEXT *)calloc(count ? count : 1, sizeof(*tools));
		if (!tools)
			return;
		for (i = 0; i < count; i++)
			tools[i].sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TOOL_PROPERTIES_EXT;
		vkGetPhysicalDeviceToolPropertiesEXT(d->gpu, &count, tools);
		for (i = 0; i < count; i++)
		{
			pgs_log(1, "  Detected attached tool:\n");
			pgs_log(1, "    Name: %s\n", tools[i].name);
			pgs_log(1, "    Description: %s\n", tools[i].description);
			pgs_log(1, "    Version: %s\n", tools[i].version);
			if (!d->debug_marker_sensitive && (tools[i].purposes & VK_TOOL_PURPOSE_DEBUG_MARKERS_BIT_EXT) != 0)
			{
				pgs_log(1, "Detected tool which cares about debug markers.\n");
				d->debug_marker_sensitive = 1;
			}
		}
		free(tools);
	}
}

static void granite_device_init_timelines(granite_device *d)
{
	VkSemaphoreTypeCreateInfo type_info;
	VkSemaphoreCreateInfo info;
	unsigned i;

	/* (what the submissions go through, the device's) */
	d->frames.submitter.table = d->table;
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		d->frames.submitter.queues[i] = d->queue_info.queues[i];
	d->frames.submitter.timeline = d->ext.vk12_features.timelineSemaphore;
	/* (how command buffers record: the device's subgroup size range, as
	 * pipeline creation depends on it implicitly and so it is in the
	 * key, and whether a tool reads debug markers) */
	d->frames.subgroup_tag = (d->ext.vk13_props.minSubgroupSize << 0) | (d->ext.vk13_props.maxSubgroupSize << 8);
	d->frames.debug_markers = d->debug_marker_sensitive;

	if (!d->ext.vk12_features.timelineSemaphore)
		return;

	memset(&type_info, 0, sizeof(type_info));
	memset(&info, 0, sizeof(info));
	type_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
	type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	info.pNext = &type_info;
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		if (d->table->vkCreateSemaphore(d->device, &info, NULL, &d->frames.submitter.queue[i].timeline_semaphore) !=
		    VK_SUCCESS)
			pgs_log(3, "Failed to create timeline semaphore.\n");
}

static void granite_device_init_stock_samplers(granite_device *d)
{
	unsigned i;
	for (i = 0; i < GRANITE_STOCK_SAMPLER_COUNT; i++)
	{
		const int linear = i == GRANITE_STOCK_SAMPLER_LINEAR_CLAMP || i == GRANITE_STOCK_SAMPLER_LINEAR_WRAP;
		const int wrap = i == GRANITE_STOCK_SAMPLER_NEAREST_WRAP || i == GRANITE_STOCK_SAMPLER_LINEAR_WRAP;
		const VkSamplerAddressMode address = wrap ? VK_SAMPLER_ADDRESS_MODE_REPEAT :
		                                     VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		VkSamplerCreateInfo info;
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		info.magFilter = info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		info.addressModeU = info.addressModeV = info.addressModeW = address;
		info.maxAnisotropy = 1.0f;
		info.maxLod = VK_LOD_CLAMP_NONE;
		if (d->stock_samplers[i] == VK_NULL_HANDLE &&
		    d->table->vkCreateSampler(d->device, &info, NULL, &d->stock_samplers[i]) != VK_SUCCESS)
			d->stock_samplers[i] = VK_NULL_HANDLE;
	}
}

static VkDeviceSize granite_max_size(VkDeviceSize a, VkDeviceSize b)
{
	return a > b ? a : b;
}

void granite_device_set_context(granite_device *d, const granite_context *context)
{
	d->table = &context->device_table;

	granite_thread_index_register(0);
	d->instance = context->instance;
	d->gpu = context->gpu;
	d->device = context->device;
	d->num_thread_indices = context->num_thread_indices;
	d->queue_info = context->queue_info;
	d->mem_props = context->mem_props;
	d->gpu_props = context->gpu_props;
	d->ext = context->ext;

	granite_object_caches_set_device(&d->caches, d->device, d->table, d->num_thread_indices,
	                                 d->ext.vk12_features.descriptorIndexing, d->ext.vk14_features.pushDescriptor,
	                                 d->ext.descriptor_pool_overallocation_features.descriptorPoolOverallocation ==
	                                         VK_TRUE);

	granite_device_init_workarounds(d);

	/* (what command buffers build pipelines with and reach back through) */
	d->pipeline_builder.table = d->table;
	d->pipeline_builder.device = d->device;
	granite_device_subgroup_caps(d, &d->pipeline_builder.caps);
	d->pipeline_builder.can_fail_on_compile = granite_pipeline_can_fail_on_compile(
		d->ext.vk13_features.pipelineCreationCacheControl, d->broken_pipeline_cache_control);
	d->cmdbuf_hooks.device = d;
	d->cmdbuf_hooks.collect_built_pipelines = granite_device_hook_collect;
	d->cmdbuf_hooks.record_compute = granite_device_hook_record_compute;
	d->cmdbuf_hooks.record_graphics = granite_device_hook_record_graphics;
	d->cmdbuf_hooks.request_block = granite_device_hook_request_block;
	d->block_host.create = granite_device_block_create;
	d->block_host.map = granite_device_block_map;
	d->block_host.unmap = granite_device_block_unmap;
	d->block_host.user = d;

	granite_device_init_timelines(d);
	/* (by default, double buffered between CPU and GPU) */
	granite_device_init_frame_contexts(d, 2);

	granite_device_allocator_init(&d->memory, d->device, d->gpu, d->table, &d->mem_props,
	                              d->gpu_props.limits.nonCoherentAtomSize,
	                              d->ext.memory_priority_features.memoryPriority,
	                              d->ext.vk12_features.bufferDeviceAddress, d->ext.supports_memory_budget);
	granite_sync_pool_init(&d->sync, d->device, d->table->vkCreateFence, d->table->vkDestroyFence,
	                       d->table->vkCreateSemaphore, d->table->vkDestroySemaphore);
	granite_buffer_pool_init(&d->ubo, 256 * 1024,
	                         granite_max_size(16u, d->gpu_props.limits.minUniformBufferOffsetAlignment),
	                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
	granite_buffer_pool_init(&d->staging, 64 * 1024,
	                         granite_max_size(d->gpu_props.limits.minStorageBufferOffsetAlignment,
	                                          granite_max_size(16u,
	                                                           d->gpu_props.limits.optimalBufferCopyOffsetAlignment)),
	                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

	/* (all they keep, made now: recycling never grows the lists) Host
	 * uploads a frame run to a few megabytes (a game streaming its
	 * textures every frame); the blocks they take come back for the next
	 * frame rather than being made again past the first two megabytes. */
	if (!granite_buffer_pool_set_max_retained_blocks(&d->ubo, 64) ||
	    !granite_buffer_pool_set_max_retained_blocks(&d->staging, 256))
		pgs_log(3, "No room for the retained buffer blocks.\n");

	granite_device_init_stock_samplers(d);
}

void granite_device_init_frame_contexts(granite_device *d, unsigned count)
{
	unsigned i;
	GRANITE_OWNED_ENTER();
	d->frames.device = d->device;
	d->frames.table = d->table;
	d->frames.num_threads = d->num_thread_indices;
	for (i = 0; i < GRANITE_QUEUE_COUNT; i++)
		d->frames.families[i] = d->queue_info.family_indices[i];
	if (!granite_frames_make(&d->frames, count))
		pgs_log(3, "Failed to make the frame contexts.\n");
	GRANITE_OWNED_LEAVE();
}

int granite_device_reserve_image_handles(granite_device *d, size_t n)
{
	return granite_slot_pool_reserve(&d->images, n) != 0;
}

/* --- frames and submissions ------------------------------------------------ */

void granite_device_next_frame_context(granite_device *d)
{
	GRANITE_OWNED_ENTER();
	granite_frames_next(&d->frames);
	GRANITE_OWNED_LEAVE();
}

void granite_device_wait_idle(granite_device *d)
{
	GRANITE_OWNED_ENTER();
	granite_frames_wait_idle(&d->frames);
	GRANITE_OWNED_LEAVE();
}

void granite_device_flush_frame(granite_device *d)
{
	GRANITE_OWNED_ENTER();
	granite_submitter_flush_all(&d->frames.submitter, granite_frames_current(&d->frames));
	GRANITE_OWNED_LEAVE();
}

static granite_cmdbuf *granite_device_request_command_buffer_owned(granite_device *d, unsigned queue)
{
	return granite_frames_request(&d->frames, granite_thread_index(), queue);
}

granite_cmdbuf *granite_device_request_command_buffer(granite_device *d, unsigned queue)
{
	granite_cmdbuf *ret;
	GRANITE_OWNED_ENTER();
	ret = granite_device_request_command_buffer_owned(d, queue);
	GRANITE_OWNED_LEAVE();
	return ret;
}

void granite_device_submit(granite_device *d, granite_cmdbuf **cmd, unsigned count, granite_semaphore *semaphores)
{
	GRANITE_OWNED_ENTER();
	granite_frames_submit(&d->frames, cmd, count, semaphores);
	GRANITE_OWNED_LEAVE();
}

void granite_device_submit_discard(granite_device *d, granite_cmdbuf **cmd)
{
	GRANITE_OWNED_ENTER();
	granite_frames_discard(&d->frames, cmd);
	GRANITE_OWNED_LEAVE();
}

void granite_device_submit_empty(granite_device *d, unsigned queue, granite_semaphore *semaphore)
{
	GRANITE_OWNED_ENTER();
	VK_ASSERT(!semaphore || !semaphore->timeline || semaphore->value);
	granite_submitter_submit(&d->frames.submitter, granite_frames_current(&d->frames), queue, NULL, semaphore, 0,
	                         NULL);
	GRANITE_OWNED_LEAVE();
}

void granite_device_submit_empty_signal(granite_device *d, unsigned queue, VkFence fence)
{
	granite_fence_signal signalled;
	GRANITE_OWNED_ENTER();
	VK_ASSERT(!d->ext.vk12_features.timelineSemaphore);
	memset(&signalled, 0, sizeof(signalled));
	signalled.fence = fence;
	granite_submitter_submit(&d->frames.submitter, granite_frames_current(&d->frames), queue, &signalled, NULL, 0,
	                         NULL);
	GRANITE_OWNED_LEAVE();
}

void granite_device_set_queue_lock(granite_device *d, void (*lock)(void *user), void (*unlock)(void *user),
	void *user)
{
	d->frames.submitter.lock = lock;
	d->frames.submitter.unlock = unlock;
	d->frames.submitter.lock_user = user;
}

/* (a transfer the graphics queue then sees as it was left) */
static void granite_device_submit_to_graphics(granite_device *d, granite_cmdbuf **cmd)
{
	granite_frames_submit_and_sync(&d->frames, cmd, 1u << GRANITE_QUEUE_GRAPHICS);
}

/* --- semaphores -------------------------------------------------------------- */

void granite_device_add_wait_semaphore(granite_device *d, unsigned queue, granite_semaphore semaphore,
	VkPipelineStageFlags2 stages, int flush)
{
	GRANITE_OWNED_ENTER();
	VK_ASSERT(semaphore.signalled);
	granite_frames_add_wait(&d->frames, queue, &semaphore, stages, flush);
	GRANITE_OWNED_LEAVE();
}

static granite_semaphore granite_device_request_semaphore_owned(granite_device *d, VkSemaphoreType type, VkSemaphore handle,
	int owned)
{
	return granite_frames_request_semaphore(&d->frames, type, handle, owned);
}

granite_semaphore granite_device_request_semaphore(granite_device *d, VkSemaphoreType type, VkSemaphore handle,
	int owned)
{
	granite_semaphore ret;
	GRANITE_OWNED_ENTER();
	ret = granite_device_request_semaphore_owned(d, type, handle, owned);
	GRANITE_OWNED_LEAVE();
	return ret;
}

void granite_device_release_semaphore(granite_device *d, granite_semaphore *semaphore)
{
	granite_frames_release_semaphore(&d->frames, semaphore);
}

granite_semaphore granite_device_timeline_as_binary(const granite_semaphore *timeline, uint64_t value)
{
	return granite_frames_timeline_value(timeline, value);
}

void granite_device_wait_timeline(granite_device *d, const granite_semaphore *timeline, uint64_t value)
{
	granite_frames_wait_timeline(&d->frames, timeline, value);
}

/* --- shaders, programs and pipelines --------------------------------------- */

granite_shader *granite_device_request_shader(granite_device *d, const uint32_t *code, size_t size,
	const granite_resource_layout *layout)
{
	return granite_caches_request_shader(&d->caches, code, size, layout);
}

granite_program *granite_device_request_compute_program(granite_device *d, const uint32_t *code, size_t size,
	const granite_resource_layout *layout)
{
	granite_shader *shader;
	if (!size)
		return NULL;
	shader = granite_device_request_shader(d, code, size, layout);
	return shader ? granite_caches_request_program(&d->caches, shader, NULL, NULL) : NULL;
}

granite_program *granite_device_request_program(granite_device *d, granite_shader *vertex,
	granite_shader *fragment)
{
	if (!vertex || !fragment)
		return NULL;
	return granite_caches_request_program(&d->caches, NULL, vertex, fragment);
}

void granite_device_stage_pipeline(granite_device *d, granite_program *program, granite_hash hash,
	granite_pipeline pipeline)
{
#ifdef ENABLE_PCSX2_PROFILER
	pcsx2_profile_pipeline_handover();
#endif
	granite_program_pipelines_stage(&program->pipelines, hash, pipeline, d->device, d->table);
}

int granite_device_init_pipeline_cache(granite_device *d, const uint8_t *data, size_t size)
{
	const int ok = granite_pipeline_cache_create(d->device, d->table, data, size, d->gpu_props.pipelineCacheUUID,
	                                             &d->pipeline_cache) != 0;
	/* (the cache command buffers build their pipelines with) */
	d->frames.cache = d->pipeline_cache;
	return ok;
}

size_t granite_device_pipeline_cache_size(granite_device *d)
{
	return granite_pipeline_cache_size(d->device, d->table, d->pipeline_cache);
}

int granite_device_pipeline_cache_data(granite_device *d, uint8_t *data, size_t size)
{
	return granite_pipeline_cache_write(d->device, d->table, d->pipeline_cache, d->gpu_props.pipelineCacheUUID, data,
	                                    size) != 0;
}

void granite_device_record_compute_pipeline(granite_device *d, const granite_pipeline_compile *compile)
{
	granite_compute_pipeline_record r;
	unsigned i;
	memset(&r, 0, sizeof(r));
	r.program_hash = compile->program->hash;
	r.pipeline_hash = compile->hash;
	for (i = 0; i < 3; i++)
		r.static_words[i] = compile->static_state.words[i];
	for (i = 0; i < GRANITE_NUM_USER_SPEC_CONSTANTS; i++)
		r.spec_constants[i] = compile->potential_static_state.spec_constants[i];
	r.spec_masks = compile->potential_static_state.spec_constant_mask;
	r.subgroup_size_tag = compile->subgroup_size_tag;
	granite_pipeline_records_add_compute(d->records, &r);
}

void granite_device_record_graphics_pipeline(granite_device *d, const granite_pipeline_compile *compile)
{
	granite_graphics_pipeline_record r;
	unsigned i;
	memset(&r, 0, sizeof(r));
	r.program_hash = compile->program->hash;
	r.pipeline_hash = compile->hash;
	r.render_pass_hash = compile->compatible_render_pass->hash;
	for (i = 0; i < 3; i++)
		r.static_words[i] = compile->static_state.words[i];
	for (i = 0; i < GRANITE_NUM_USER_SPEC_CONSTANTS; i++)
		r.spec_constants[i] = compile->potential_static_state.spec_constants[i];
	r.spec_masks = compile->potential_static_state.spec_constant_mask;
	r.subgroup_size_tag = compile->subgroup_size_tag;
	memcpy(r.blend_constants, compile->potential_static_state.blend_constants, sizeof(r.blend_constants));
	r.pass = compile->compatible_render_pass->signature;
	granite_pipeline_records_add_graphics(d->records, &r);
}

unsigned granite_device_compute_pipeline_records(const granite_device *d,
	const granite_compute_pipeline_record **records)
{
	return granite_pipeline_records_compute(d->records, records);
}

unsigned granite_device_graphics_pipeline_records(const granite_device *d,
	const granite_graphics_pipeline_record **records)
{
	return granite_pipeline_records_graphics(d->records, records);
}

int granite_device_resolve_compute_pipeline_record(const granite_device *d,
	const granite_compute_pipeline_record *record, granite_pipeline_compile *compile)
{
	unsigned i;
	granite_program *program = (granite_program *)granite_insert_map_find(&d->caches.programs, record->program_hash);

	if (!program || !program->shaders[GRANITE_SHADER_STAGE_COMPUTE] || !program->layout)
		return 0;
	memset(compile, 0, sizeof(*compile));
	compile->program = program;
	compile->layout = program->layout;
	for (i = 0; i < 3; i++)
		compile->static_state.words[i] = record->static_words[i];
	for (i = 0; i < GRANITE_NUM_USER_SPEC_CONSTANTS; i++)
		compile->potential_static_state.spec_constants[i] = record->spec_constants[i];
	compile->potential_static_state.spec_constant_mask = (uint8_t)(record->spec_masks & 0xff);
	compile->subgroup_size_tag = record->subgroup_size_tag;
	compile->cache = d->pipeline_cache;
	granite_pipeline_compile_hash_compute(compile);
	return compile->hash == record->pipeline_hash;
}

const granite_cached_render_pass *granite_device_request_render_pass(granite_device *d,
	const granite_render_pass_info *info, int compatible)
{
	uint32_t formats[GRANITE_NUM_ATTACHMENTS];
	uint32_t samples[GRANITE_NUM_ATTACHMENTS];
	unsigned i;
	VK_ASSERT(info->num_color_attachments && info->num_color_attachments <= GRANITE_NUM_ATTACHMENTS);
	VK_ASSERT(!(info->clear_attachments & info->load_attachments));
	for (i = 0; i < info->num_color_attachments; i++)
	{
		VK_ASSERT(info->color_attachments[i]);
		formats[i] = (uint32_t)info->color_attachments[i]->state.info.format;
		samples[i] = info->color_attachments[i]->state.info.samples;
	}
	return granite_caches_request_render_pass(&d->caches, info->num_color_attachments, formats, samples,
	                                          info->clear_attachments, info->load_attachments,
	                                          info->store_attachments, compatible);
}

const granite_cached_render_pass *granite_device_recreate_render_pass(granite_device *d,
	const granite_render_pass_signature *sig, const granite_render_pass_info *ops)
{
	granite_image_handle *images[GRANITE_NUM_ATTACHMENTS];
	granite_render_pass_info info;
	const granite_cached_render_pass *pass = NULL;
	unsigned i, made = 0;

	/* (the list's checks make these hold; a pass is not made from less) */
	if (!sig->num_color || sig->num_color > GRANITE_NUM_ATTACHMENTS)
		return NULL;
	memset(&info, 0, sizeof(info));
	for (i = 0; i < sig->num_color; i++)
	{
		/* a 1x1 attachment of the format: what a listed pass is made from */
		struct granite_image_info image_info;
		granite_image_info_render_target(&image_info, 1, 1, (VkFormat)sig->formats[i]);
		image_info.samples = (VkSampleCountFlagBits)(sig->samples[i] ? sig->samples[i] : 1);
		image_info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
		images[i] = granite_device_create_image(d, &image_info, NULL);
		if (!images[i])
			break;
		made++;
		info.color_attachments[i] = images[i];
	}
	if (made == sig->num_color)
	{
		info.num_color_attachments = sig->num_color;
		if (ops)
		{
			info.clear_attachments = ops->clear_attachments;
			info.load_attachments = ops->load_attachments;
			info.store_attachments = ops->store_attachments;
		}
		pass = granite_device_request_render_pass(d, &info, !ops);
	}
	/* The stand-ins go now; the pass holds none of them. */
	for (i = 0; i < made; i++)
		granite_image_release(images[i]);
	return pass;
}

int granite_device_resolve_graphics_pipeline_record(granite_device *d,
	const granite_graphics_pipeline_record *record, granite_pipeline_compile *compile)
{
	unsigned i;
	granite_program *program = (granite_program *)granite_insert_map_find(&d->caches.programs, record->program_hash);
	const granite_cached_render_pass *pass;

	if (!program || program->shaders[GRANITE_SHADER_STAGE_COMPUTE] || !program->layout)
		return 0;
	pass = (const granite_cached_render_pass *)granite_insert_map_find(&d->caches.render_passes,
	                                                                   record->render_pass_hash);
	if (!pass)
		pass = granite_device_recreate_render_pass(d, &record->pass, NULL);
	if (!pass || pass->hash != record->render_pass_hash)
		return 0;

	memset(compile, 0, sizeof(*compile));
	compile->program = program;
	compile->layout = program->layout;
	compile->compatible_render_pass = pass;
	for (i = 0; i < 3; i++)
		compile->static_state.words[i] = record->static_words[i];
	for (i = 0; i < GRANITE_NUM_USER_SPEC_CONSTANTS; i++)
		compile->potential_static_state.spec_constants[i] = record->spec_constants[i];
	compile->potential_static_state.spec_constant_mask = (uint8_t)(record->spec_masks & 0xff);
	memcpy(compile->potential_static_state.blend_constants, record->blend_constants,
	       sizeof(compile->potential_static_state.blend_constants));
	compile->subgroup_size_tag = record->subgroup_size_tag;
	compile->cache = d->pipeline_cache;
	granite_pipeline_compile_hash_graphics(compile);
	return compile->hash == record->pipeline_hash;
}

int granite_device_open_pipeline_handoff(granite_device *d, unsigned num_builders, const size_t *jobs)
{
	return granite_pipeline_handoff_open(&d->handoff, num_builders, jobs, granite_device_stage_built, d) != 0;
}

void granite_device_hand_over_pipeline(granite_device *d, unsigned builder, granite_program *program,
	granite_hash hash, granite_pipeline pipeline)
{
	granite_pipeline_handoff_give(&d->handoff, builder, program, hash, pipeline, d->device, d->table);
}

void granite_device_collect_built_pipelines(granite_device *d)
{
	granite_pipeline_handoff_collect(&d->handoff, granite_device_stage_built, d);
}

void granite_device_close_pipeline_handoff(granite_device *d)
{
	granite_pipeline_handoff_close(&d->handoff, granite_device_stage_built, d);
}

/* --- buffers and images ------------------------------------------------------ */

void *granite_device_map_buffer(granite_device *d, const granite_buffer_handle *buffer, uint32_t access)
{
	return granite_device_allocator_map(&d->memory, &buffer->state.alloc, access, 0, buffer->state.info.size);
}

void granite_device_unmap_buffer(granite_device *d, const granite_buffer_handle *buffer, uint32_t access)
{
	granite_device_allocator_unmap(&d->memory, &buffer->state.alloc, access, 0, buffer->state.info.size);
}

void granite_device_unmap_buffer_range(granite_device *d, const granite_buffer_handle *buffer, uint32_t access,
	VkDeviceSize offset, VkDeviceSize length)
{
	VK_ASSERT(offset + length <= buffer->state.info.size);
	granite_device_allocator_unmap(&d->memory, &buffer->state.alloc, access, offset, length);
}

/* (references dropped, and the pointer with them) */
static void granite_device_drop_buffer(granite_buffer_handle **buffer)
{
	if (*buffer)
		granite_buffer_release(*buffer);
	*buffer = NULL;
}

/* Where an upload's bytes go: the buffer's own memory, mapped, when the
 * CPU can see it, else a host staging buffer. */
static int granite_device_upload_into(granite_device *d, const struct granite_buffer_info *create_info,
	granite_buffer_upload *upload, uint32_t memory_type)
{
	struct granite_buffer_info staging_info;
	granite_device_drop_buffer(&upload->staging);
	upload->mapped = NULL;
	if (!upload->buffer)
		return 0;
	if (granite_memory_type_host_visible(&d->mem_props, memory_type))
	{
		upload->mapped = (uint8_t *)granite_device_map_buffer(d, upload->buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT);
		if (upload->mapped)
			return 1;
	}

	staging_info = *create_info;
	staging_info.domain = GRANITE_BUFFER_DOMAIN_HOST;
	staging_info.misc = 0;
	upload->staging = granite_device_create_buffer(d, &staging_info, NULL);
	if (!upload->staging)
	{
		granite_device_drop_buffer(&upload->buffer);
		return 0;
	}
	granite_device_name_buffer(d, upload->staging, "buffer-upload-staging-buffer");
	upload->mapped = (uint8_t *)granite_device_map_buffer(d, upload->staging, GRANITE_MEMORY_ACCESS_WRITE_BIT);
	if (!upload->mapped)
	{
		granite_device_drop_buffer(&upload->staging);
		granite_device_drop_buffer(&upload->buffer);
		return 0;
	}
	return 1;
}

static granite_buffer_handle *granite_device_create_buffer_owned(granite_device *d, const struct granite_buffer_info *create_info,
	const void *initial)
{
	const int zero_initialize = (create_info->misc & GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT) != 0;
	struct granite_buffer made;
	uint32_t memory_type;
	granite_buffer_handle *handle;

	if (initial && zero_initialize)
	{
		pgs_log(3, "Cannot initialize buffer with data and clear.\n");
		return NULL;
	}

	/* Made, its memory taken and bound, its address read: buffer_create.c */
	if (!granite_buffer_make(d->device, d->table, &d->memory, &d->mem_props, d->gpu_props.deviceType,
	                         d->gpu_props.limits.nonCoherentAtomSize, d->ext.vk12_features.bufferDeviceAddress,
	                         d->queue_info.family_indices, GRANITE_QUEUE_COUNT, create_info, &made))
		return NULL;
	memory_type = made.alloc.type;

	handle = (granite_buffer_handle *)granite_slot_pool_take(&d->buffers);
	if (!handle)
	{
		/* (no room for the object: what was made goes now) */
		granite_retired_buffer retired;
		retired.buffer = made.buffer;
		retired.alloc = made.alloc;
		granite_device_allocator_destroy_buffer(&d->memory, &retired);
		return NULL;
	}
	memset(handle, 0, sizeof(*handle));
	granite_buffer_handle_init(handle, &d->handle_owner, granite_device_cookie(d), &made);

	if (initial)
	{
		/* (through the upload path: written in place where the CPU can
		 * see the memory, else into a staging buffer) */
		granite_buffer_upload upload;
		memset(&upload, 0, sizeof(upload));
		upload.buffer = handle;
		if (!granite_device_upload_into(d, create_info, &upload, memory_type))
			return NULL;
		memcpy(upload.mapped, initial, create_info->size);
		return granite_device_finish_buffer_upload(d, &upload);
	}

	if (zero_initialize)
	{
		void *ptr = NULL;
		if (granite_memory_type_host_visible(&d->mem_props, memory_type))
			ptr = granite_device_allocator_map(&d->memory, &made.alloc, GRANITE_MEMORY_ACCESS_WRITE_BIT, 0,
			                                   made.alloc.size);
		if (ptr)
		{
			memset(ptr, 0, create_info->size);
			granite_device_allocator_unmap(&d->memory, &made.alloc, GRANITE_MEMORY_ACCESS_WRITE_BIT, 0,
			                               made.alloc.size);
		}
		else
		{
			granite_cmdbuf *cmd = granite_device_request_command_buffer(d, GRANITE_QUEUE_TRANSFER);
			granite_cmdbuf_begin_region(cmd, "fill-buffer-staging", NULL);
			granite_cmdbuf_fill_buffer(cmd, handle, 0, 0, VK_WHOLE_SIZE);
			granite_cmdbuf_end_region(cmd);
			granite_device_submit_to_graphics(d, &cmd);
		}
	}
	return handle;
}

granite_buffer_handle *granite_device_create_buffer(granite_device *d, const struct granite_buffer_info *create_info,
	const void *initial)
{
	granite_buffer_handle *ret;
	GRANITE_OWNED_ENTER();
	ret = granite_device_create_buffer_owned(d, create_info, initial);
	GRANITE_OWNED_LEAVE();
	return ret;
}

uint8_t *granite_device_begin_buffer_upload(granite_device *d, const struct granite_buffer_info *info,
	granite_buffer_upload *upload)
{
	struct granite_buffer_info buffer_info = *info;
	buffer_info.misc &= ~GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT;
	upload->staging = NULL;
	upload->mapped = NULL;
	upload->buffer = granite_device_create_buffer(d, &buffer_info, NULL);
	if (!upload->buffer)
		return NULL;
	if (!granite_device_upload_into(d, info, upload, upload->buffer->state.alloc.type))
		return NULL;
	return upload->mapped;
}

granite_buffer_handle *granite_device_finish_buffer_upload(granite_device *d, granite_buffer_upload *upload)
{
	granite_buffer_handle *buffer;
	granite_cmdbuf *cmd;

	if (!upload->buffer || !upload->mapped)
	{
		granite_device_drop_buffer(&upload->buffer);
		granite_device_drop_buffer(&upload->staging);
		return NULL;
	}
	upload->mapped = NULL;
	buffer = upload->buffer;
	upload->buffer = NULL;

	if (!upload->staging)
	{
		granite_device_unmap_buffer(d, buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT);
		return buffer;
	}

	granite_device_unmap_buffer(d, upload->staging, GRANITE_MEMORY_ACCESS_WRITE_BIT);
	cmd = granite_device_request_command_buffer(d, GRANITE_QUEUE_TRANSFER);
	granite_cmdbuf_begin_region(cmd, "copy-buffer-staging", NULL);
	granite_cmdbuf_copy_buffer(cmd, buffer, 0, upload->staging, 0, buffer->state.info.size);
	granite_cmdbuf_end_region(cmd);
	granite_device_submit_to_graphics(d, &cmd);
	granite_device_drop_buffer(&upload->staging);
	return buffer;
}

uint8_t *granite_device_begin_image_upload(granite_device *d, const struct granite_image_info *info,
	granite_image_upload *upload)
{
	struct granite_buffer_info buffer_info;
	const VkDeviceSize size = granite_image_upload_layout(info->format, info->type, info->width, info->height,
	                                                      info->layers, info->levels, upload->blits);
	granite_device_drop_buffer(&upload->buffer);
	upload->mapped = NULL;
	upload->blit_count = 0;
	if (!size)
	{
		pgs_log(3, "Initial data is only taken for 2D images of one layer and known levels.\n");
		return NULL;
	}

	memset(&buffer_info, 0, sizeof(buffer_info));
	buffer_info.domain = GRANITE_BUFFER_DOMAIN_HOST;
	buffer_info.size = size;
	buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	upload->buffer = granite_device_create_buffer(d, &buffer_info, NULL);
	if (!upload->buffer)
		return NULL;
	granite_device_name_buffer(d, upload->buffer, "image-upload-staging-buffer");

	upload->mapped = (uint8_t *)granite_device_map_buffer(d, upload->buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT);
	if (!upload->mapped)
	{
		granite_device_drop_buffer(&upload->buffer);
		return NULL;
	}
	upload->blit_count = info->levels;
	return upload->mapped;
}

static granite_image_handle *granite_device_create_image_owned(granite_device *d, const struct granite_image_info *create_info,
	granite_image_upload *staging)
{
	VkImageCreateInfo info;
	uint32_t sharing_indices[GRANITE_QUEUE_COUNT];
	VkImage image;
	gs_vk_alloc_t allocation;
	struct granite_image made;
	struct granite_image_views views;
	granite_image_handle *handle;
	granite_cmdbuf *transition = NULL;
	int has_view, create_mip_views;

	if (staging)
	{
		if (!staging->buffer || !staging->mapped)
			return NULL;
		/* the caller's writes made visible */
		granite_device_unmap_buffer(d, staging->buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT);
		staging->mapped = NULL;
	}

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.format = create_info->format;
	info.extent.width = create_info->width;
	info.extent.height = create_info->height;
	info.extent.depth = create_info->depth;
	info.imageType = create_info->type;
	info.mipLevels = create_info->levels;
	info.arrayLayers = create_info->layers;
	info.samples = create_info->samples;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	info.usage = create_info->usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.flags = create_info->flags;

	if (info.mipLevels == 0)
		info.mipLevels = granite_image_num_levels(info.extent.width, info.extent.height, info.extent.depth);

	/* An upload goes through the transfer queue, so the image is shared
	 * by every queue that may use it. */
	if (staging)
	{
		uint32_t families[2];
		families[0] = d->queue_info.family_indices[GRANITE_QUEUE_GRAPHICS];
		families[1] = d->queue_info.family_indices[GRANITE_QUEUE_TRANSFER];
		info.queueFamilyIndexCount = granite_queue_sharing(families, 2, sharing_indices);
		if (info.queueFamilyIndexCount > 1)
		{
			info.sharingMode = VK_SHARING_MODE_CONCURRENT;
			info.pQueueFamilyIndices = sharing_indices;
		}
		else
			info.queueFamilyIndexCount = 0;
		info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	}

	if ((create_info->flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) == 0 &&
	    !granite_device_format_supported(d, create_info->format, granite_image_usage_features(info.usage),
	                                     info.tiling))
	{
		pgs_log(3, "Format %u is not supported for usage flags!\n", (unsigned)create_info->format);
		return NULL;
	}

	/* Made, its memory taken and bound: image_make.c */
	if (!granite_image_make(d->device, d->table, &d->memory, &d->mem_props, &info, &image, &allocation))
		return NULL;

	/* (its info as made: usage and levels as they came out) */
	made.image = image;
	made.alloc = allocation;
	made.info = *create_info;
	made.info.usage = info.usage;
	made.info.flags = info.flags;
	made.info.levels = info.mipLevels;

	has_view = (info.usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
	                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) != 0;
	create_mip_views = info.mipLevels > 1 && (create_info->misc & GRANITE_IMAGE_MISC_PER_LEVEL_VIEWS_BIT) != 0;

	/* Its own views (image_make.c); images are 2D. The format is asked
	 * about only for a storage image. */
	memset(&views, 0, sizeof(views));
	views.view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
	if (has_view)
	{
		int storage = 1;
		VK_ASSERT(made.info.type == VK_IMAGE_TYPE_2D && made.info.depth == 1);
		if (made.info.usage & VK_IMAGE_USAGE_STORAGE_BIT)
		{
			VkFormatProperties3 props3;
			memset(&props3, 0, sizeof(props3));
			props3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
			granite_device_format_properties(d, made.info.format, &props3);
			storage = (props3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) != 0;
		}
		if (!granite_image_make_views(d->device, d->table, image, made.info.format, made.info.levels,
		                              made.info.layers, (made.info.misc & GRANITE_IMAGE_MISC_FORCE_ARRAY_BIT) != 0,
		                              granite_image_view_usage(made.info.usage, storage), create_mip_views, &views))
		{
			granite_retired_image retired;
			retired.image = image;
			retired.alloc = allocation;
			granite_device_allocator_destroy_image(&d->memory, &retired);
			return NULL;
		}
	}

	handle = (granite_image_handle *)granite_slot_pool_take(&d->images);
	if (!handle)
	{
		/* (no room for the object: what was made goes now) */
		granite_retired_image retired;
		unsigned i;
		if (views.view)
			d->table->vkDestroyImageView(d->device, views.view, NULL);
		for (i = 0; i < views.mip_view_count; i++)
			d->table->vkDestroyImageView(d->device, views.mip_views[i], NULL);
		retired.image = image;
		retired.alloc = allocation;
		granite_device_allocator_destroy_image(&d->memory, &retired);
		return NULL;
	}
	memset(handle, 0, sizeof(*handle));
	granite_image_handle_init(handle, &d->handle_owner, granite_device_cookie(d), &made, &views, &d->caches);

	if (staging)
	{
		/* the initial data copied in */
		VK_ASSERT(create_info->initial_layout != VK_IMAGE_LAYOUT_UNDEFINED);
		transition = granite_device_request_command_buffer(d, GRANITE_QUEUE_TRANSFER);
		granite_cmdbuf_image_barrier_handle(transition, handle, VK_IMAGE_LAYOUT_UNDEFINED,
		                                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_NONE, 0,
		                                    VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		granite_cmdbuf_begin_region(transition, "copy-image-to-gpu", NULL);
		granite_cmdbuf_copy_buffer_to_image(transition, handle, staging->buffer, staging->blit_count,
		                                    staging->blits);
		granite_cmdbuf_end_region(transition);
		/* (everything after it waits for the change of layout: with no
		 * stage named here the semaphore graphics waits on does not reach
		 * it, as no chain of dependencies leads there) */
		granite_cmdbuf_image_barrier_handle(transition, handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		                                    made.info.initial_layout, VK_PIPELINE_STAGE_2_COPY_BIT,
		                                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		                                    VK_ACCESS_MEMORY_READ_BIT);
	}
	else if (create_info->initial_layout != VK_IMAGE_LAYOUT_UNDEFINED)
	{
		transition = granite_device_request_command_buffer(d, GRANITE_QUEUE_GRAPHICS);
		granite_cmdbuf_image_barrier_handle(transition, handle, info.initialLayout, create_info->initial_layout,
		                                    VK_PIPELINE_STAGE_NONE, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		                                    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	}

	/* Graphics sees the image as it was left. */
	if (transition)
		granite_device_submit_to_graphics(d, &transition);

	return handle;
}

granite_image_handle *granite_device_create_image(granite_device *d, const struct granite_image_info *create_info,
	granite_image_upload *staging)
{
	granite_image_handle *ret;
	GRANITE_OWNED_ENTER();
	ret = granite_device_create_image_owned(d, create_info, staging);
	GRANITE_OWNED_LEAVE();
	return ret;
}

int granite_device_create_buffer_view(granite_device *d, const granite_buffer_handle *buffer, VkFormat format,
	VkDeviceSize offset, VkDeviceSize range, struct granite_buffer_view *view)
{
	view->cookie = 0;
	if (!granite_buffer_view_make(d->device, d->table, buffer->state.buffer, format, offset, range, &view->view))
		return 0;
	view->cookie = granite_device_cookie(d);
	return 1;
}

void granite_device_destroy_buffer_view(granite_device *d, struct granite_buffer_view *view)
{
	if (view->view != VK_NULL_HANDLE)
		granite_device_hand_back(d, &d->frames.handed_back.buffer_views, &view->view);
	view->view = VK_NULL_HANDLE;
	view->cookie = 0;
}

granite_bindless_pool *granite_device_create_bindless_pool(granite_device *d, unsigned num_sets,
	unsigned num_descriptors)
{
	granite_set_layout layout;
	uint32_t stages_for_sets[GRANITE_NUM_BINDINGS];
	granite_set_allocator *allocator;
	granite_bindless_pool *bindless;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	unsigned i;

	if (!d->ext.vk12_features.descriptorIndexing)
		return NULL;

	memset(&layout, 0, sizeof(layout));
	memset(stages_for_sets, 0, sizeof(stages_for_sets));
	stages_for_sets[0] = VK_SHADER_STAGE_ALL;
	layout.meta[0] = GRANITE_UNSIZED_ARRAY;
	for (i = 1; i < GRANITE_NUM_BINDINGS; i++)
		layout.meta[i] = 1;
	/* (images, the one kind of bindless resource) */
	layout.separate_image_mask = 1;

	allocator = granite_caches_request_set_allocator(&d->caches, &layout, stages_for_sets);
	if (allocator)
		pool = granite_descriptor_allocator_bindless_pool(&allocator->allocator, num_sets, num_descriptors);
	if (!pool)
	{
		pgs_log(3, "Failed to allocate bindless pool.\n");
		return NULL;
	}

	bindless = (granite_bindless_pool *)granite_slot_pool_take(&d->bindless_pools);
	if (!bindless)
	{
		granite_device_hand_back(d, &d->frames.handed_back.descriptor_pools, &pool);
		return NULL;
	}
	if (!granite_bindless_pool_init(bindless, &allocator->allocator, pool, num_descriptors))
		pgs_log(3, "No room for a bindless pool's writes.\n");
	return bindless;
}

void granite_device_release_bindless_pool(granite_device *d, granite_bindless_pool *bindless)
{
	if (!bindless)
		return;
	if (bindless->pool)
		granite_device_hand_back(d, &d->frames.handed_back.descriptor_pools, &bindless->pool);
	granite_bindless_pool_deinit(bindless);
	granite_slot_pool_give(&d->bindless_pools, bindless);
}

/* --- what the device can do -------------------------------------------------- */

void granite_device_format_properties(const granite_device *d, VkFormat format, VkFormatProperties3 *properties3)
{
	VK_ASSERT(properties3->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
	granite_format_properties(vkGetPhysicalDeviceFormatProperties2, d->gpu, d->ext.supports_format_feature_flags2,
	                          d->ext.enabled_features.shaderStorageImageReadWithoutFormat,
	                          d->ext.enabled_features.shaderStorageImageWriteWithoutFormat, format, properties3);
}

int granite_device_format_supported(const granite_device *d, VkFormat format, VkFormatFeatureFlags2 required,
	VkImageTiling tiling)
{
	VkFormatProperties3 props3;
	VkFormatFeatureFlags2 flags;
	memset(&props3, 0, sizeof(props3));
	props3.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3;
	granite_device_format_properties(d, format, &props3);
	flags = tiling == VK_IMAGE_TILING_OPTIMAL ? props3.optimalTilingFeatures : props3.linearTilingFeatures;
	return (flags & required) == required;
}

void granite_device_memory_budget(granite_device *d, granite_heap_budget *budget)
{
	GRANITE_OWNED_ENTER();
	granite_device_allocator_get_budget(&d->memory, budget);
	GRANITE_OWNED_LEAVE();
}

void granite_device_subgroup_caps(const granite_device *d, granite_subgroup_caps *caps)
{
	caps->size_control = d->ext.vk13_features.subgroupSizeControl;
	caps->full_subgroups = d->ext.vk13_features.computeFullSubgroups;
	caps->subgroup_size = d->ext.vk11_props.subgroupSize;
	caps->min_size = d->ext.vk13_props.minSubgroupSize;
	caps->max_size = d->ext.vk13_props.maxSubgroupSize;
	caps->required_stages = d->ext.vk13_props.requiredSubgroupSizeStages;
}

int granite_device_supports_subgroup_size_log2(const granite_device *d, int full_group, uint8_t min_log2,
	uint8_t max_log2, VkShaderStageFlagBits stage)
{
	granite_subgroup_caps caps;
	granite_device_subgroup_caps(d, &caps);
	return granite_subgroup_size_supported(&caps, full_group, min_log2, max_log2, stage) != 0;
}

void granite_device_set_name(granite_device *d, uint64_t object, VkObjectType type, const char *name)
{
	/* Names, like labels, only for a tool that reads them. */
	if (d->debug_marker_sensitive && vkSetDebugUtilsObjectNameEXT)
	{
		VkDebugUtilsObjectNameInfoEXT info;
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
		info.objectType = type;
		info.objectHandle = object;
		info.pObjectName = name;
		vkSetDebugUtilsObjectNameEXT(d->device, &info);
	}
}

void granite_device_name_buffer(granite_device *d, const granite_buffer_handle *buffer, const char *name)
{
	granite_device_set_name(d, (uint64_t)buffer->state.buffer, VK_OBJECT_TYPE_BUFFER, name);
}

void granite_device_name_image(granite_device *d, const granite_image_handle *image, const char *name)
{
	granite_device_set_name(d, (uint64_t)image->state.image, VK_OBJECT_TYPE_IMAGE, name);
}

void granite_device_scratch(granite_cmdbuf *cmd, VkDeviceSize size, granite_block_allocation *allocation)
{
	granite_cmdbuf_request_staging(cmd, size, allocation);
	if (allocation->buffer)
		granite_buffer_retain((granite_buffer_handle *)allocation->buffer);
}
