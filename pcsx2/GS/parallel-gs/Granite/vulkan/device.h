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

#ifndef GRANITE_DEVICE_H
#define GRANITE_DEVICE_H

/* The device (device.c, was Device in device.cpp): what the renderer
 * makes its buffers, images, programs and command buffers through, and
 * what it submits and waits on. One owner at a time; command buffers
 * may be recorded on other threads. MSVC C89. */

#include <stddef.h>
#include <stdint.h>
#include <retro_atomic.h>
#include "vulkan_headers.h"
#include "context.h"
#include "device_features.h"
#include "queue_plan.h"
#include "memory_allocator.h"
#include "sync_pool.h"
#include "buffer_pool.h"
#include "buffer_block.h"
#include "buffer_create.h"
#include "image_make.h"
#include "image_create.h"
#include "granite_handles.h"
#include "cmdbuf.h"
#include "descriptor_set.h"
#include "object_cache.h"
#include "pipeline_build.h"
#include "pipeline_records.h"
#include "device_frames.h"
#include "slot_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct granite_device
{
	VkInstance instance;
	VkPhysicalDevice gpu;
	VkDevice device;
	const struct VulkanDeviceTable *table;
	granite_queue_info queue_info; /* (no queues until set_context) */
	unsigned num_thread_indices;
	VkPhysicalDeviceMemoryProperties mem_props;
	VkPhysicalDeviceProperties gpu_props;
	granite_device_features ext;
	/* a tool that reads debug markers and object names is attached */
	int debug_marker_sensitive;
	/* driver bugs steered around (granite_device_set_context) */
	int broken_pipeline_cache_control;

	retro_atomic_64_t cookie;

	/* what command buffers build pipelines with and reach the device
	 * through (cmdbuf.c), and the handles' owner (granite_handles.h) */
	granite_pipeline_builder pipeline_builder;
	granite_cmdbuf_hooks cmdbuf_hooks;
	granite_handle_owner handle_owner;
	/* the upload blocks' buffers made, mapped and unmapped (buffer_block.c) */
	granite_block_host block_host;

	/* the handles' slots: any thread, no lock */
	granite_slot_pool buffers, images, bindless_pools;

	/* memory_allocator.h, sync_pool.h, and the uniform and staging
	 * blocks (buffer_pool.h, emptied by wait_idle) */
	granite_device_allocator memory;
	granite_sync_pool sync;
	granite_buffer_pool ubo, staging;

	/* the frame contexts, command buffers and submissions */
	granite_frames frames;

	VkSampler stock_samplers[GRANITE_STOCK_SAMPLER_COUNT];
	/* shaders, programs, pipeline layouts, set allocators, render passes */
	granite_object_caches caches;
	VkPipelineCache pipeline_cache;
	granite_pipeline_records *records;
	granite_pipeline_handoff handoff;
} granite_device;

/* A buffer whose contents the caller writes in place (begin_buffer_upload:
 * the buffer's own memory when the CPU can see it, else @staging, copied
 * in on the transfer queue by finish). References held. */
typedef struct granite_buffer_upload
{
	granite_buffer_handle *buffer;
	granite_buffer_handle *staging;
	uint8_t *mapped;
} granite_buffer_upload;

/* An image's levels tightly packed in a host buffer, mapped for the
 * caller to write in place (begin_image_upload), copied into the image
 * by create_image. */
typedef struct granite_image_upload
{
	granite_buffer_handle *buffer;
	uint8_t *mapped;
	uint32_t blit_count;
	VkBufferImageCopy blits[GRANITE_IMAGE_MAX_LEVELS];
} granite_image_upload;

/* What a render pass is made from: colour attachments, which are
 * cleared, loaded and stored. */
typedef struct granite_render_pass_info
{
	const granite_image_handle *color_attachments[GRANITE_NUM_ATTACHMENTS];
	unsigned num_color_attachments;
	uint32_t clear_attachments;
	uint32_t load_attachments;
	uint32_t store_attachments;
} granite_render_pass_info;

/* --- life ---------------------------------------------------------------- */

void granite_device_init(granite_device *d);
/* Idle first; the handoff closed (its builders joined by the caller). */
void granite_device_free(granite_device *d);
/* The instance and device of @context (context.c), which outlives the
 * device. The main thread, during setup. */
void granite_device_set_context(granite_device *d, const granite_context *context);
void granite_device_init_frame_contexts(granite_device *d, unsigned count);
/* Room for @n images and their views, made before play. */
int granite_device_reserve_image_handles(granite_device *d, size_t n);

