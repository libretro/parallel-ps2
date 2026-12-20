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

#pragma once

#include <retro_atomic.h>
#include "buffer.hpp"
#include "command_buffer.hpp"
#include "cmd_pool.h"
#include "sync_pool.h"
#include "pipeline_build.h"
#include "batch_composer.h"
#include "image_create.h"
#include "image.hpp"
#include "memory_allocator.hpp"
#include "render_pass.hpp"
#include "shader.hpp"
#include "context.h"
#include "buffer_pool.hpp"
#include <memory>
#include <vector>
#include <unordered_map>
#include <stdio.h>

#include "deferred_list.h"
#include "owned.hpp"
#include <rthreads/retro_eventcount.h>

struct retro_spsc; /* libretro-common's retro_spsc.h */

static_assert(GRANITE_QUEUE_COUNT == Vulkan::QUEUE_INDEX_COUNT &&
              GRANITE_QUEUE_GRAPHICS == Vulkan::QUEUE_INDEX_GRAPHICS &&
              GRANITE_QUEUE_TRANSFER == Vulkan::QUEUE_INDEX_TRANSFER, "queue_plan.h's queues are Granite's");
static_assert(Vulkan::VULKAN_MAX_UBO_SIZE == 64 * 1024, "instance_setup.c asks for 64 KiB uniform buffers");

namespace Vulkan
{
/* (device_features.h, context.h) */
typedef granite_device_features DeviceFeatures;
typedef granite_queue_info QueueInfo;

/* A semaphore by value. A timeline one is the timeline itself (as
 * Device::request_semaphore gives it) or one value of it, to signal or
 * wait for; a binary one comes from the device's pool. owned: the
 * VkSemaphore goes back with it, given to a wait (which recycles a
 * binary one) or to Device::release_semaphore. */
struct Semaphore
{
	VkSemaphore semaphore = VK_NULL_HANDLE;
	uint64_t value = 0;
	bool timeline = false;
	bool signalled = false;
	bool owned = false;

