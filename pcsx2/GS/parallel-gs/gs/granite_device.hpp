#pragma once

/* The renderer's C++ face of Granite, until the renderer is C: the C
 * device (Granite/vulkan/device.h) as Vulkan::Device, its handles held
 * by Util::IntrusivePtr, and the old names the renderer still uses.
 * Nothing here holds state of its own; it goes with gs_renderer.cpp,
 * gs_interface.cpp and GSRendererPGS.cpp as they are converted. */

#include <string.h>
#include "device.h"
#include "cmdbuf_handles.h"
#include "resource_layout.h"
#include "intrusive.hpp"

/* (IntrusivePtr's retain and release for the C handles) */
inline void granite_intrusive_retain(granite_buffer_handle *handle)
{
	granite_buffer_retain(handle);
}
inline void granite_intrusive_release(granite_buffer_handle *handle)
{
	granite_buffer_release(handle);
}
inline void granite_intrusive_retain(granite_image_handle *handle)
{
	granite_image_retain(handle);
}
inline void granite_intrusive_release(granite_image_handle *handle)
{
	granite_image_release(handle);
}

namespace Vulkan
{
constexpr unsigned VULKAN_NUM_DESCRIPTOR_SETS = GRANITE_NUM_DESCRIPTOR_SETS;
constexpr unsigned VULKAN_NUM_BINDINGS = GRANITE_NUM_BINDINGS;
constexpr unsigned VULKAN_NUM_BINDINGS_BINDLESS_VARYING = GRANITE_NUM_BINDINGS_BINDLESS_VARYING;
constexpr unsigned VULKAN_NUM_ATTACHMENTS = GRANITE_NUM_ATTACHMENTS;
constexpr unsigned VULKAN_PUSH_CONSTANT_SIZE = GRANITE_PUSH_CONSTANT_SIZE;
constexpr unsigned VULKAN_MAX_UBO_SIZE = GRANITE_MAX_UBO_SIZE;
constexpr unsigned VULKAN_NUM_USER_SPEC_CONSTANTS = GRANITE_NUM_USER_SPEC_CONSTANTS;

enum QueueIndices
{
	QUEUE_INDEX_GRAPHICS = GRANITE_QUEUE_GRAPHICS,
	QUEUE_INDEX_TRANSFER = GRANITE_QUEUE_TRANSFER,
	QUEUE_INDEX_COUNT = GRANITE_QUEUE_COUNT
};
enum MemoryAccessFlag : uint32_t
{
	MEMORY_ACCESS_WRITE_BIT = GRANITE_MEMORY_ACCESS_WRITE_BIT,
	MEMORY_ACCESS_READ_BIT = GRANITE_MEMORY_ACCESS_READ_BIT,
	MEMORY_ACCESS_READ_WRITE_BIT = MEMORY_ACCESS_WRITE_BIT | MEMORY_ACCESS_READ_BIT
};
using MemoryAccessFlags = uint32_t;

typedef ::granite_buffer_handle Buffer;
typedef ::granite_image_handle Image;
using BufferHandle = Util::IntrusivePtr<Buffer>;
using ImageHandle = Util::IntrusivePtr<Image>;
typedef granite_semaphore Semaphore;
typedef granite_pipeline_compile DeferredPipelineCompile;
typedef granite_shader Shader;
typedef granite_program Program;
typedef granite_pipeline Pipeline;
typedef granite_cached_render_pass RenderPass;
typedef granite_render_pass_signature RenderPassSignature;
typedef granite_render_pass_info RenderPassInfo;
typedef granite_heap_budget HeapBudget;
typedef granite_device_features DeviceFeatures;

struct ResourceLayout : granite_resource_layout
{
	ResourceLayout() : granite_resource_layout() {}
	enum { Version = GRANITE_RESOURCE_LAYOUT_VERSION };
	bool unserialize(const uint8_t *data, size_t size)
	{
		return granite_resource_layout_read(static_cast<granite_resource_layout *>(this),
		                                    sizeof(granite_resource_layout), data, size, Version) != 0;
	}
};

/* (the upload structs, their buffers let go with them) */
struct InitialImageBuffer : granite_image_upload
{
	InitialImageBuffer() : granite_image_upload() {}
	~InitialImageBuffer()
	{
		if (buffer)
			granite_buffer_release(buffer);
	}
	InitialImageBuffer(const InitialImageBuffer &) = delete;
	void operator=(const InitialImageBuffer &) = delete;
};

struct BufferUpload : granite_buffer_upload
{
	BufferUpload() : granite_buffer_upload() {}
	~BufferUpload()
	{
		if (buffer)
			granite_buffer_release(buffer);
		if (staging)
			granite_buffer_release(staging);
	}
	BufferUpload(const BufferUpload &) = delete;
	void operator=(const BufferUpload &) = delete;
};

/* A scratch range of a command buffer's staging block. */
struct BufferBlockAllocation
{
	uint8_t *host;
	BufferHandle buffer;
	VkDeviceSize offset;
	VkDeviceSize padded_size;
};

inline BufferBlockAllocation request_scratch_buffer_memory(granite_cmdbuf *cmd, VkDeviceSize size)
{
	granite_block_allocation data;
	granite_device_scratch(cmd, size, &data);
	return { data.host, BufferHandle(const_cast<Buffer *>(data.buffer)), data.offset, data.padded_size };
}

struct Device : granite_device
{
	typedef granite_compute_pipeline_record ComputePipelineRecord;
	typedef granite_graphics_pipeline_record GraphicsPipelineRecord;
	enum { COMPUTE_PIPELINE_RECORDS = GRANITE_COMPUTE_PIPELINE_RECORDS };
	enum { GRAPHICS_PIPELINE_RECORDS = GRANITE_GRAPHICS_PIPELINE_RECORDS };