/* --- frames and submissions ------------------------------------------------ */

void granite_device_next_frame_context(granite_device *d);
void granite_device_wait_idle(granite_device *d);
void granite_device_flush_frame(granite_device *d);
/* A command buffer begun for @queue's, recorded through cmdbuf.h: the
 * caller's until given to submit or submit_discard, which take it (*cmd
 * null after). */
granite_cmdbuf *granite_device_request_command_buffer(granite_device *d, unsigned queue);
void granite_device_submit(granite_device *d, granite_cmdbuf **cmd, unsigned count, granite_semaphore *semaphores);
void granite_device_submit_discard(granite_device *d, granite_cmdbuf **cmd);
void granite_device_submit_empty(granite_device *d, unsigned queue, granite_semaphore *semaphore);
/* Without timeline semaphores: what is submitted to @queue so far
 * signals @fence, the caller's own, unsignalled. */
void granite_device_submit_empty_signal(granite_device *d, unsigned queue, VkFence fence);
/* The frontend's hold on the queue around each submit and wait idle
 * (either may be NULL). */
void granite_device_set_queue_lock(granite_device *d, void (*lock)(void *user), void (*unlock)(void *user),
	void *user);

/* --- semaphores -------------------------------------------------------------- */

void granite_device_add_wait_semaphore(granite_device *d, unsigned queue, granite_semaphore semaphore,
	VkPipelineStageFlags2 stages, int flush);
/* With @owned the semaphore owns @handle; a new one always owns its own. */
granite_semaphore granite_device_request_semaphore(granite_device *d, VkSemaphoreType type, VkSemaphore handle,
	int owned);
/* An owned semaphore never handed to a wait given back. */
void granite_device_release_semaphore(granite_device *d, granite_semaphore *semaphore);
/* One value of a timeline, owning nothing: to wait on or signal it. */
granite_semaphore granite_device_timeline_as_binary(const granite_semaphore *timeline, uint64_t value);
void granite_device_wait_timeline(granite_device *d, const granite_semaphore *timeline, uint64_t value);

/* --- shaders, programs and pipelines --------------------------------------- */

granite_shader *granite_device_request_shader(granite_device *d, const uint32_t *code, size_t size,
	const granite_resource_layout *layout);
granite_program *granite_device_request_compute_program(granite_device *d, const uint32_t *code, size_t size,
	const granite_resource_layout *layout);
granite_program *granite_device_request_program(granite_device *d, granite_shader *vertex,
	granite_shader *fragment);
/* Keeps a pipeline built ahead for @program's next miss, or destroys it
 * when one for @hash is there (program_pipelines.c). */
void granite_device_stage_pipeline(granite_device *d, granite_program *program, granite_hash hash,
	granite_pipeline pipeline);

/* The pipeline cache on disk (pipeline_cache.c). */
int granite_device_init_pipeline_cache(granite_device *d, const uint8_t *data, size_t size);
size_t granite_device_pipeline_cache_size(granite_device *d);
int granite_device_pipeline_cache_data(granite_device *d, uint8_t *data, size_t size);

/* The pipelines recording threads took on a miss, kept for the next
 * device to build ahead (pipeline_records.c). */
void granite_device_record_compute_pipeline(granite_device *d, const granite_pipeline_compile *compile);
void granite_device_record_graphics_pipeline(granite_device *d, const granite_pipeline_compile *compile);
unsigned granite_device_compute_pipeline_records(const granite_device *d,
	const granite_compute_pipeline_record **records);
unsigned granite_device_graphics_pipeline_records(const granite_device *d,
	const granite_graphics_pipeline_record **records);
/* The state a record describes, ready to build: 0 when its program (or
 * the graphics one's render pass) is not there or the state no longer
 * hashes to its key. Graphics makes the pass again when needed. */
int granite_device_resolve_compute_pipeline_record(const granite_device *d,
	const granite_compute_pipeline_record *record, granite_pipeline_compile *compile);
int granite_device_resolve_graphics_pipeline_record(granite_device *d,
	const granite_graphics_pipeline_record *record, granite_pipeline_compile *compile);
/* The pass a signature describes, made from 1x1 stand-ins: the
 * compatible one, or with @ops one that clears, loads and stores as they
 * say. */