	explicit operator bool() const
	{
		return semaphore != VK_NULL_HANDLE;
	}
};

/* Driver bugs Device::init_workarounds steers around. */
struct ImplementationWorkarounds
{
	bool broken_pipeline_cache_control = false;
};

/* A buffer's upload (begin_buffer_upload): the buffer, and the staging
 * buffer written in its place when the CPU cannot see its memory. */
struct BufferUpload
{
	BufferHandle buffer;
	BufferHandle staging;
	uint8_t *mapped = nullptr;
};

/* An image's upload: its levels tightly packed in a host buffer, mapped
 * for the caller to write them in place (begin_image_upload), then
 * copied into the image by create_image. */
struct InitialImageBuffer
{
	BufferHandle buffer;
	uint8_t *mapped = nullptr;
	uint32_t blit_count = 0;
	VkBufferImageCopy blits[GRANITE_IMAGE_MAX_LEVELS];
};

struct HandlePool
{
	VulkanObjectPool<Buffer> buffers;
	VulkanObjectPool<Image> images;
	VulkanObjectPool<CommandBuffer> command_buffers;
	VulkanObjectPool<BindlessDescriptorPool> bindless_descriptor_pool;
};


class Device
	: public Util::IntrusivePtrEnabled<Device, std::default_delete<Device>, HandleCounter>
{
public:
	// Device-based objects which need to poke at internal data structures when their lifetimes end.
	// Don't want to expose a lot of internal guts to make this work.
	friend class CommandBuffer;
	friend struct CommandBufferDeleter;
	friend class BindlessDescriptorPool;
	friend struct BindlessDescriptorPoolDeleter;
	friend class Texture;

	Device();
	~Device();

	// No move-copy.
	void operator=(Device &&) = delete;
	Device(Device &&) = delete;

	// Only called by main thread, during setup phase.
	/* The instance and device of @context (context.c), which outlives the
	 * device */
	void set_context(const granite_context &context);

	void init_frame_contexts(unsigned count);
	/* Room for n images and their views, made before play. */
	bool reserve_image_handles(size_t n);
	const VulkanDeviceTable &get_device_table() const;

	size_t get_pipeline_cache_size();
	bool get_pipeline_cache_data(uint8_t *data, size_t size);
	// If persistent_mapping is true, the data pointer lifetime is live as long as the device is.
	// Useful for read-only file mmap.
	bool init_pipeline_cache(const uint8_t *data, size_t size);

	/* A compute pipeline as it is made, without the driver: the program
	 * by its hash, the state words, the specialisation constants and the
	 * subgroup tag. What a thread recording commands took on a miss is
	 * kept here for the next device to build ahead. */
	/* (pipeline_records.h: what the pipeline list on disk holds) */
	typedef granite_compute_pipeline_record ComputePipelineRecord;

	enum { COMPUTE_PIPELINE_RECORDS = GRANITE_COMPUTE_PIPELINE_RECORDS };
	void record_compute_pipeline(const DeferredPipelineCompile &compile);
	/* The records made so far; only while no thread records any. */
	unsigned get_compute_pipeline_records(const ComputePipelineRecord **records) const;
	/* The state a record describes, ready to build; false when its
	 * program is not there or the state no longer hashes to its key. */
	bool resolve_compute_pipeline_record(const ComputePipelineRecord &record,
	                                     DeferredPipelineCompile &compile) const;

	/* A graphics pipeline the same way: the program, the compatible
	 * render pass by its key and by what it is made from,
	 * the state words, blend and specialisation constants and the
	 * vertex layout. */
	typedef granite_graphics_pipeline_record GraphicsPipelineRecord;

	enum { GRAPHICS_PIPELINE_RECORDS = GRANITE_GRAPHICS_PIPELINE_RECORDS };

	/* Pipelines built ahead go from each thread that builds them to the
	 * one thread recording commands through a queue of that thread's
	 * own, sized for the jobs it was dealt: nothing locks, nothing is
	 * dropped. The recording thread opens the queues before the
	 * builders start, collects what they have handed over on a miss,
	 * and closes them once every builder has been joined. */
	bool open_pipeline_handoff(unsigned num_builders, const size_t *jobs);
	/* Builder @builder only. */
	void hand_over_pipeline(unsigned builder, Program *program, granite_hash hash, const Pipeline &pipeline);
	/* The recording thread: what has been handed over goes to its
	 * program's staged set. */
	void collect_built_pipelines();
	/* The recording thread, the builders joined: collects the rest and
	 * frees the queues. */
	void close_pipeline_handoff();
	void record_graphics_pipeline(const DeferredPipelineCompile &compile);
	unsigned get_graphics_pipeline_records(const GraphicsPipelineRecord **records) const;
	/* The compatible render pass a signature describes, made again from
	 * 1x1 stand-ins when there is none yet. The thread that makes the
	 * device's images, before any other thread is handed the pass. */
	/* The pass made from signature with stand-ins for its attachments:
	 * the compatible one, or with ops, the one that clears, loads and
	 * stores as they say (ahead of the frames that begin it). */
	const RenderPass *recreate_render_pass(const RenderPassSignature &signature,
	                                       const RenderPassInfo *ops = nullptr);
	/* As resolve_compute_pipeline_record; the record's render pass is
	 * made again when it is not there. Same thread as above. */
	bool resolve_graphics_pipeline_record(const GraphicsPipelineRecord &record,
	                                      DeferredPipelineCompile &compile);

	// Frame-pushing interface.
	void next_frame_context();

	void wait_idle();

	// Set names for objects for debuggers and profilers.
	void set_name(const Buffer &buffer, const char *name);
	void set_name(const Image &image, const char *name);
	// Generic version.
	void set_name(uint64_t object, VkObjectType type, const char *name);

	// Submission interface, may be called from any thread at any time.
	void flush_frame();
	CommandBufferHandle request_command_buffer(CommandBuffer::Type type = CommandBuffer::Type::Generic);
	CommandBufferHandle request_command_buffer_for_thread(unsigned thread_index, CommandBuffer::Type type = CommandBuffer::Type::Generic);

	void submit(CommandBufferHandle &cmd,
	            unsigned semaphore_count = 0, Semaphore *semaphore = nullptr);

	void submit_empty(CommandBuffer::Type type,
	                  Semaphore *semaphore = nullptr);

	/* Without timeline semaphores: what is submitted to the queue so far
	 * signals fence, the caller's own, unsignalled. */
	void submit_empty_signal(CommandBuffer::Type type, VkFence fence);
	// Mark that there have been work submitted in this frame context outside our control
	// that accesses resources Vulkan::Device owns.
	void submit_discard(CommandBufferHandle &cmd);
	QueueIndices get_physical_queue_type(CommandBuffer::Type queue_type) const;

	// Request shaders and programs. These objects are owned by the Device.
	Shader *request_shader(const uint32_t *code, size_t size, const granite_resource_layout *layout = nullptr);
	Program *request_program(const uint32_t *compute_data, size_t compute_size,
	                         const granite_resource_layout *layout = nullptr);
	Program *request_program(Shader *vertex, Shader *fragment);
	Program *request_program(Shader *compute);
	/* Keeps a pipeline built ahead for @program's next miss, or destroys
	 * it when one for @hash is there (program_pipelines.c). */
	void stage_pipeline(Program &program, granite_hash hash, const Pipeline &pipeline);


	// Map and unmap buffer objects.
	void *map_host_buffer(const Buffer &buffer, MemoryAccessFlags access);
	void unmap_host_buffer(const Buffer &buffer, MemoryAccessFlags access);
	void unmap_host_buffer(const Buffer &buffer, MemoryAccessFlags access, VkDeviceSize offset, VkDeviceSize length);

	// Create buffers and images.
	/* @initial: info.size bytes the buffer starts with. */
	BufferHandle create_buffer(const granite_buffer_info &info, const void *initial = nullptr);

	/* A buffer whose contents the caller writes in place: begin_buffer_upload
	 * makes it and hands back where to write them (the buffer's own memory
	 * when the CPU can see it, else a staging buffer copied in on the
	 * transfer queue), finish_buffer_upload hands it over. nullptr when it
	 * cannot be had (finish then gives none). */
	uint8_t *begin_buffer_upload(const granite_buffer_info &info, BufferUpload &upload);
	BufferHandle finish_buffer_upload(BufferUpload &upload);
	bool begin_buffer_upload_into(const granite_buffer_info &info, BufferUpload &upload, uint32_t memory_type);
	/* With an upload (begin_image_upload, its levels written), the image
	 * starts with them; an upload that could not be had makes no image. */
	ImageHandle create_image(const granite_image_info &info, InitialImageBuffer *upload = nullptr);

	/* A host buffer for an image's levels (2D, one layer, an uncompressed
	 * format, info.levels of them), mapped: where the caller writes them,
	 * level by level at blits[level].bufferOffset, with no copy of its own.
	 * nullptr when it cannot be had. */
	uint8_t *begin_image_upload(const granite_image_info &info, InitialImageBuffer &upload);

	/* A texel buffer view, its cookie from the device; given back with
	 * destroy_buffer_view (after the GPU is done, as for every object). */
	bool create_buffer_view(const Buffer &buffer, VkFormat format, VkDeviceSize offset, VkDeviceSize range,
	                        granite_buffer_view *view);

	BindlessDescriptorPoolHandle create_bindless_descriptor_pool(BindlessResourceType type,
	                                                             unsigned num_sets, unsigned num_descriptors);

	// Render pass helpers.
	bool image_format_is_supported(VkFormat format, VkFormatFeatureFlags2KHR required, VkImageTiling tiling = VK_IMAGE_TILING_OPTIMAL) const;
	void get_format_properties(VkFormat format, VkFormatProperties3KHR *properties) const;

	// Semaphore API:

	void add_wait_semaphore(CommandBuffer::Type type, Semaphore semaphore, VkPipelineStageFlags2 stages, bool flush);

	// If transfer_ownership is set, Semaphore owns the VkSemaphore. Otherwise, application must
	// free the semaphore when GPU usage of it is complete.
	Semaphore request_semaphore(VkSemaphoreTypeKHR type, VkSemaphore handle = VK_NULL_HANDLE, bool transfer_ownership = false);
	/* Gives back an owned semaphore never handed to a wait. */
	void release_semaphore(Semaphore &semaphore);

	// The created semaphore does not hold ownership of the VkSemaphore object.
	// This is used when we want to wait on or signal an external timeline semaphore at a specific timeline value.
	// We must collapse the timeline to a "binary" semaphore before we can call submit_empty or add_wait_semaphore().
	Semaphore request_timeline_semaphore_as_binary(const Semaphore &timeline, uint64_t value);
	void wait_timeline(const Semaphore &timeline, uint64_t value);

	// For compat with existing code that uses this entry point.
	inline Semaphore request_legacy_semaphore() { return request_semaphore(VK_SEMAPHORE_TYPE_BINARY_KHR); }

	inline VkDevice get_device() const
	{
		return device;
	}

	inline VkPhysicalDevice get_physical_device() const
	{
		return gpu;
	}

	inline const VkPhysicalDeviceMemoryProperties &get_memory_properties() const
	{
		return mem_props;
	}

	inline const VkPhysicalDeviceProperties &get_gpu_properties() const
	{
		return gpu_props;
	}

	void get_memory_budget(HeapBudget *budget);

	const VkSampler *get_stock_samplers() const
	{
		return stock_samplers;
	}

	// For some platforms, the device and queue might be shared, possibly across threads, so need some mechanism to
	// lock the global device and queue.
	/* The frontend's hold on the queue around each submit and wait idle:
	 * @lock and @unlock called with @user (either may be NULL) */
	void set_queue_lock(void (*lock)(void *user), void (*unlock)(void *user), void *user);

	const ImplementationWorkarounds &get_workarounds() const
	{
		return workarounds;
	}

	const DeviceFeatures &get_device_features() const
	{
		return ext;
	}

	/* What command buffers build pipelines with and reach the device
	 * through (cmdbuf.c). */
	const granite_pipeline_builder &get_pipeline_builder() const
	{
		return pipeline_builder;
	}
	/* (render passes asked for by the C recording passes) */
	granite_object_caches *get_object_caches()
	{
		return &caches;
	}
	const granite_cmdbuf_hooks &get_cmdbuf_hooks() const
	{
		return cmdbuf_hooks;
	}

	bool consumes_debug_markers() const
	{
		return debug_marker_sensitive;
	}

	/* the device's subgroup sizes, as the pipeline builders take them */
	void get_subgroup_caps(granite_subgroup_caps *caps) const;
	bool supports_subgroup_size_log2(bool subgroup_full_group,
	                                 uint8_t subgroup_minimum_size_log2,
	                                 uint8_t subgroup_maximum_size_log2,
	                                 VkShaderStageFlagBits stage = VK_SHADER_STAGE_COMPUTE_BIT) const;

private:
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice gpu = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	const VulkanDeviceTable *table = nullptr;
	QueueInfo queue_info; /* (no queues until set_context) */
	unsigned num_thread_indices = 1;

	retro_atomic_64_t cookie;

	uint64_t allocate_cookie();

	void request_uniform_block(BufferBlock &block, VkDeviceSize size);
	void request_staging_block(BufferBlock &block, VkDeviceSize size);

	const RenderPass *request_render_pass(const RenderPassInfo &info, bool compatible);

	VkPhysicalDeviceMemoryProperties mem_props;
	VkPhysicalDeviceProperties gpu_props;

	DeviceFeatures ext;
	bool debug_marker_sensitive = false;
	granite_pipeline_builder pipeline_builder = {};
	granite_handle_owner handle_owner = {};
	static void retire_buffer(void *self, granite_buffer_handle *handle);
	static void retire_image(void *self, granite_image_handle *handle);
	granite_cmdbuf_hooks cmdbuf_hooks = {};
	void init_stock_samplers();
	void init_timeline_semaphores();
	void deinit_timeline_semaphores();

	// Make sure this is deleted last.
	HandlePool handle_pool;

	struct Managers
	{
		/* memory_allocator.h, zeroed until set up and let go last */
		struct Memory : granite_device_allocator
		{
			Memory() : granite_device_allocator() {}
			~Memory() { granite_device_allocator_deinit(this); }
		} memory;
		/* sync_pool.h, zeroed until set up and let go with the device */
		struct SyncPool : granite_sync_pool
		{
			SyncPool() : granite_sync_pool() {}
			~SyncPool() { granite_sync_pool_deinit(this); }
		} sync;
		/* buffer_pool.h, the uniform and the staging blocks: emptied by
		 * wait_idle, let go with the device */
		struct UploadPool : granite_buffer_pool
		{
			UploadPool() : granite_buffer_pool() {}
			~UploadPool() { granite_buffer_pool_deinit(this); }
		} ubo, staging;
	};
	/* @block handed back (to @pool, or to @recycle when it was used) and
	 * one of at least @size taken in its place (none for 0) */
	void request_block(BufferBlock &block, VkDeviceSize size, granite_buffer_pool &pool,
	                   std::vector<BufferBlock> &recycle);
	/* A block of @pool's of at least @minimum_size, kept or made */
	BufferBlock request_pool_block(granite_buffer_pool &pool, VkDeviceSize minimum_size);
	/* @block back to @pool (kept if it has room), emptied */
	void recycle_pool_block(granite_buffer_pool &pool, BufferBlock &block);
	BufferBlock make_pool_block(const granite_buffer_pool &pool, BufferHandle buffer, VkDeviceSize size);
	/* (a kept block's buffer let go, @pool emptied) */
	static void clear_pool(granite_buffer_pool &pool);

	Managers managers;

	struct
	{
		/* Command buffers requested and not yet submitted. The frame
		 * advances only at zero; it sleeps on drained until then. */
		retro_atomic_int_t counter;
		retro_eventcount_t drained;
		bool drained_ok = false;
		bool async_frame_context = false;
	} lock;
	/* Until no command buffer is outstanding. */
	void wait_drained();

	struct PerFrame
	{
		PerFrame(Device *device, unsigned index);
		~PerFrame();
		void operator=(const PerFrame &) = delete;
		PerFrame(const PerFrame &) = delete;

		bool wait(uint64_t timeout);
		void begin();
		void trim_command_pools();

		Device &device;
		unsigned frame_index;
		const VulkanDeviceTable &table;
		Managers &managers;

		/* A command pool a thread index, a queue: num_cmd_pools of each,
		 * made with the frame (zeroed, so one not made deinits as
		 * nothing). */
		granite_command_pool *cmd_pools[QUEUE_INDEX_COUNT] = {};
		unsigned num_cmd_pools = 0;
		VkSemaphore timeline_semaphores[QUEUE_INDEX_COUNT] = {};
		uint64_t timeline_fences[QUEUE_INDEX_COUNT] = {};

		std::vector<BufferBlock> ubo_blocks;
		std::vector<BufferBlock> staging_blocks;

		std::vector<VkFence> wait_and_recycle_fences;

		/* What was handed back through Device::deferred, kept as the
		 * lists' own nodes (taken whole, in order): nothing is copied out
		 * of them until the frame retires it. */
		struct Retired
		{
			granite_deferred_node *head = nullptr;
			granite_deferred_node **tail = &head;
		};

		Retired destroyed_framebuffers;
		Retired destroyed_image_views;
		Retired destroyed_buffer_views;
		Retired destroyed_images;
		Retired destroyed_buffers;
		Retired destroyed_descriptor_pools;
		std::vector<CommandBufferHandle> submissions[QUEUE_INDEX_COUNT];
		/* (the waits' own, pushed here on the submitting thread) */
		std::vector<VkSemaphore> recycled_semaphores;
		Retired handed_back_semaphores;
		Retired destroyed_semaphores;

		bool in_destructor = false;
	};
	/* What any thread hands back for deletion or recycling: pushed
	 * without a lock, and filed into the frame that is current when the
	 * frame advances (drain_deferred). An item filed a frame late is
	 * deleted a frame late, which is always safe. Declared before
	 * per_frame, so it outlives the frames that drain it as they go. */
	struct Deferred
	{
		/* (deferred_list.c: each holding values of one type, copied in) */
		granite_deferred_list destroyed_framebuffers;
		granite_deferred_list destroyed_image_views;
		granite_deferred_list destroyed_buffer_views;
		granite_deferred_list destroyed_images;
		granite_deferred_list destroyed_buffers;
		granite_deferred_list destroyed_descriptor_pools;
		granite_deferred_list recycled_semaphores;
		granite_deferred_list destroyed_semaphores;
		Deferred();
		~Deferred();
		Deferred(const Deferred &) = delete;
		void operator=(const Deferred &) = delete;
	} deferred;
	/* Files everything handed back so far into @f. Called where the
	 * frame advances, in wait_idle, and by a frame as it is destroyed. */
	void drain_deferred(PerFrame &f);
	static void take_deferred(granite_deferred_list &list, PerFrame::Retired &retired);
	template <typename T, typename F>
	static void retire_deferred(granite_deferred_list &list, PerFrame::Retired &retired, F &&func);

	// The per frame structure must be destroyed after
	// the hashmap data structures below, so it must be declared before.
	std::vector<std::unique_ptr<PerFrame>> per_frame;

	struct QueueData
	{
		granite_queue_waits waits = {}; /* (batch_composer.h) */
		bool need_fence = false;

		VkSemaphore timeline_semaphore = VK_NULL_HANDLE;
		uint64_t current_timeline = 0;
		uint32_t implicit_sync_to_queues = 0;
		uint32_t has_incoming_queue_dependencies = 0;
	} queue_data[QUEUE_INDEX_COUNT];

	/* A fence set on the way in is the caller's, signalled in place of
	 * one from the pool. */
	struct InternalFence
	{
		VkFence fence;
		VkSemaphore timeline;
		uint64_t value;
	};

	void submit_queue(QueueIndices physical_type, InternalFence *fence,
	                  Semaphore *external_semaphore = nullptr,
	                  unsigned semaphore_count = 0,
	                  Semaphore *semaphore = nullptr);

	PerFrame &frame()
	{
		VK_ASSERT(frame_context_index < per_frame.size());
		VK_ASSERT(per_frame[frame_context_index]);
		return *per_frame[frame_context_index];
	}

	unsigned frame_context_index = 0;


	/* made with the device, kept until it goes */
	VkSampler stock_samplers[GRANITE_STOCK_SAMPLER_COUNT] = {};

	/* shaders, programs, pipeline layouts, set allocators, render passes
	 * (object_cache.c) */
	granite_object_caches caches;

	VkPipelineCache legacy_pipeline_cache = VK_NULL_HANDLE;

	/* (pipeline_records.c) */
	granite_pipeline_records *records = nullptr;
	granite_pipeline_handoff handoff = {};

	void (*queue_lock_callback)(void *user) = nullptr;
	void (*queue_unlock_callback)(void *user) = nullptr;
	void *queue_lock_user = nullptr;
	void flush_frame_nolock(QueueIndices physical_type);
	void submit_empty_inner(QueueIndices type, InternalFence *fence,
	                        Semaphore *external_semaphore,
	                        unsigned semaphore_count,
	                        Semaphore *semaphore);

	/* One submission's batches at a time, under the device's lock
	 * (batch_composer.h). */
	granite_batch batch;
	void add_queue_wait(QueueData &data, const Semaphore &semaphore, VkPipelineStageFlags2 stages);
	static void recycle_waited_semaphore(void *frame, VkSemaphore semaphore);
	void emit_queue_signals(Semaphore *external_semaphore,
	                        VkSemaphore sem, uint64_t timeline, InternalFence *fence,
	                        unsigned semaphore_count, Semaphore *semaphores);
	void emit_implicit_sync_to_queues(QueueIndices physical_type);
	VkResult submit_batches(VkQueue queue, VkFence fence);
	VkResult queue_submit(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence);

	void destroy_buffer(VkBuffer buffer, const gs_vk_alloc_t &alloc);
	void destroy_image(VkImage image, const gs_vk_alloc_t &alloc);
	void destroy_image_view(VkImageView view);
public:
	/* (all zero again after; nothing for one all zero) */
	void destroy_buffer_view(granite_buffer_view &view);
private:
	void destroy_framebuffer(VkFramebuffer framebuffer);
	void destroy_semaphore(VkSemaphore semaphore);
	void recycle_semaphore(VkSemaphore semaphore);
	void destroy_descriptor_pool(VkDescriptorPool desc_pool);

	void flush_frame_nolock();
	CommandBufferHandle request_command_buffer_nolock(unsigned thread_index, CommandBuffer::Type type);
	void submit_discard_nolock(CommandBufferHandle &cmd);
	void submit_and_sync_to_queues(CommandBufferHandle &cmd, uint32_t sync_to_queues);
	void submit_nolock(CommandBufferHandle cmd,
	                   unsigned semaphore_count, Semaphore *semaphore);
	void submit_empty_nolock(QueueIndices physical_type, Semaphore *semaphore);
	void add_wait_semaphore_nolock(QueueIndices type, Semaphore semaphore,
	                               VkPipelineStageFlags2 stages, bool flush);

	void request_uniform_block_nolock(BufferBlock &block, VkDeviceSize size);
	void request_staging_block_nolock(BufferBlock &block, VkDeviceSize size);

	void add_frame_counter_nolock();
	void decrement_frame_counter_nolock();
	void wait_idle_nolock();
	void end_frame_nolock();

	ImplementationWorkarounds workarounds;
	void init_workarounds();



	void promote_read_write_caches_to_read_only();
};

using DeviceHandle = Util::IntrusivePtr<Device>;
}