	Device() { granite_device_init(this); }
	~Device() { granite_device_free(this); }
	Device(const Device &) = delete;
	void operator=(const Device &) = delete;

	void set_context(const granite_context &context) { granite_device_set_context(this, &context); }
	void init_frame_contexts(unsigned count) { granite_device_init_frame_contexts(this, count); }
	bool reserve_image_handles(size_t n) { return granite_device_reserve_image_handles(this, n) != 0; }
	const VulkanDeviceTable &get_device_table() const { return *table; }
	VkDevice get_device() const { return device; }
	VkPhysicalDevice get_physical_device() const { return gpu; }
	const VkPhysicalDeviceMemoryProperties &get_memory_properties() const { return mem_props; }
	const VkPhysicalDeviceProperties &get_gpu_properties() const { return gpu_props; }
	const DeviceFeatures &get_device_features() const { return ext; }
	const granite_pipeline_builder &get_pipeline_builder() const { return pipeline_builder; }
	granite_object_caches *get_object_caches() { return &caches; }
	const VkSampler *get_stock_samplers() const { return stock_samplers; }
	bool consumes_debug_markers() const { return debug_marker_sensitive != 0; }
	void get_memory_budget(HeapBudget *budget) { granite_device_memory_budget(this, budget); }
	void set_queue_lock(void (*lock)(void *), void (*unlock)(void *), void *user)
	{
		granite_device_set_queue_lock(this, lock, unlock, user);
	}
	bool supports_subgroup_size_log2(bool full, uint8_t min_log2, uint8_t max_log2,
	                                 VkShaderStageFlagBits stage = VK_SHADER_STAGE_COMPUTE_BIT) const
	{
		return granite_device_supports_subgroup_size_log2(this, full, min_log2, max_log2, stage) != 0;
	}
	bool image_format_is_supported(VkFormat format, VkFormatFeatureFlags2 required,
	                               VkImageTiling tiling = VK_IMAGE_TILING_OPTIMAL) const
	{
		return granite_device_format_supported(this, format, required, tiling) != 0;
	}
	void get_format_properties(VkFormat format, VkFormatProperties3 *properties) const
	{
		granite_device_format_properties(this, format, properties);
	}

	size_t get_pipeline_cache_size() { return granite_device_pipeline_cache_size(this); }
	bool get_pipeline_cache_data(uint8_t *data, size_t size)
	{
		return granite_device_pipeline_cache_data(this, data, size) != 0;
	}
	bool init_pipeline_cache(const uint8_t *data, size_t size)
	{
		return granite_device_init_pipeline_cache(this, data, size) != 0;
	}
	void record_compute_pipeline(const DeferredPipelineCompile &c) { granite_device_record_compute_pipeline(this, &c); }
	void record_graphics_pipeline(const DeferredPipelineCompile &c) { granite_device_record_graphics_pipeline(this, &c); }
	unsigned get_compute_pipeline_records(const ComputePipelineRecord **r) const
	{
		return granite_device_compute_pipeline_records(this, r);
	}
	unsigned get_graphics_pipeline_records(const GraphicsPipelineRecord **r) const
	{
		return granite_device_graphics_pipeline_records(this, r);
	}
	bool resolve_compute_pipeline_record(const ComputePipelineRecord &r, DeferredPipelineCompile &c) const
	{
		return granite_device_resolve_compute_pipeline_record(this, &r, &c) != 0;
	}
	bool resolve_graphics_pipeline_record(const GraphicsPipelineRecord &r, DeferredPipelineCompile &c)
	{
		return granite_device_resolve_graphics_pipeline_record(this, &r, &c) != 0;
	}
	const RenderPass *recreate_render_pass(const RenderPassSignature &sig, const RenderPassInfo *ops = nullptr)
	{
		return granite_device_recreate_render_pass(this, &sig, ops);
	}
	bool open_pipeline_handoff(unsigned n, const size_t *jobs)
	{
		return granite_device_open_pipeline_handoff(this, n, jobs) != 0;
	}
	void hand_over_pipeline(unsigned builder, Program *program, granite_hash hash, const Pipeline &pipeline)
	{
		granite_device_hand_over_pipeline(this, builder, program, hash, pipeline);
	}
	void collect_built_pipelines() { granite_device_collect_built_pipelines(this); }
	void close_pipeline_handoff() { granite_device_close_pipeline_handoff(this); }
	void stage_pipeline(Program &program, granite_hash hash, const Pipeline &pipeline)
	{
		granite_device_stage_pipeline(this, &program, hash, pipeline);
	}