const granite_cached_render_pass *granite_device_recreate_render_pass(granite_device *d,
	const granite_render_pass_signature *signature, const granite_render_pass_info *ops);
const granite_cached_render_pass *granite_device_request_render_pass(granite_device *d,
	const granite_render_pass_info *info, int compatible);

/* Pipelines built ahead handed from each builder to the recording thread
 * through a queue of the builder's own: opened before the builders
 * start, collected on a miss, closed once they are joined. */
int granite_device_open_pipeline_handoff(granite_device *d, unsigned num_builders, const size_t *jobs);
void granite_device_hand_over_pipeline(granite_device *d, unsigned builder, granite_program *program,
	granite_hash hash, granite_pipeline pipeline);
void granite_device_collect_built_pipelines(granite_device *d);
void granite_device_close_pipeline_handoff(granite_device *d);

/* --- buffers and images ------------------------------------------------------ */

void *granite_device_map_buffer(granite_device *d, const granite_buffer_handle *buffer, uint32_t access);
void granite_device_unmap_buffer(granite_device *d, const granite_buffer_handle *buffer, uint32_t access);
void granite_device_unmap_buffer_range(granite_device *d, const granite_buffer_handle *buffer, uint32_t access,
	VkDeviceSize offset, VkDeviceSize length);

/* A buffer, a reference of the caller's (NULL when it cannot be made);
 * @initial the info.size bytes it starts with. */
granite_buffer_handle *granite_device_create_buffer(granite_device *d, const struct granite_buffer_info *info,
	const void *initial);
uint8_t *granite_device_begin_buffer_upload(granite_device *d, const struct granite_buffer_info *info,
	granite_buffer_upload *upload);
/* The buffer written, a reference of the caller's; NULL for an upload
 * that could not be had. */
granite_buffer_handle *granite_device_finish_buffer_upload(granite_device *d, granite_buffer_upload *upload);

/* An image, a reference of the caller's; with @upload (its levels
 * written) it starts with them, and an upload that could not be had
 * makes none. */
granite_image_handle *granite_device_create_image(granite_device *d, const struct granite_image_info *info,
	granite_image_upload *upload);
/* A host buffer for an image's levels (2D, one layer, an uncompressed
 * format), mapped: written level by level at blits[level].bufferOffset.
 * NULL when it cannot be had. */
uint8_t *granite_device_begin_image_upload(granite_device *d, const struct granite_image_info *info,
	granite_image_upload *upload);

/* A texel buffer view, its cookie the device's; given back with
 * destroy_buffer_view once the GPU is done (all zero after). */
int granite_device_create_buffer_view(granite_device *d, const granite_buffer_handle *buffer, VkFormat format,
	VkDeviceSize offset, VkDeviceSize range, struct granite_buffer_view *view);
void granite_device_destroy_buffer_view(granite_device *d, struct granite_buffer_view *view);

/* A pool of image descriptors, one set of @num_descriptors; the
 * caller's until released, its VkDescriptorPool destroyed once the GPU
 * is done. */
granite_bindless_pool *granite_device_create_bindless_pool(granite_device *d, unsigned num_sets,
	unsigned num_descriptors);
void granite_device_release_bindless_pool(granite_device *d, granite_bindless_pool *pool);

/* --- what the device can do -------------------------------------------------- */

int granite_device_format_supported(const granite_device *d, VkFormat format, VkFormatFeatureFlags2 required,
	VkImageTiling tiling);
void granite_device_format_properties(const granite_device *d, VkFormat format, VkFormatProperties3 *properties);
void granite_device_memory_budget(granite_device *d, granite_heap_budget *budget);
void granite_device_subgroup_caps(const granite_device *d, granite_subgroup_caps *caps);
int granite_device_supports_subgroup_size_log2(const granite_device *d, int full_group, uint8_t min_log2,
	uint8_t max_log2, VkShaderStageFlagBits stage);

/* Names for a tool that reads them (none without one). */
void granite_device_set_name(granite_device *d, uint64_t object, VkObjectType type, const char *name);
void granite_device_name_buffer(granite_device *d, const granite_buffer_handle *buffer, const char *name);
void granite_device_name_image(granite_device *d, const granite_image_handle *image, const char *name);

/* A scratch range of @cmd's staging block, its buffer a reference of the
 * caller's own. */
void granite_device_scratch(granite_cmdbuf *cmd, VkDeviceSize size, granite_block_allocation *allocation);

#ifdef __cplusplus
}
#endif

#endif