	void next_frame_context() { granite_device_next_frame_context(this); }
	void wait_idle() { granite_device_wait_idle(this); }
	void flush_frame() { granite_device_flush_frame(this); }
	granite_cmdbuf *request_command_buffer(QueueIndices type = QUEUE_INDEX_GRAPHICS)
	{
		return granite_device_request_command_buffer(this, type);
	}
	void submit(granite_cmdbuf *&cmd, unsigned count = 0, Semaphore *semaphores = nullptr)
	{
		granite_device_submit(this, &cmd, count, semaphores);
	}
	void submit_discard(granite_cmdbuf *&cmd) { granite_device_submit_discard(this, &cmd); }
	void submit_empty(QueueIndices type, Semaphore *semaphore = nullptr)
	{
		granite_device_submit_empty(this, type, semaphore);
	}
	void submit_empty_signal(QueueIndices type, VkFence fence) { granite_device_submit_empty_signal(this, type, fence); }

	void add_wait_semaphore(QueueIndices type, Semaphore semaphore, VkPipelineStageFlags2 stages, bool flush)
	{
		granite_device_add_wait_semaphore(this, type, semaphore, stages, flush);
	}
	Semaphore request_semaphore(VkSemaphoreType type, VkSemaphore handle = VK_NULL_HANDLE, bool owned = false)
	{
		return granite_device_request_semaphore(this, type, handle, owned);
	}
	void release_semaphore(Semaphore &semaphore) { granite_device_release_semaphore(this, &semaphore); }
	Semaphore request_timeline_semaphore_as_binary(const Semaphore &timeline, uint64_t value)
	{
		return granite_device_timeline_as_binary(&timeline, value);
	}
	void wait_timeline(const Semaphore &timeline, uint64_t value) { granite_device_wait_timeline(this, &timeline, value); }

	Shader *request_shader(const uint32_t *code, size_t size, const granite_resource_layout *layout = nullptr)
	{
		return granite_device_request_shader(this, code, size, layout);
	}
	Program *request_program(const uint32_t *code, size_t size, const granite_resource_layout *layout = nullptr)
	{
		return granite_device_request_compute_program(this, code, size, layout);
	}
	Program *request_program(Shader *vertex, Shader *fragment)
	{
		return granite_device_request_program(this, vertex, fragment);
	}

	void *map_host_buffer(const Buffer &buffer, MemoryAccessFlags access)
	{
		return granite_device_map_buffer(this, &buffer, access);
	}
	void unmap_host_buffer(const Buffer &buffer, MemoryAccessFlags access)
	{
		granite_device_unmap_buffer(this, &buffer, access);
	}
	void unmap_host_buffer(const Buffer &buffer, MemoryAccessFlags access, VkDeviceSize offset, VkDeviceSize length)
	{
		granite_device_unmap_buffer_range(this, &buffer, access, offset, length);
	}
	BufferHandle create_buffer(const granite_buffer_info &info, const void *initial = nullptr)
	{
		return BufferHandle(granite_device_create_buffer(this, &info, initial));
	}
	uint8_t *begin_buffer_upload(const granite_buffer_info &info, BufferUpload &upload)
	{
		return granite_device_begin_buffer_upload(this, &info, &upload);
	}
	BufferHandle finish_buffer_upload(BufferUpload &upload)
	{
		return BufferHandle(granite_device_finish_buffer_upload(this, &upload));
	}
	ImageHandle create_image(const granite_image_info &info, InitialImageBuffer *upload = nullptr)
	{
		return ImageHandle(granite_device_create_image(this, &info, upload));
	}
	uint8_t *begin_image_upload(const granite_image_info &info, InitialImageBuffer &upload)
	{
		return granite_device_begin_image_upload(this, &info, &upload);
	}
	bool create_buffer_view(const Buffer &buffer, VkFormat format, VkDeviceSize offset, VkDeviceSize range,
	                        granite_buffer_view *view)
	{
		return granite_device_create_buffer_view(this, &buffer, format, offset, range, view) != 0;
	}
	void destroy_buffer_view(granite_buffer_view &view) { granite_device_destroy_buffer_view(this, &view); }
	granite_bindless_pool *create_bindless_descriptor_pool(unsigned num_sets, unsigned num_descriptors)
	{
		return granite_device_create_bindless_pool(this, num_sets, num_descriptors);
	}
	void release_bindless_pool(granite_bindless_pool *pool) { granite_device_release_bindless_pool(this, pool); }

	void set_name(const Buffer &buffer, const char *name) { granite_device_name_buffer(this, &buffer, name); }
	void set_name(const Image &image, const char *name) { granite_device_name_image(this, &image, name); }
	void set_name(uint64_t object, VkObjectType type, const char *name)
	{
		granite_device_set_name(this, object, type, name);
	}
};
}
