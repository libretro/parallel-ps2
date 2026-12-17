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

#define NOMINMAX
#include <compat/intrinsics.h>
#include <retro_atomic.h>
#include "device.hpp"
#include "render_pass.h"
#include "pipeline_records.h"
#include "pipeline_cache.h"
#include "resource_layout.h"

static_assert(int(Vulkan::ShaderStage::Count) == GRANITE_NUM_SHADER_STAGES_ALL,
              "resource_layout.c merges a layout per shader stage");

static_assert(sizeof(granite_hash) + VK_UUID_SIZE == GRANITE_PIPELINE_CACHE_HEADER,
              "the pipeline cache's header on disk is the UUID and a hash");
#include <retro_spsc.h>
#include "image_format.h"
#include "memory_select.h"
#include "batch_composer.h"
#include <algorithm>
#include <limits>
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "thread_id.h"
#ifdef ENABLE_PCSX2_PROFILER
extern "C" void pcsx2_profile_pipeline_handover(void);
#endif
/* The device's state has one owner at a time and no lock (owned.hpp). */
#define LOCK() OWNED()
#define LOCK_MEMORY() OWNED()
#define DRAIN_FRAME_LOCK() \
	OWNED(); \
	wait_drained()

using namespace Util;

namespace Vulkan
{
static const QueueIndices queue_flush_order[] = {
	QUEUE_INDEX_TRANSFER,
	QUEUE_INDEX_GRAPHICS,
};

Device::Device()
{
	granite_device_features_init(&ext);
	granite_queue_info_init(&queue_info);
	records = granite_pipeline_records_create();
	if (!granite_batch_init(&batch))
		LOGE("Failed to allocate the submission batches.\n");
	for (auto &data : queue_data)
		if (!granite_queue_waits_init(&data.waits))
			LOGE("Failed to allocate a queue's waits.\n");
	retro_atomic_64_init(&cookie, 0);
	retro_atomic_int_init(&lock.counter, 0);
	lock.drained_ok = retro_eventcount_init(&lock.drained);
}

Semaphore Device::request_semaphore(VkSemaphoreType type, VkSemaphore vk_semaphore, bool transfer_ownership)
{
	Semaphore ret;
	if (type == VK_SEMAPHORE_TYPE_TIMELINE && !ext.vk12_features.timelineSemaphore)
	{
		LOGE("Timeline semaphores not supported.\n");
		return ret;
	}

	if (vk_semaphore == VK_NULL_HANDLE)
	{
		if (type == VK_SEMAPHORE_TYPE_BINARY)
		{
			LOCK();
			vk_semaphore = granite_sync_pool_semaphore(&managers.sync);
		}
		else
		{
			VkSemaphoreTypeCreateInfo type_info = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
			VkSemaphoreCreateInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
			info.pNext = &type_info;
			type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
			type_info.initialValue = 0;
			if (table->vkCreateSemaphore(device, &info, nullptr, &vk_semaphore) != VK_SUCCESS)
			{
				LOGE("Failed to create semaphore.\n");
				return ret;
			}
		}
		transfer_ownership = true;
	}

	ret.semaphore = vk_semaphore;
	ret.timeline = type == VK_SEMAPHORE_TYPE_TIMELINE;
	ret.owned = transfer_ownership;
	return ret;
}

void Device::release_semaphore(Semaphore &semaphore)
{
	if (semaphore.owned)
	{
		/* A binary one signalled and never waited for cannot be reused */
		if (semaphore.timeline || semaphore.signalled)
			destroy_semaphore(semaphore.semaphore);
		else
			recycle_semaphore(semaphore.semaphore);
	}
	semaphore = Semaphore();
}

Semaphore Device::request_timeline_semaphore_as_binary(const Semaphore &timeline, uint64_t value)
{
	Semaphore ret;
	VK_ASSERT(timeline.timeline && !timeline.value);
	ret.semaphore = timeline.semaphore;
	ret.value = value;
	ret.timeline = true;
	return ret;
}

void Device::wait_timeline(const Semaphore &timeline, uint64_t value)
{
	VkSemaphoreWaitInfo wait_info = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
	VK_ASSERT(timeline.timeline);
	wait_info.pSemaphores = &timeline.semaphore;
	wait_info.semaphoreCount = 1;
	wait_info.pValues = &value;
	table->vkWaitSemaphores(device, &wait_info, UINT64_MAX);
}

void Device::add_wait_semaphore(CommandBuffer::Type type, Semaphore semaphore, VkPipelineStageFlags2 stages, bool flush)
{
	VK_ASSERT(semaphore.signalled);

	LOCK();
	add_wait_semaphore_nolock(get_physical_queue_type(type), std::move(semaphore), stages, flush);
}

void Device::add_wait_semaphore_nolock(QueueIndices physical_type, Semaphore semaphore,
                                       VkPipelineStageFlags2 stages, bool flush)
{
	if (flush)
		flush_frame_nolock(physical_type);
	auto &data = queue_data[physical_type];
	add_queue_wait(data, semaphore, stages);
	data.need_fence = true;

	// Sanity check.
	VK_ASSERT(data.waits.count < 16 * 1024);
}

void Device::add_queue_wait(QueueData &data, const Semaphore &semaphore, VkPipelineStageFlags2 stages)
{
	if (!granite_queue_waits_push(&data.waits, semaphore.semaphore, semaphore.value, stages,
	                              semaphore.timeline, semaphore.owned))
		LOGE("Out of memory for a queue's waits.\n");
}

void *Device::map_host_buffer(const Buffer &buffer, MemoryAccessFlags access)
{
	void *host = managers.memory.map_memory(buffer.get_allocation(), access, 0, buffer.get_create_info().size);
	return host;
}

void Device::unmap_host_buffer(const Buffer &buffer, MemoryAccessFlags access)
{
	managers.memory.unmap_memory(buffer.get_allocation(), access, 0, buffer.get_create_info().size);
}

void Device::unmap_host_buffer(const Buffer &buffer, MemoryAccessFlags access, VkDeviceSize offset, VkDeviceSize length)
{
	VK_ASSERT(offset + length <= buffer.get_create_info().size);
	managers.memory.unmap_memory(buffer.get_allocation(), access, offset, length);
}

Shader *Device::request_shader(const uint32_t *data, size_t size, const ResourceLayout *layout)
{
	auto hash = Shader::hash(data, size);
	auto *ret = shaders.find(hash);
	if (!ret)
		ret = shaders.emplace_yield(hash, hash, this, data, size, layout);
	return ret;
}

Program *Device::request_program(Vulkan::Shader *compute_shader)
{
	if (!compute_shader)
		return nullptr;

	const granite_hash hash = granite_program_hash(compute_shader->get_hash(), 0, 0);
	auto *ret = programs.find(hash);
	if (!ret)
		ret = programs.emplace_yield(hash, this, compute_shader);
	return ret;
}

Program *Device::request_program(const uint32_t *compute_data, size_t compute_size, const ResourceLayout *layout)
{
	if (!compute_size)
		return nullptr;

	auto *compute_shader = request_shader(compute_data, compute_size, layout);
	return request_program(compute_shader);
}

Program *Device::request_program(Shader *vertex, Shader *fragment)
{
	if (!vertex || !fragment)
		return nullptr;

	const granite_hash hash = granite_program_hash(vertex->get_hash(), fragment->get_hash(), 1);
	auto *ret = programs.find(hash);

	if (!ret)
		ret = programs.emplace_yield(hash, this, vertex, fragment);
	return ret;
}

const PipelineLayout *Device::request_pipeline_layout(const CombinedResourceLayout &layout)
{
	const granite_hash hash = granite_combined_layout_hash(&layout);
	auto *ret = pipeline_layouts.find(hash);
	if (!ret)
		ret = pipeline_layouts.emplace_yield(hash, hash, this, layout);
	return ret;
}

DescriptorSetAllocator *Device::request_descriptor_set_allocator(const DescriptorSetLayout &layout, const uint32_t *stages_for_bindings)
{
	const granite_hash hash = granite_set_allocator_hash(&layout, stages_for_bindings);

	auto *ret = descriptor_set_allocators.find(hash);
	if (!ret)
		ret = descriptor_set_allocators.emplace_yield(hash, hash, this, layout, stages_for_bindings);
	return ret;
}

/* A program's combined layout from its shaders' (resource_layout.c). */
void Device::bake_program(Program &program)
{
	const granite_resource_layout *stages[GRANITE_NUM_SHADER_STAGES_ALL];
	for (unsigned i = 0; i < GRANITE_NUM_SHADER_STAGES_ALL; i++)
	{
		const Shader *shader = program.get_shader(static_cast<ShaderStage>(i));
		stages[i] = shader ? &shader->get_layout() : nullptr;
	}
	CombinedResourceLayout layout;
	granite_combined_layout_merge(&layout, stages);

	program.set_pipeline_layout(request_pipeline_layout(layout));
}

/* The pipeline cache on disk: pipeline_cache.c. */
bool Device::init_pipeline_cache(const uint8_t *data, size_t size)
{
	return granite_pipeline_cache_create(device, table, data, size, gpu_props.pipelineCacheUUID,
	                                     &legacy_pipeline_cache) != 0;
}

void Device::record_compute_pipeline(const DeferredPipelineCompile &compile)
{
	ComputePipelineRecord r;
	unsigned i;
	r.program_hash      = compile.program->get_hash();
	r.pipeline_hash     = compile.hash;
	for (i = 0; i < 3; i++)
		r.static_words[i] = compile.static_state.words[i];
	for (i = 0; i < VULKAN_NUM_USER_SPEC_CONSTANTS; i++)
		r.spec_constants[i] = compile.potential_static_state.spec_constants[i];
	r.spec_masks        = compile.potential_static_state.spec_constant_mask;
	r.subgroup_size_tag = compile.subgroup_size_tag;
	granite_pipeline_records_add_compute(records, &r);
}

unsigned Device::get_compute_pipeline_records(const ComputePipelineRecord **out) const
{
	return granite_pipeline_records_compute(records, out);
}

bool Device::resolve_compute_pipeline_record(const ComputePipelineRecord &record,
                                             DeferredPipelineCompile &compile) const
{
	unsigned i;
	Program *program = programs.find(record.program_hash);

	if (!program || !program->get_shader(ShaderStage::Compute) || !program->get_pipeline_layout())
		return false;
	compile = DeferredPipelineCompile();
	compile.program = program;
	compile.layout  = program->get_pipeline_layout();
	for (i = 0; i < 3; i++)
		compile.static_state.words[i] = record.static_words[i];
	for (i = 0; i < VULKAN_NUM_USER_SPEC_CONSTANTS; i++)
		compile.potential_static_state.spec_constants[i] = record.spec_constants[i];
	compile.potential_static_state.spec_constant_mask = uint8_t(record.spec_masks & 0xff);
	compile.subgroup_size_tag = record.subgroup_size_tag;
	compile.cache             = legacy_pipeline_cache;
	CommandBuffer::update_hash_compute_pipeline(compile);
	return compile.hash == record.pipeline_hash;
}

void Device::record_graphics_pipeline(const DeferredPipelineCompile &compile)
{
	GraphicsPipelineRecord r;
	unsigned i;
	r.program_hash     = compile.program->get_hash();
	r.pipeline_hash    = compile.hash;
	r.render_pass_hash = compile.compatible_render_pass->get_hash();
	for (i = 0; i < 3; i++)
		r.static_words[i] = compile.static_state.words[i];
	for (i = 0; i < VULKAN_NUM_USER_SPEC_CONSTANTS; i++)
		r.spec_constants[i] = compile.potential_static_state.spec_constants[i];
	r.spec_masks        = compile.potential_static_state.spec_constant_mask;
	r.subgroup_size_tag = compile.subgroup_size_tag;
	memcpy(r.blend_constants, compile.potential_static_state.blend_constants, sizeof(r.blend_constants));
	r.pass = compile.compatible_render_pass->get_signature();
	granite_pipeline_records_add_graphics(records, &r);
}

unsigned Device::get_graphics_pipeline_records(const GraphicsPipelineRecord **out) const
{
	return granite_pipeline_records_graphics(records, out);
}

/* A 1x1 attachment of @format: what a listed pass is made from again. */
static ImageHandle render_pass_stand_in(Device &device, uint32_t format, uint32_t samples)
{
	ImageCreateInfo info = ImageCreateInfo::render_target(1, 1, VkFormat(format));
	info.samples        = VkSampleCountFlagBits(samples ? samples : 1);
	info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	return device.create_image(info, nullptr);
}

const RenderPass *Device::recreate_render_pass(const RenderPassSignature &sig, const RenderPassInfo *ops)
{
	ImageHandle images[VULKAN_NUM_ATTACHMENTS];
	RenderPassInfo info;
	unsigned i;

	/* (the list's checks make these hold; a pass is not made from less) */
	if (!sig.num_color || sig.num_color > VULKAN_NUM_ATTACHMENTS)
		return nullptr;
	for (i = 0; i < sig.num_color; i++)
	{
		images[i] = render_pass_stand_in(*this, sig.formats[i], sig.samples[i]);
		if (!images[i])
			return nullptr;
		info.color_attachments[i] = &images[i]->get_view();
	}
	info.num_color_attachments = sig.num_color;
	if (ops)
	{
		info.clear_attachments = ops->clear_attachments;
		info.load_attachments = ops->load_attachments;
		info.store_attachments = ops->store_attachments;
	}
	/* The stand-ins go once this returns; the pass holds none of them. */
	return &request_render_pass(info, !ops);
}

bool Device::resolve_graphics_pipeline_record(const GraphicsPipelineRecord &record,
                                              DeferredPipelineCompile &compile)
{
	unsigned i;
	Program *program = programs.find(record.program_hash);
	const RenderPass *pass;

	if (!program || program->get_shader(ShaderStage::Compute) || !program->get_pipeline_layout())
		return false;
	pass = render_passes.find(record.render_pass_hash);
	if (!pass)
		pass = recreate_render_pass(record.pass);
	if (!pass || pass->get_hash() != record.render_pass_hash)
		return false;

	compile = DeferredPipelineCompile();
	compile.program               = program;
	compile.layout                = program->get_pipeline_layout();
	compile.compatible_render_pass = pass;
	for (i = 0; i < 3; i++)
		compile.static_state.words[i] = record.static_words[i];
	for (i = 0; i < VULKAN_NUM_USER_SPEC_CONSTANTS; i++)
		compile.potential_static_state.spec_constants[i] = record.spec_constants[i];
	compile.potential_static_state.spec_constant_mask = uint8_t(record.spec_masks & 0xff);
	memcpy(compile.potential_static_state.blend_constants, record.blend_constants,
	       sizeof(compile.potential_static_state.blend_constants));
	compile.subgroup_size_tag = record.subgroup_size_tag;
	compile.cache             = legacy_pipeline_cache;
	CommandBuffer::update_hash_graphics_pipeline(compile);
	return compile.hash == record.pipeline_hash;
}

/* The handoff (pipeline_records.c): what it collects goes to its
 * program's staged set. */
static void stage_built_pipeline(void *program, uint64_t hash, granite_pipeline pipeline, void *)
{
	static_cast<Program *>(program)->stage_pipeline(hash, pipeline);
}

bool Device::open_pipeline_handoff(unsigned num_builders, const size_t *jobs)
{
	return granite_pipeline_handoff_open(&handoff, num_builders, jobs, stage_built_pipeline, nullptr) != 0;
}

void Device::hand_over_pipeline(unsigned builder, Program *program, granite_hash hash, const Pipeline &pipeline)
{
	granite_pipeline_handoff_give(&handoff, builder, program, hash, pipeline, device, table);
}

void Device::collect_built_pipelines()
{
	granite_pipeline_handoff_collect(&handoff, stage_built_pipeline, nullptr);
}

void Device::close_pipeline_handoff()
{
	granite_pipeline_handoff_close(&handoff, stage_built_pipeline, nullptr);
}

size_t Device::get_pipeline_cache_size()
{
	return granite_pipeline_cache_size(device, table, legacy_pipeline_cache);
}

bool Device::get_pipeline_cache_data(uint8_t *data, size_t size)
{
	return granite_pipeline_cache_write(device, table, legacy_pipeline_cache, gpu_props.pipelineCacheUUID, data,
	                                    size) != 0;
}

void Device::init_workarounds()
{
	workarounds = {};

#ifndef __APPLE__
	// For whatever ridiculous reason, pipeline cache control causes GPU hangs on Pascal cards in parallel-rdp.
	// Use mesh shaders as the sentinel to check for that: Pascal does not expose them. The extension
	// is only looked for, never enabled.
	if (ext.driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY &&
	    (VK_VERSION_MAJOR(gpu_props.driverVersion) < 535 ||
	     !ext.exposes_mesh_shader))
	{
		LOGW("Disabling pipeline cache control.\n");
		workarounds.broken_pipeline_cache_control = true;
	}
	else if (ext.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY_KHR)
	{
		// Seems broken on this driver too. Compilation stutter galore ...
		LOGW("Disabling pipeline cache control.\n");
		workarounds.broken_pipeline_cache_control = true;
	}
#endif

	if (ext.supports_tooling_info && vkGetPhysicalDeviceToolPropertiesEXT)
	{
		uint32_t count = 0;
		vkGetPhysicalDeviceToolPropertiesEXT(gpu, &count, nullptr);
		std::vector<VkPhysicalDeviceToolPropertiesEXT> tool_props(count);
		for (auto &t : tool_props)
			t = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TOOL_PROPERTIES_EXT };
		vkGetPhysicalDeviceToolPropertiesEXT(gpu, &count, tool_props.data());
		for (auto &t : tool_props)
		{
			LOGI("  Detected attached tool:\n");
			LOGI("    Name: %s\n", t.name);
			LOGI("    Description: %s\n", t.description);
			LOGI("    Version: %s\n", t.version);
			if (!debug_marker_sensitive && (t.purposes & VK_TOOL_PURPOSE_DEBUG_MARKERS_BIT_EXT) != 0)
			{
				LOGI("Detected tool which cares about debug markers.\n");
				debug_marker_sensitive = true;
			}
		}
	}
}

void Device::set_context(const Context &context)
{
	ctx = &context;
	table = &context.get_device_table();

	granite_thread_index_register(0);
	instance = context.get_instance();
	gpu = context.get_gpu();
	device = context.get_device();
	num_thread_indices = context.get_num_thread_indices();

	queue_info = context.get_queue_info();

	mem_props = context.get_mem_props();
	gpu_props = context.get_gpu_props();
	ext = context.get_enabled_device_features();

	init_workarounds();
	init_timeline_semaphores();
	init_frame_contexts(2); // By default, regular double buffer between CPU and GPU.

	managers.memory.init(this);
	granite_sync_pool_init(&managers.sync, device, table->vkCreateFence, table->vkDestroyFence,
	                       table->vkCreateSemaphore, table->vkDestroySemaphore);
	managers.ubo.init(this, 256 * 1024, std::max<VkDeviceSize>(16u, gpu_props.limits.minUniformBufferOffsetAlignment),
	                  VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

	managers.staging.init(this, 64 * 1024,
	                      std::max<VkDeviceSize>(gpu_props.limits.minStorageBufferOffsetAlignment,
	                                             std::max<VkDeviceSize>(16u, gpu_props.limits.optimalBufferCopyOffsetAlignment)),
	                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

	managers.ubo.set_max_retained_blocks(64);
	/* Host uploads a frame run to a few megabytes (a game streaming its
	 * textures every frame); the blocks they take come back for the next
	 * frame rather than being made again past the first two megabytes. */
	managers.staging.set_max_retained_blocks(256);
	managers.views.init(this);

	init_stock_samplers();
}

void Device::init_timeline_semaphores()
{
	if (!ext.vk12_features.timelineSemaphore)
		return;

	VkSemaphoreTypeCreateInfo type_info = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
	VkSemaphoreCreateInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
	info.pNext = &type_info;
	type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	type_info.initialValue = 0;

	for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
		if (table->vkCreateSemaphore(device, &info, nullptr, &queue_data[i].timeline_semaphore) != VK_SUCCESS)
			LOGE("Failed to create timeline semaphore.\n");
}

void Device::init_stock_samplers()
{
	for (unsigned i = 0; i < static_cast<unsigned>(StockSampler::Count); i++)
	{
		auto mode = static_cast<StockSampler>(i);
		bool linear = mode == StockSampler::LinearClamp || mode == StockSampler::LinearWrap;
		bool wrap = mode == StockSampler::NearestWrap || mode == StockSampler::LinearWrap;
		VkSamplerAddressMode address = wrap ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		VkSamplerCreateInfo info = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };

		info.magFilter = info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		info.addressModeU = info.addressModeV = info.addressModeW = address;
		info.maxAnisotropy = 1.0f;
		info.maxLod = VK_LOD_CLAMP_NONE;
		if (stock_samplers[i] == VK_NULL_HANDLE)
			stock_samplers[i] = managers.views.create_sampler(&info);
	}
}

static void request_block(Device &device, BufferBlock &block, VkDeviceSize size,
                          BufferPool &pool, std::vector<BufferBlock> &recycle)
{
	if (block.is_mapped())
		block.unmap(device);

	/* A block larger than the pool's goes back as well: the pool keeps
	 * what fits its budget. */
	if (block.get_offset() == 0)
	{
		if (block.get_size() >= pool.get_block_size())
			pool.recycle_block(block);
	}
	else
	{
		if (block.get_size() >= pool.get_block_size())
			recycle.push_back(block);
	}

	if (size)
		block = pool.request_block(size);
	else
		block = {};
}

void Device::request_uniform_block(BufferBlock &block, VkDeviceSize size)
{
	LOCK();
	request_uniform_block_nolock(block, size);
}

void Device::request_uniform_block_nolock(BufferBlock &block, VkDeviceSize size)
{
	request_block(*this, block, size, managers.ubo, frame().ubo_blocks);
}

void Device::request_staging_block(BufferBlock &block, VkDeviceSize size)
{
	LOCK();
	request_staging_block_nolock(block, size);
}

void Device::request_staging_block_nolock(BufferBlock &block, VkDeviceSize size)
{
	request_block(*this, block, size, managers.staging, frame().staging_blocks);
}

void Device::submit(CommandBufferHandle &cmd, unsigned semaphore_count, Semaphore *semaphores)
{
	LOCK();
	submit_nolock(std::move(cmd), semaphore_count, semaphores);
}

void Device::submit_and_sync_to_queues(CommandBufferHandle &cmd, uint32_t sync_to_queues)
{
	LOCK();

	auto type = cmd->get_command_buffer_type();
	auto physical_type = get_physical_queue_type(type);
	auto &data = queue_data[physical_type];

	// Resolve obvious cycles.
	uint32_t cycle_queues = queue_data[physical_type].has_incoming_queue_dependencies & sync_to_queues;
	for (; cycle_queues; cycle_queues &= cycle_queues - 1)
		flush_frame_nolock(QueueIndices(compat_ctz(cycle_queues)));

	submit_nolock(std::move(cmd), 0, nullptr);

	// Avoid self-sync which causes a loop.
	sync_to_queues &= ~(1u << physical_type);
	data.implicit_sync_to_queues |= sync_to_queues;
	for (uint32_t bits = sync_to_queues; bits; bits &= bits - 1)
		queue_data[compat_ctz(bits)].has_incoming_queue_dependencies |= 1u << physical_type;

	// This is only used internally, and we should never introduce cycles on our own.
	// Verify that there is a flush path for the dependees which does not cause cycles.

	// Disable checks for now, it has bugs.
}

void Device::submit_discard_nolock(CommandBufferHandle &cmd)
{

	cmd->end();

	cmd.reset();
	decrement_frame_counter_nolock();
}

void Device::submit_discard(CommandBufferHandle &cmd)
{
	LOCK();
	submit_discard_nolock(cmd);
}

QueueIndices Device::get_physical_queue_type(CommandBuffer::Type queue_type) const
{
	// Enums match.
	return QueueIndices(queue_type);
}

void Device::submit_nolock(CommandBufferHandle cmd, unsigned semaphore_count, Semaphore *semaphores)
{
	auto type = cmd->get_command_buffer_type();
	auto physical_type = get_physical_queue_type(type);
	auto &submissions = frame().submissions[physical_type];

	cmd->end();
	submissions.push_back(std::move(cmd));

	if (semaphore_count)
		submit_queue(physical_type, nullptr, nullptr, semaphore_count, semaphores);

	decrement_frame_counter_nolock();
}

void Device::submit_empty(CommandBuffer::Type type, Semaphore *semaphore)
{
	VK_ASSERT(!semaphore || !semaphore->timeline || semaphore->value);
	LOCK();
	submit_empty_nolock(get_physical_queue_type(type), semaphore);
}

void Device::submit_empty_nolock(QueueIndices physical_type, Semaphore *semaphore)
{
	submit_queue(physical_type, nullptr, semaphore, 0, nullptr);
}

void Device::submit_empty_signal(CommandBuffer::Type type, VkFence fence)
{
	InternalFence signalled_fence = {};
	VK_ASSERT(!ext.vk12_features.timelineSemaphore);
	signalled_fence.fence = fence;
	LOCK();
	submit_queue(get_physical_queue_type(type), &signalled_fence, nullptr, 0, nullptr);
}

void Device::submit_empty_inner(QueueIndices physical_type, InternalFence *fence,
                                Semaphore *external_semaphore,
                                unsigned semaphore_count, Semaphore *semaphores)
{
	auto &data = queue_data[physical_type];
	VkSemaphore timeline_semaphore = data.timeline_semaphore;
	uint64_t timeline_value = ++data.current_timeline;
	VkQueue queue = queue_info.queues[physical_type];
	frame().timeline_fences[physical_type] = data.current_timeline;

	// Add external wait semaphores.
	granite_batch_reset(&batch);
	if (!granite_queue_waits_flush(&data.waits, &batch, recycle_waited_semaphore, &frame()))
		LOGE("Out of memory for a submission's waits.\n");

	emit_queue_signals(external_semaphore,
	                   timeline_semaphore, timeline_value,
	                   fence, semaphore_count, semaphores);

	VkFence cleared_fence = !fence || ext.vk12_features.timelineSemaphore ? VK_NULL_HANDLE :
	                        fence->fence ? fence->fence : granite_sync_pool_fence(&managers.sync);
	if (fence)
		fence->fence = cleared_fence;

	auto result = submit_batches(queue, cleared_fence);

	emit_implicit_sync_to_queues(physical_type);

	if (result != VK_SUCCESS)
		LOGE("vkQueueSubmit2 failed (code: %d).\n", int(result));

	if (!ext.vk12_features.timelineSemaphore)
		data.need_fence = true;
}

/* (a binary semaphore waited on goes back to the frame's pool) */
void Device::recycle_waited_semaphore(void *frame, VkSemaphore semaphore)
{
	static_cast<PerFrame *>(frame)->recycled_semaphores.push_back(semaphore);
}

void Device::emit_implicit_sync_to_queues(QueueIndices physical_type)
{
	auto &data = queue_data[physical_type];
	auto sync_to_queues = data.implicit_sync_to_queues;
	// Clear this early to avoid infinite recursion.
	data.implicit_sync_to_queues = 0;

	if (ext.vk12_features.timelineSemaphore)
	{
		for (uint32_t bits = sync_to_queues; bits; bits &= bits - 1)
		{
			auto queue_index = QueueIndices(compat_ctz(bits));
			Semaphore sem;
			sem.semaphore = data.timeline_semaphore;
			sem.value = data.current_timeline;
			sem.timeline = true;
			sem.signalled = true;

			// Ensure that all pending command buffers observe the wait since we have deferred adding the signal.
			auto &dependee = queue_data[queue_index];
			add_queue_wait(dependee, sem, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
			dependee.has_incoming_queue_dependencies &= ~(1u << physical_type);
		}
	}
	else
	{
		for (uint32_t bits = sync_to_queues; bits; bits &= bits - 1)
		{
			auto sem = request_legacy_semaphore();
			submit_empty_inner(physical_type, nullptr, &sem, 0, nullptr);

			auto queue_index = QueueIndices(compat_ctz(bits));

			// Ensure that all pending command buffers observe the wait since we have deferred adding the signal.
			add_queue_wait(queue_data[queue_index], sem, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
			queue_data[queue_index].has_incoming_queue_dependencies &= ~(1u << physical_type);
		}
	}
}

void Device::emit_queue_signals(Semaphore *external_semaphore,
                                VkSemaphore sem, uint64_t timeline, InternalFence *fence,
                                unsigned semaphore_count, Semaphore *semaphores)
{
	if (external_semaphore)
	{
		VK_ASSERT(!external_semaphore->signalled);
		VK_ASSERT(external_semaphore->semaphore);
		external_semaphore->signalled = true;
		granite_batch_add_signal(&batch, external_semaphore->semaphore,
		                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		                         external_semaphore->timeline ? external_semaphore->value : 0);

		// Make sure we observe that the external semaphore is signalled before fences are signalled.
		granite_batch_begin(&batch);
	}

	// Add external signal semaphores.
	if (ext.vk12_features.timelineSemaphore)
	{
		// Signal once and distribute the timeline value to all.
		granite_batch_add_signal(&batch, sem, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timeline);

		if (fence)
		{
			fence->timeline = sem;
			fence->value = timeline;
			fence->fence = VK_NULL_HANDLE;
		}

		for (unsigned i = 0; i < semaphore_count; i++)
		{
			VK_ASSERT(!semaphores[i]);
			semaphores[i] = Semaphore();
			semaphores[i].semaphore = sem;
			semaphores[i].value = timeline;
			semaphores[i].timeline = true;
			semaphores[i].signalled = true;
		}
	}
	else
	{
		if (fence)
		{
			fence->timeline = VK_NULL_HANDLE;
			fence->value = 0;
		}

		for (unsigned i = 0; i < semaphore_count; i++)
		{
			VkSemaphore cleared_semaphore = granite_sync_pool_semaphore(&managers.sync);
			granite_batch_add_signal(&batch, cleared_semaphore, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0);
			VK_ASSERT(!semaphores[i]);
			semaphores[i] = Semaphore();
			semaphores[i].semaphore = cleared_semaphore;
			semaphores[i].signalled = true;
			semaphores[i].owned = true;
		}
	}
}

VkResult Device::queue_submit(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
	return table->vkQueueSubmit2(queue, count, submits, fence);
}

VkResult Device::submit_batches(VkQueue queue, VkFence fence)
{
	const VkSubmitInfo2 *submits = nullptr;
	const uint32_t count = granite_batch_bake(&batch, &submits);
	if (queue_lock_callback)
		queue_lock_callback();

	VkResult result = queue_submit(queue, count, submits, fence);

	if (queue_unlock_callback)
		queue_unlock_callback();

	return result;
}

void Device::submit_queue(QueueIndices physical_type, InternalFence *fence,
                          Semaphore *external_semaphore,
                          unsigned semaphore_count, Semaphore *semaphores)
{
	auto &data = queue_data[physical_type];
	/* (the dependencies as they stand now; submitting them clears them) */
	for (uint32_t bits = data.has_incoming_queue_dependencies; bits; bits &= bits - 1)
	{
		VK_ASSERT(physical_type != unsigned(compat_ctz(bits)));
		submit_queue(QueueIndices(compat_ctz(bits)), nullptr);
	}
	VK_ASSERT(data.has_incoming_queue_dependencies == 0);

	auto &submissions = frame().submissions[physical_type];

	if (submissions.empty())
	{
		if (fence || semaphore_count || external_semaphore || data.implicit_sync_to_queues || data.waits.count)
			submit_empty_inner(physical_type, fence, external_semaphore, semaphore_count, semaphores);
		return;
	}

	VkSemaphore timeline_semaphore = data.timeline_semaphore;
	uint64_t timeline_value = ++data.current_timeline;

	VkQueue queue = queue_info.queues[physical_type];
	frame().timeline_fences[physical_type] = data.current_timeline;

	granite_batch_reset(&batch);
	if (!granite_queue_waits_flush(&data.waits, &batch, recycle_waited_semaphore, &frame()))
		LOGE("Out of memory for a submission's waits.\n");

	for (size_t i = 0, submissions_size = submissions.size(); i < submissions_size; i++)
		if (!granite_batch_add_command_buffer(&batch, submissions[i]->get_command_buffer()))
			LOGE("Out of memory for a submission's command buffers.\n");

	VkFence cleared_fence = !fence || ext.vk12_features.timelineSemaphore ? VK_NULL_HANDLE :
	                        fence->fence ? fence->fence : granite_sync_pool_fence(&managers.sync);

	if (fence)
		fence->fence = cleared_fence;

	emit_queue_signals(external_semaphore, timeline_semaphore, timeline_value,
	                   fence, semaphore_count, semaphores);

	auto result = submit_batches(queue, cleared_fence);

	if (result != VK_SUCCESS)
		LOGE("vkQueueSubmit2 failed (code: %d).\n", int(result));

	submissions.clear();

	emit_implicit_sync_to_queues(physical_type);

	if (!ext.vk12_features.timelineSemaphore)
		data.need_fence = true;
}

void Device::flush_frame_nolock(QueueIndices physical_type)
{
	if (queue_info.queues[physical_type] != VK_NULL_HANDLE)
		submit_queue(physical_type, nullptr);
}

void Device::end_frame_nolock()
{
	// Flushing one queue may require flushes on other queues.
	// Make sure everything is resolved before we check for fences.
	// This is mostly unnecessary with timeline semaphores.
	flush_frame_nolock();

	// Make sure we have a fence which covers all submissions in the frame.
	for (auto &i : queue_flush_order)
	{
		if (queue_data[i].need_fence ||
		    !frame().submissions[i].empty())
		{
			InternalFence fence = {};
			submit_queue(i, &fence);
			if (fence.fence != VK_NULL_HANDLE)
				frame().wait_and_recycle_fences.push_back(fence.fence);
			queue_data[i].need_fence = false;

			VK_ASSERT(queue_data[i].waits.count == 0);
		}
	}
}

void Device::flush_frame()
{
	LOCK();
	flush_frame_nolock();
}

void Device::flush_frame_nolock()
{
	for (auto &i : queue_flush_order)
		flush_frame_nolock(i);
}

CommandBufferHandle Device::request_command_buffer(CommandBuffer::Type type)
{
	return request_command_buffer_for_thread(granite_thread_index(), type);
}

CommandBufferHandle Device::request_command_buffer_for_thread(unsigned thread_index, CommandBuffer::Type type)
{
	LOCK();
	return request_command_buffer_nolock(thread_index, type);
}

CommandBufferHandle Device::request_command_buffer_nolock(unsigned thread_index, CommandBuffer::Type type)
{
	auto physical_type = get_physical_queue_type(type);
	auto cmd = granite_command_pool_request(&frame().cmd_pools[physical_type][thread_index]);

	VkCommandBufferBeginInfo info = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	table->vkBeginCommandBuffer(cmd, &info);
	add_frame_counter_nolock();
	CommandBufferHandle handle(handle_pool.command_buffers.allocate(this, cmd, legacy_pipeline_cache, type));
	handle->set_thread_index(thread_index);

	return handle;
}

VkSampler Device::get_stock_sampler(StockSampler sampler) const
{
	return stock_samplers[static_cast<unsigned>(sampler)];
}

Device::~Device()
{
	/* (whoever opened it has joined its builders by now) */
	close_pipeline_handoff();
	managers.views.teardown();

	wait_idle();

	for (auto &sampler : stock_samplers)
		if (sampler != VK_NULL_HANDLE)
			managers.views.destroy_sampler(sampler);

	if (table)
		table->vkDestroyPipelineCache(device, legacy_pipeline_cache, nullptr);
	granite_pipeline_records_free(records);
	records = nullptr;
	granite_batch_free(&batch);
	for (auto &data : queue_data)
		granite_queue_waits_free(&data.waits);


	deinit_timeline_semaphores();
	if (lock.drained_ok)
		retro_eventcount_free(&lock.drained);
	lock.drained_ok = false;
}

void Device::deinit_timeline_semaphores()
{
	for (auto &data : queue_data)
	{
		if (data.timeline_semaphore != VK_NULL_HANDLE)
			table->vkDestroySemaphore(device, data.timeline_semaphore, nullptr);
		data.timeline_semaphore = VK_NULL_HANDLE;
	}

	// Make sure we don't accidentally try to wait for these after we destroy the semaphores.
	for (auto &frame : per_frame)
	{
		for (auto &fence : frame->timeline_fences)
			fence = 0;
		for (auto &timeline : frame->timeline_semaphores)
			timeline = VK_NULL_HANDLE;
	}
}

bool Device::reserve_image_handles(size_t n)
{
	return handle_pool.images.reserve(n) && handle_pool.image_views.reserve(n);
}

void Device::init_frame_contexts(unsigned count)
{
	DRAIN_FRAME_LOCK();
	wait_idle_nolock();

	// Clear out caches which might contain stale data from now on.
	per_frame.clear();

	for (unsigned i = 0; i < count; i++)
	{
		auto frame = std::unique_ptr<PerFrame>(new PerFrame(this, i));
		per_frame.emplace_back(std::move(frame));
	}
}

Device::PerFrame::PerFrame(Device *device_, unsigned frame_index_)
    : device(*device_)
    , frame_index(frame_index_)
    , table(device_->get_device_table())
    , managers(device_->managers)
{
	const unsigned count = device_->num_thread_indices;
	num_cmd_pools = count;
	for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
	{
		timeline_semaphores[i] = device.queue_data[i].timeline_semaphore;
		cmd_pools[i] = static_cast<granite_command_pool *>(calloc(count, sizeof(granite_command_pool)));
		if (!cmd_pools[i])
		{
			LOGE("Failed to allocate the frame's command pools.\n");
			continue;
		}
		for (unsigned j = 0; j < count; j++)
			granite_command_pool_init(&cmd_pools[i][j], device_->get_device(), device_->queue_info.family_indices[i],
			                          table.vkCreateCommandPool, table.vkDestroyCommandPool,
			                          table.vkAllocateCommandBuffers, table.vkFreeCommandBuffers,
			                          table.vkResetCommandPool, table.vkTrimCommandPool);
	}

	/* What a frame hands back when it retires, with room for a busy
	 * frame's worth: draining into these during play never grows them */
	ubo_blocks.reserve(64);
	staging_blocks.reserve(64);
	for (auto &queue_submissions : submissions)
		queue_submissions.reserve(64);
	wait_and_recycle_fences.reserve(64);
	recycled_semaphores.reserve(64);
}

void Device::free_memory(const DeviceAllocation &alloc)
{
	granite_deferred_list_push(&deferred.allocations, &alloc);
}

Device::Deferred::Deferred()
{
	granite_deferred_list_init(&allocations, sizeof(DeviceAllocation), alignof(DeviceAllocation));
	granite_deferred_list_init(&destroyed_framebuffers, sizeof(VkFramebuffer), alignof(VkFramebuffer));
	granite_deferred_list_init(&destroyed_image_views, sizeof(CachedImageView), alignof(CachedImageView));
	granite_deferred_list_init(&destroyed_buffer_views, sizeof(CachedBufferView), alignof(CachedBufferView));
	granite_deferred_list_init(&destroyed_images, sizeof(VkImage), alignof(VkImage));
	granite_deferred_list_init(&destroyed_buffers, sizeof(VkBuffer), alignof(VkBuffer));
	granite_deferred_list_init(&destroyed_descriptor_pools, sizeof(VkDescriptorPool), alignof(VkDescriptorPool));
	granite_deferred_list_init(&recycled_semaphores, sizeof(VkSemaphore), alignof(VkSemaphore));
	granite_deferred_list_init(&destroyed_semaphores, sizeof(VkSemaphore), alignof(VkSemaphore));
}

Device::Deferred::~Deferred()
{
	granite_deferred_list_free(&allocations);
	granite_deferred_list_free(&destroyed_framebuffers);
	granite_deferred_list_free(&destroyed_image_views);
	granite_deferred_list_free(&destroyed_buffer_views);
	granite_deferred_list_free(&destroyed_images);
	granite_deferred_list_free(&destroyed_buffers);
	granite_deferred_list_free(&destroyed_descriptor_pools);
	granite_deferred_list_free(&recycled_semaphores);
	granite_deferred_list_free(&destroyed_semaphores);
}

/* A deferred list taken whole and linked after what the frame has
 * already: its nodes, not copies of their values. */
void Device::take_deferred(granite_deferred_list &list, PerFrame::Retired &retired)
{
	granite_deferred_node *n = granite_deferred_list_take(&list);
	if (!n)
		return;
	*retired.tail = n;
	while (n->next)
		n = n->next;
	retired.tail = &n->next;
}

/* Each value to @func, in the order taken, its node given back. */
template <typename T, typename F>
void Device::retire_deferred(granite_deferred_list &list, PerFrame::Retired &retired, F &&func)
{
	granite_deferred_node *n = retired.head;
	while (n)
	{
		granite_deferred_node *next = n->next;
		func(*static_cast<T *>(granite_deferred_list_value(&list, n)));
		granite_deferred_list_release(&list, n);
		n = next;
	}
	retired.head = nullptr;
	retired.tail = &retired.head;
}

void Device::drain_deferred(PerFrame &f)
{
	take_deferred(deferred.allocations, f.allocations);
	take_deferred(deferred.destroyed_framebuffers, f.destroyed_framebuffers);
	take_deferred(deferred.destroyed_image_views, f.destroyed_image_views);
	take_deferred(deferred.destroyed_buffer_views, f.destroyed_buffer_views);
	take_deferred(deferred.destroyed_images, f.destroyed_images);
	take_deferred(deferred.destroyed_buffers, f.destroyed_buffers);
	take_deferred(deferred.destroyed_descriptor_pools, f.destroyed_descriptor_pools);
	take_deferred(deferred.recycled_semaphores, f.handed_back_semaphores);
	take_deferred(deferred.destroyed_semaphores, f.destroyed_semaphores);
}


/* Handed back without a lock (Device::deferred), from any thread. */
void Device::destroy_image_view(const CachedImageView &view)
{
	granite_deferred_list_push(&deferred.destroyed_image_views, &view);
}

void Device::destroy_buffer_view(const CachedBufferView &view)
{
	granite_deferred_list_push(&deferred.destroyed_buffer_views, &view);
}

void Device::destroy_semaphore(VkSemaphore semaphore)
{
	granite_deferred_list_push(&deferred.destroyed_semaphores, &semaphore);
}

void Device::recycle_semaphore(VkSemaphore semaphore)
{
	granite_deferred_list_push(&deferred.recycled_semaphores, &semaphore);
}

void Device::destroy_image(VkImage image)
{
	granite_deferred_list_push(&deferred.destroyed_images, &image);
}

void Device::destroy_buffer(VkBuffer buffer)
{
	granite_deferred_list_push(&deferred.destroyed_buffers, &buffer);
}

void Device::destroy_descriptor_pool(VkDescriptorPool desc_pool)
{
	granite_deferred_list_push(&deferred.destroyed_descriptor_pools, &desc_pool);
}

void Device::destroy_framebuffer(VkFramebuffer framebuffer)
{
	granite_deferred_list_push(&deferred.destroyed_framebuffers, &framebuffer);
}

void Device::wait_idle()
{
	DRAIN_FRAME_LOCK();
	wait_idle_nolock();
}

void Device::wait_idle_nolock()
{
	if (!per_frame.empty())
	{
		drain_deferred(frame());
		end_frame_nolock();
	}

	if (device != VK_NULL_HANDLE)
	{
		if (queue_lock_callback)
			queue_lock_callback();
		auto result = table->vkDeviceWaitIdle(device);
		if (result != VK_SUCCESS)
			LOGE("vkDeviceWaitIdle failed with code: %d\n", result);
		if (queue_unlock_callback)
			queue_unlock_callback();
	}

	// Free memory for buffer pools.
	managers.ubo.reset();
	managers.staging.reset();
	for (auto &frame : per_frame)
	{
		frame->ubo_blocks.clear();
		frame->staging_blocks.clear();
	}


	// (the descriptor set allocators keep their pools: the frames after
	// take their sets from them, rather than making them again)

	for (auto &frame : per_frame)
	{
		frame->begin();
		frame->trim_command_pools();
	}

	{
		LOCK_MEMORY();
		managers.memory.garbage_collect();
	}
}

/* The device's caches (pipeline layouts, descriptor set allocators,
 * shaders, programs and their pipelines, render passes, immutable
 * samplers and conversions) are insert-only maps that lookups read
 * without a lock (Util::InsertOnlyHashMap): there is nothing to promote
 * and no lock for a reader to hold. */
void Device::promote_read_write_caches_to_read_only()
{
}

void Device::next_frame_context()
{
	DRAIN_FRAME_LOCK();

	drain_deferred(frame());
	// Flush the frame here as we might have pending staging command buffers from init stage.
	end_frame_nolock();


	descriptor_set_allocators.for_each([](DescriptorSetAllocator &allocator) {
		allocator.begin_frame();
	});

	VK_ASSERT(!per_frame.empty());
	frame_context_index++;
	if (frame_context_index >= per_frame.size())
		frame_context_index = 0;

	promote_read_write_caches_to_read_only();

	frame().begin();
}

void Device::add_frame_counter_nolock()
{
	retro_atomic_inc_int(&lock.counter);
}

void Device::decrement_frame_counter_nolock()
{
	VK_ASSERT(retro_atomic_load_acquire_int(&lock.counter) > 0);
	if (retro_atomic_fetch_sub_int(&lock.counter, 1) == 1 && lock.drained_ok)
		retro_eventcount_notify(&lock.drained);
}

/* The frame advances (and wait_idle drains) only with every command
 * buffer requested in it submitted. The owner requests and submits its
 * own, so this is normally zero already; otherwise it sleeps until the
 * count comes down. */
void Device::wait_drained()
{
	for (;;)
	{
		int key;
		if (retro_atomic_load_acquire_int(&lock.counter) == 0 || !lock.drained_ok)
			return;
		key = retro_eventcount_prepare_wait(&lock.drained);
		if (retro_atomic_load_acquire_int(&lock.counter) == 0)
		{
			retro_eventcount_cancel_wait(&lock.drained);
			return;
		}
		retro_eventcount_commit_wait(&lock.drained, key);
	}
}

void Device::PerFrame::trim_command_pools()
{
	for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
		if (cmd_pools[i])
			for (unsigned j = 0; j < num_cmd_pools; j++)
				granite_command_pool_trim(&cmd_pools[i][j]);
}

bool Device::PerFrame::wait(uint64_t timeout)
{
	VkDevice vkdevice = device.get_device();
	bool has_timeline = true;

	for (auto &sem : timeline_semaphores)
	{
		if (sem == VK_NULL_HANDLE)
		{
			has_timeline = false;
			break;
		}
	}

	if (device.get_device_features().vk12_features.timelineSemaphore && has_timeline)
	{
		VkSemaphoreWaitInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
		VkSemaphore sems[QUEUE_INDEX_COUNT];
		uint64_t values[QUEUE_INDEX_COUNT];
		for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
		{
			if (timeline_fences[i])
			{
				sems[info.semaphoreCount] = timeline_semaphores[i];
				values[info.semaphoreCount] = timeline_fences[i];
				info.semaphoreCount++;
			}
		}

		if (info.semaphoreCount)
		{
			info.pSemaphores = sems;
			info.pValues = values;

			if (table.vkWaitSemaphores(vkdevice, &info, timeout) != VK_SUCCESS)
				return false;
		}
	}

	// If we're using timeline semaphores, these paths should never be hit (or only for swapchain maintenance1).
	if (!wait_and_recycle_fences.empty())
	{

		if (table.vkWaitForFences(vkdevice, wait_and_recycle_fences.size(), wait_and_recycle_fences.data(), VK_TRUE, timeout) != VK_SUCCESS)
			return false;
		table.vkResetFences(vkdevice, wait_and_recycle_fences.size(), wait_and_recycle_fences.data());
		for (auto &fence : wait_and_recycle_fences)
			granite_sync_pool_recycle_fence(&managers.sync, fence);
		wait_and_recycle_fences.clear();
	}

	return true;
}

void Device::PerFrame::begin()
{
	VkDevice vkdevice = device.get_device();

	wait(UINT64_MAX);

	for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
		if (cmd_pools[i])
			for (unsigned j = 0; j < num_cmd_pools; j++)
				granite_command_pool_begin(&cmd_pools[i][j]);

	for (auto &block : ubo_blocks)
		managers.ubo.recycle_block(block);
	for (auto &block : staging_blocks)
		managers.staging.recycle_block(block);
	ubo_blocks.clear();
	staging_blocks.clear();

	Deferred &d = device.deferred;
	retire_deferred<VkFramebuffer>(d.destroyed_framebuffers, destroyed_framebuffers,
	                [&](VkFramebuffer framebuffer) { table.vkDestroyFramebuffer(vkdevice, framebuffer, nullptr); });
	retire_deferred<CachedImageView>(d.destroyed_image_views, destroyed_image_views,
	                [&](const CachedImageView &view) { managers.views.free_image_view(view); });
	retire_deferred<CachedBufferView>(d.destroyed_buffer_views, destroyed_buffer_views,
	                [&](const CachedBufferView &view) { managers.views.free_buffer_view(view); });
	retire_deferred<VkImage>(d.destroyed_images, destroyed_images,
	                [&](VkImage image) { table.vkDestroyImage(vkdevice, image, nullptr); });
	retire_deferred<VkBuffer>(d.destroyed_buffers, destroyed_buffers,
	                [&](VkBuffer buffer) { table.vkDestroyBuffer(vkdevice, buffer, nullptr); });
	retire_deferred<VkSemaphore>(d.destroyed_semaphores, destroyed_semaphores,
	                [&](VkSemaphore semaphore) { table.vkDestroySemaphore(vkdevice, semaphore, nullptr); });
	retire_deferred<VkDescriptorPool>(d.destroyed_descriptor_pools, destroyed_descriptor_pools,
	                [&](VkDescriptorPool pool) { table.vkDestroyDescriptorPool(vkdevice, pool, nullptr); });
	for (auto &semaphore : recycled_semaphores)
		granite_sync_pool_recycle_semaphore(&managers.sync, semaphore);
	recycled_semaphores.clear();
	retire_deferred<VkSemaphore>(d.recycled_semaphores, handed_back_semaphores,
	                [&](VkSemaphore semaphore) { granite_sync_pool_recycle_semaphore(&managers.sync, semaphore); });
	retire_deferred<DeviceAllocation>(d.allocations, allocations,
	                [&](DeviceAllocation &alloc) { alloc.free_immediate(managers.memory); });
}

Device::PerFrame::~PerFrame()
{
	in_destructor = true;
	/* Anything handed back since the last drain, from the caches torn
	 * down after the device's own destructor, is deleted here. */
	device.drain_deferred(*this);
	begin();
	for (int i = 0; i < QUEUE_INDEX_COUNT; i++)
	{
		if (!cmd_pools[i])
			continue;
		for (unsigned j = 0; j < num_cmd_pools; j++)
			granite_command_pool_deinit(&cmd_pools[i][j]);
		free(cmd_pools[i]);
	}
}

BufferViewHandle Device::create_buffer_view(const BufferViewCreateInfo &view_info)
{
	CachedBufferView view;
	if (!managers.views.create_buffer_view(view_info, view))
		return BufferViewHandle(nullptr);
	return BufferViewHandle(handle_pool.buffer_views.allocate(this, view, view_info));
}

class ImageResourceHolder
{
public:
	explicit ImageResourceHolder(Device *device_)
		: device(device_)
		, table(device_->get_device_table())
	{
	}

	~ImageResourceHolder()
	{
		if (owned)
			cleanup();
	}

	Device *device;
	const VulkanDeviceTable &table;

	VkImage image = VK_NULL_HANDLE;
	CachedImageView image_view = {};
	VkImageViewType default_view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
	CachedImageView mip_views[ImageView::MaxMipViews] = {};
	unsigned mip_view_count = 0;
	DeviceAllocation allocation;
	bool owned = true;

	VkImageViewType get_default_view_type() const
	{
		return default_view_type;
	}

	/* (image_create.c; the format asked about only for a storage image) */
	VkImageUsageFlags view_usage_for(VkFormat format, VkImageUsageFlags usage) const
	{
		int storage = 1;
		if (usage & VK_IMAGE_USAGE_STORAGE_BIT)
		{
			VkFormatProperties3 props3 = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
			device->get_format_properties(format, &props3);
			storage = (props3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT) != 0;
		}
		return granite_image_view_usage(usage, storage);
	}

	bool create_default_views(const ImageCreateInfo &create_info, bool create_mip_level_views)
	{
		VkImageViewCreateInfo view_info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };

		/* images are 2D */
		VK_ASSERT(create_info.type == VK_IMAGE_TYPE_2D && create_info.depth == 1);
		view_info.image = image;
		view_info.format = create_info.format;
		view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view_info.viewType = granite_image_view_type(create_info.layers,
		                                             (create_info.misc & IMAGE_MISC_FORCE_ARRAY_BIT) != 0);
		view_info.subresourceRange.levelCount = create_info.levels;
		view_info.subresourceRange.layerCount = create_info.layers;
		default_view_type = view_info.viewType;

		const VkImageUsageFlags view_usage = view_usage_for(create_info.format, create_info.usage);

		if (!create_default_view(view_info, view_usage))
			return false;

		if (create_mip_level_views && !create_mip_views(view_info, view_usage))
			return false;

		return true;
	}

	bool create_mip_views(const VkImageViewCreateInfo &info, VkImageUsageFlags view_usage)
	{
		VK_ASSERT(info.subresourceRange.levelCount != VK_REMAINING_MIP_LEVELS);
		if (info.subresourceRange.levelCount <= 1)
			return true;
		if (info.subresourceRange.levelCount > ImageView::MaxMipViews)
			return false;

		view_usage &= VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
		auto view_info = info;

		for (unsigned level = 0; level < info.subresourceRange.levelCount; level++)
		{
			view_info.subresourceRange.baseMipLevel = level;
			view_info.subresourceRange.levelCount = 1;

			CachedImageView mip_view = {};
			if (!device->managers.views.create_image_view(view_info, view_usage, mip_view))
				return false;
			mip_views[mip_view_count++] = mip_view;
		}

		return true;
	}

	bool create_default_view(const VkImageViewCreateInfo &info, VkImageUsageFlags usage)
	{
		// Create the normal image view. This one contains every subresource.
		return device->managers.views.create_image_view(info, usage, image_view);
	}

	void cleanup()
	{
		auto &m = device->managers.views;
		m.free_image_view(image_view);
		for (unsigned i = 0; i < mip_view_count; i++)
			m.free_image_view(mip_views[i]);

		VkDevice vkdevice = device->get_device();

		if (image)
			table.vkDestroyImage(vkdevice, image, nullptr);
	}
};

uint8_t *Device::begin_image_upload(const ImageCreateInfo &info, InitialImageBuffer &upload)
{
	const VkDeviceSize size = granite_image_upload_layout(info.format, info.type, info.width, info.height,
	                                                      info.layers, info.levels, upload.blits);
	upload.buffer.reset();
	upload.mapped = nullptr;
	upload.blit_count = 0;
	if (!size)
	{
		LOGE("Initial data is only taken for 2D images of one layer and known levels.\n");
		return nullptr;
	}

	BufferCreateInfo buffer_info = {};
	buffer_info.domain = BufferDomain::Host;
	buffer_info.size = size;
	buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	upload.buffer = create_buffer(buffer_info, nullptr);
	if (!upload.buffer)
		return nullptr;
	set_name(*upload.buffer, "image-upload-staging-buffer");

	upload.mapped = static_cast<uint8_t *>(map_host_buffer(*upload.buffer, MEMORY_ACCESS_WRITE_BIT));
	if (!upload.mapped)
	{
		upload.buffer.reset();
		return nullptr;
	}
	upload.blit_count = info.levels;
	return upload.mapped;
}

void Device::get_memory_budget(HeapBudget *budget)
{
	LOCK_MEMORY();
	managers.memory.get_memory_budget(budget);
}


bool Device::allocate_image_memory(DeviceAllocation *allocation, VkImage image, VkImageUsageFlags usage)
{
	VkMemoryRequirements reqs;
	table->vkGetImageMemoryRequirements(device, image, &reqs);

	const uint32_t memory_type = granite_image_memory_type(&mem_props, reqs.memoryTypeBits);
	if (memory_type == UINT32_MAX)
	{
		LOGE("Failed to find memory type.\n");
		return false;
	}

	const AllocationMode mode = AllocationMode(granite_image_allocation_mode(usage));

	{
		LOCK_MEMORY();
		if (!managers.memory.allocate_image_memory(reqs.size, reqs.alignment, mode, memory_type, image, allocation))
		{
			LOGE("Failed to allocate image memory (type %u, size: %u).\n",
			     unsigned(memory_type), unsigned(reqs.size));
			return false;
		}
	}

	if (table->vkBindImageMemory(device, image, allocation->get_memory(),
	                             allocation->get_offset()) != VK_SUCCESS)
	{
		LOGE("Failed to bind image memory.\n");
		return false;
	}

	return true;
}

ImageHandle Device::create_image(const ImageCreateInfo &create_info, InitialImageBuffer *staging_buffer)
{
	if (staging_buffer)
	{
		if (!staging_buffer->buffer || !staging_buffer->mapped)
			return ImageHandle(nullptr);
		/* the caller's writes made visible */
		unmap_host_buffer(*staging_buffer->buffer, MEMORY_ACCESS_WRITE_BIT);
		staging_buffer->mapped = nullptr;
	}

	ImageResourceHolder holder(this);

	VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	info.format = create_info.format;
	info.extent.width = create_info.width;
	info.extent.height = create_info.height;
	info.extent.depth = create_info.depth;
	info.imageType = create_info.type;
	info.mipLevels = create_info.levels;
	info.arrayLayers = create_info.layers;
	info.samples = create_info.samples;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	info.usage = create_info.usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.flags = create_info.flags;

	if (info.mipLevels == 0)
		info.mipLevels = granite_image_num_levels(info.extent.width, info.extent.height, info.extent.depth);

	/* An upload goes through the transfer queue, so the image is shared
	 * by every queue that may use it. */
	uint32_t sharing_indices[QUEUE_INDEX_COUNT];
	if (staging_buffer)
	{
		const uint32_t families[] = { queue_info.family_indices[QUEUE_INDEX_GRAPHICS],
		                              queue_info.family_indices[QUEUE_INDEX_TRANSFER] };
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

	if ((create_info.flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) == 0 &&
	    !image_format_is_supported(create_info.format, granite_image_usage_features(info.usage), info.tiling))
	{
		LOGE("Format %u is not supported for usage flags!\n", unsigned(create_info.format));
		return ImageHandle(nullptr);
	}

	if (table->vkCreateImage(device, &info, nullptr, &holder.image) != VK_SUCCESS)
	{
		LOGE("Failed to create image in vkCreateImage.\n");
		return ImageHandle(nullptr);
	}

	if (!allocate_image_memory(&holder.allocation, holder.image, info.usage))
	{
		LOGE("Failed to allocate memory for image.\n");
		return ImageHandle(nullptr);
	}

	auto tmpinfo = create_info;
	tmpinfo.usage = info.usage;
	tmpinfo.flags = info.flags;
	tmpinfo.levels = info.mipLevels;

	bool has_view = (info.usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
	                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) != 0;
	bool create_mip_views = info.mipLevels > 1 && (create_info.misc & IMAGE_MISC_CREATE_PER_MIP_LEVEL_VIEWS_BIT) != 0;

	VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
	if (has_view)
	{
		if (!holder.create_default_views(tmpinfo, create_mip_views))
		{
			LOCK_MEMORY();
			holder.allocation.free_immediate(managers.memory);
			return ImageHandle(nullptr);
		}

		view_type = holder.get_default_view_type();
	}

	ImageHandle handle(handle_pool.images.allocate(this, holder.image, holder.image_view, holder.allocation, tmpinfo, view_type));
	if (handle)
	{
		holder.owned = false;
		if (has_view)
		{
			handle->get_view().set_mip_views(holder.mip_views, holder.mip_view_count);
		}
	}

	CommandBufferHandle transition_cmd;

	// Copy initial data to texture.
	if (staging_buffer)
	{
		auto *buffer = staging_buffer->buffer.get();

		VK_ASSERT(create_info.initial_layout != VK_IMAGE_LAYOUT_UNDEFINED);

		auto transfer_cmd = request_command_buffer(CommandBuffer::Type::AsyncTransfer);
		transfer_cmd->image_barrier(*handle, VK_IMAGE_LAYOUT_UNDEFINED,
		                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		                            VK_PIPELINE_STAGE_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
		                            VK_ACCESS_TRANSFER_WRITE_BIT);

		transfer_cmd->begin_region("copy-image-to-gpu");
		transfer_cmd->copy_buffer_to_image(*handle, *buffer,
		                                   staging_buffer->blit_count, staging_buffer->blits);
		transfer_cmd->end_region();

		transfer_cmd->image_barrier(
				*handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				tmpinfo.initial_layout,
				VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_NONE, VK_ACCESS_NONE);

		transition_cmd = std::move(transfer_cmd);
	}
	else if (create_info.initial_layout != VK_IMAGE_LAYOUT_UNDEFINED)
	{
		auto cmd = request_command_buffer(CommandBuffer::Type::Generic);
		cmd->image_barrier(*handle, info.initialLayout, create_info.initial_layout,
		                   VK_PIPELINE_STAGE_NONE, 0,
		                   VK_PIPELINE_STAGE_NONE, 0);
		transition_cmd = std::move(cmd);
	}

	/* Graphics sees the image as it was left. */
	if (transition_cmd)
		submit_and_sync_to_queues(transition_cmd, 1u << QUEUE_INDEX_GRAPHICS);

	return handle;
}

BindlessDescriptorPoolHandle Device::create_bindless_descriptor_pool(BindlessResourceType type,
                                                                     unsigned num_sets, unsigned num_descriptors)
{
	if (!ext.vk12_features.descriptorIndexing)
		return BindlessDescriptorPoolHandle{nullptr};

	DescriptorSetLayout layout = {};
	const uint32_t stages_for_sets[VULKAN_NUM_BINDINGS] = { VK_SHADER_STAGE_ALL };
	layout.meta[0] = GRANITE_UNSIZED_ARRAY;
	for (unsigned i = 1; i < VULKAN_NUM_BINDINGS; i++)
		layout.meta[i] = 1;

	switch (type)
	{
	case BindlessResourceType::Image:
		layout.separate_image_mask = 1;
		break;

	default:
		return BindlessDescriptorPoolHandle{nullptr};
	}

	auto *allocator = request_descriptor_set_allocator(layout, stages_for_sets);

	VkDescriptorPool pool = VK_NULL_HANDLE;

	if (allocator)
		pool = allocator->allocate_bindless_pool(num_sets, num_descriptors);

	if (!pool)
	{
		LOGE("Failed to allocate bindless pool.\n");
		return BindlessDescriptorPoolHandle{nullptr};
	}

	auto *handle = handle_pool.bindless_descriptor_pool.allocate(this, allocator, pool,
	                                                             num_sets, num_descriptors);
	return BindlessDescriptorPoolHandle{handle};
}

BufferHandle Device::create_buffer(const BufferCreateInfo &create_info, const void *initial)
{
	DeviceAllocation allocation;
	VkBuffer buffer;

	bool zero_initialize = (create_info.misc & BUFFER_MISC_ZERO_INITIALIZE_BIT) != 0;
	if (initial && zero_initialize)
	{
		LOGE("Cannot initialize buffer with data and clear.\n");
		return BufferHandle{};
	}

	/* shared by every queue family there is (image_create.c) */
	VkBufferCreateInfo info;
	uint32_t sharing_indices[QUEUE_INDEX_COUNT];
	granite_buffer_create_info(&info, create_info.size, create_info.usage,
	                           get_device_features().vk12_features.bufferDeviceAddress,
	                           queue_info.family_indices, QUEUE_INDEX_COUNT, sharing_indices);

	if (table->vkCreateBuffer(device, &info, nullptr, &buffer) != VK_SUCCESS)
		return BufferHandle(nullptr);

	VkMemoryRequirements2 reqs = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
	VkBufferMemoryRequirementsInfo2 req_info = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2 };
	req_info.buffer = buffer;
	table->vkGetBufferMemoryRequirements2(device, &req_info, &reqs);

	reqs.memoryRequirements.alignment = granite_buffer_alignment(reqs.memoryRequirements.alignment,
	                                                            gpu_props.limits.nonCoherentAtomSize);

	const int domain = int(create_info.domain);
	uint32_t memory_type = granite_find_memory_type_for_domain(&mem_props, gpu_props.deviceType, domain,
	                                                           reqs.memoryRequirements.memoryTypeBits);
	if (memory_type == UINT32_MAX)
	{
		LOGE("Failed to find memory type.\n");
		table->vkDestroyBuffer(device, buffer, nullptr);
		return BufferHandle(nullptr);
	}

	const AllocationMode mode = AllocationMode(granite_buffer_allocation_mode(domain, create_info.usage));

	{
		LOCK_MEMORY();
		if (!managers.memory.allocate_generic_memory(reqs.memoryRequirements.size, reqs.memoryRequirements.alignment,
		                                            mode, memory_type, &allocation))
		{

			/* the linked domains are scarce: on to host or device memory */
			const int fallback_domain = granite_buffer_fallback_domain(domain);
			if (fallback_domain != domain)
				LOGW("Exhausted %s memory, falling back to %s.\n",
				     domain == GRANITE_BUFFER_DOMAIN_LINKED_DEVICE_HOST ? "LinkedDeviceHost" : "LinkedDeviceHostPreferDevice",
				     fallback_domain == GRANITE_BUFFER_DOMAIN_HOST ? "host" : "device");

			memory_type = granite_find_memory_type_for_domain(&mem_props, gpu_props.deviceType, fallback_domain,
			                                                  reqs.memoryRequirements.memoryTypeBits);

			if (memory_type == UINT32_MAX || fallback_domain == domain ||
			    !managers.memory.allocate_generic_memory(reqs.memoryRequirements.size, reqs.memoryRequirements.alignment,
			                                            mode, memory_type, &allocation))
			{
				LOGE("Failed to allocate fallback memory.\n");
				table->vkDestroyBuffer(device, buffer, nullptr);
				return BufferHandle(nullptr);
			}
		}
	}

	if (table->vkBindBufferMemory(device, buffer, allocation.get_memory(), allocation.get_offset()) != VK_SUCCESS)
	{
		{
			LOCK_MEMORY();
			allocation.free_immediate(managers.memory);
		}

		table->vkDestroyBuffer(device, buffer, nullptr);
		return BufferHandle(nullptr);
	}

	auto tmpinfo = create_info;
	tmpinfo.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

	VkDeviceAddress bda = 0;
	if (get_device_features().vk12_features.bufferDeviceAddress)
	{
		VkBufferDeviceAddressInfo bda_info = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
		bda_info.buffer = buffer;
		bda = table->vkGetBufferDeviceAddress(device, &bda_info);
	}

	BufferHandle handle(handle_pool.buffers.allocate(this, buffer, allocation, tmpinfo, bda));

	if (initial)
	{
		/* (through the upload path: written in place where the CPU can
		 * see the memory, else into a staging buffer) */
		BufferUpload upload;
		upload.buffer = std::move(handle);
		if (!begin_buffer_upload_into(create_info, upload, memory_type))
			return BufferHandle(nullptr);
		memcpy(upload.mapped, initial, create_info.size);
		return finish_buffer_upload(upload);
	}

	if (zero_initialize)
	{
		void *ptr = nullptr;
		if (granite_memory_type_host_visible(&mem_props, memory_type))
			ptr = managers.memory.map_memory(allocation, MEMORY_ACCESS_WRITE_BIT, 0, allocation.get_size());
		if (ptr)
		{
			memset(ptr, 0, create_info.size);
			managers.memory.unmap_memory(allocation, MEMORY_ACCESS_WRITE_BIT, 0, allocation.get_size());
		}
		else
		{
			auto cmd = request_command_buffer(CommandBuffer::Type::AsyncTransfer);
			cmd->begin_region("fill-buffer-staging");
			cmd->fill_buffer(*handle, 0);
			cmd->end_region();
			submit_and_sync_to_queues(cmd, 1u << QUEUE_INDEX_GRAPHICS);
		}
	}
	return handle;
}

/* Where an upload's bytes go: the buffer's own memory, mapped, when the
 * CPU can see it, else a host staging buffer. */
bool Device::begin_buffer_upload_into(const BufferCreateInfo &create_info, BufferUpload &upload, uint32_t memory_type)
{
	upload.staging.reset();
	upload.mapped = nullptr;
	if (!upload.buffer)
		return false;
	if (granite_memory_type_host_visible(&mem_props, memory_type))
	{
		upload.mapped = static_cast<uint8_t *>(map_host_buffer(*upload.buffer, MEMORY_ACCESS_WRITE_BIT));
		if (upload.mapped)
			return true;
	}

	BufferCreateInfo staging_info = create_info;
	staging_info.domain = BufferDomain::Host;
	staging_info.misc = 0;
	upload.staging = create_buffer(staging_info, nullptr);
	if (!upload.staging)
	{
		upload.buffer.reset();
		return false;
	}
	set_name(*upload.staging, "buffer-upload-staging-buffer");
	upload.mapped = static_cast<uint8_t *>(map_host_buffer(*upload.staging, MEMORY_ACCESS_WRITE_BIT));
	if (!upload.mapped)
	{
		upload.staging.reset();
		upload.buffer.reset();
		return false;
	}
	return true;
}

uint8_t *Device::begin_buffer_upload(const BufferCreateInfo &info, BufferUpload &upload)
{
	BufferCreateInfo buffer_info = info;
	buffer_info.misc &= ~BUFFER_MISC_ZERO_INITIALIZE_BIT;
	upload.buffer = create_buffer(buffer_info, nullptr);
	if (!upload.buffer)
		return nullptr;
	if (!begin_buffer_upload_into(info, upload, upload.buffer->get_allocation().get_memory_type()))
		return nullptr;
	return upload.mapped;
}

BufferHandle Device::finish_buffer_upload(BufferUpload &upload)
{
	if (!upload.buffer || !upload.mapped)
	{
		upload.buffer.reset();
		upload.staging.reset();
		return BufferHandle(nullptr);
	}
	upload.mapped = nullptr;

	if (!upload.staging)
	{
		unmap_host_buffer(*upload.buffer, MEMORY_ACCESS_WRITE_BIT);
		return std::move(upload.buffer);
	}

	unmap_host_buffer(*upload.staging, MEMORY_ACCESS_WRITE_BIT);
	auto cmd = request_command_buffer(CommandBuffer::Type::AsyncTransfer);
	cmd->begin_region("copy-buffer-staging");
	cmd->copy_buffer(*upload.buffer, *upload.staging);
	cmd->end_region();
	submit_and_sync_to_queues(cmd, 1u << QUEUE_INDEX_GRAPHICS);
	upload.staging.reset();
	return std::move(upload.buffer);
}

/* (image_format.c) */
void Device::get_format_properties(VkFormat format, VkFormatProperties3 *properties3) const
{
	VK_ASSERT(properties3->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
	granite_format_properties(vkGetPhysicalDeviceFormatProperties2, gpu, ext.supports_format_feature_flags2,
	                          ext.enabled_features.shaderStorageImageReadWithoutFormat,
	                          ext.enabled_features.shaderStorageImageWriteWithoutFormat, format, properties3);
}

bool Device::image_format_is_supported(VkFormat format, VkFormatFeatureFlags2 required, VkImageTiling tiling) const
{
	VkFormatProperties3 props3 = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
	get_format_properties(format, &props3);
	auto flags = tiling == VK_IMAGE_TILING_OPTIMAL ? props3.optimalTilingFeatures : props3.linearTilingFeatures;
	return (flags & required) == required;
}

uint64_t Device::allocate_cookie()
{
	// Reserve lower bits for "special purposes".
	return uint64_t(retro_atomic_fetch_add_64(&cookie, 32)) + 32;
}

Cookie::Cookie(Device *device)
    : cookie(device->allocate_cookie())
{
}

const RenderPass &Device::request_render_pass(const RenderPassInfo &info, bool compatible)
{
	/* (the formats as values at their own width: VkFormat is never
	 * negative, so each hashes as its u32) */
	granite_hash hash = GRANITE_HASH_INIT;

	for (unsigned i = 0; i < info.num_color_attachments; i++)
	{
		VK_ASSERT(info.color_attachments[i]);
		hash = granite_hash_u32(hash, uint32_t(info.color_attachments[i]->get_format()));
	}

	hash = granite_hash_u32(hash, info.num_color_attachments);

	// Compatible render passes do not care about load/store, or image layouts.
	if (!compatible)
	{
		hash = granite_hash_u32(hash, info.clear_attachments);
		hash = granite_hash_u32(hash, info.load_attachments);
		hash = granite_hash_u32(hash, info.store_attachments);
	}

	auto *ret = render_passes.find(hash);
	if (!ret)
		ret = render_passes.emplace_yield(hash, hash, this, info);
	return *ret;
}


void Device::set_queue_lock(std::function<void()> lock_callback, std::function<void()> unlock_callback)
{
	queue_lock_callback = std::move(lock_callback);
	queue_unlock_callback = std::move(unlock_callback);
}

void Device::set_name(uint64_t object, VkObjectType type, const char *name)
{
	/* Names, like labels, only for a tool that reads them. */
	if (debug_marker_sensitive)
	{
		VkDebugUtilsObjectNameInfoEXT info = { VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT };
		info.objectType = type;
		info.objectHandle = object;
		info.pObjectName = name;
		// Be defensive against broken loaders (Android have been weird here in the past).
		if (vkSetDebugUtilsObjectNameEXT)
			vkSetDebugUtilsObjectNameEXT(device, &info);
	}
}

void Device::set_name(const Buffer &buffer, const char *name)
{
	set_name((uint64_t)buffer.get_buffer(), VK_OBJECT_TYPE_BUFFER, name);
}

void Device::set_name(const Image &image, const char *name)
{
	set_name((uint64_t)image.get_image(), VK_OBJECT_TYPE_IMAGE, name);
}

const VulkanDeviceTable &Device::get_device_table() const
{
	return *table;
}

void Device::get_subgroup_caps(granite_subgroup_caps *caps) const
{
	caps->size_control = ext.vk13_features.subgroupSizeControl;
	caps->full_subgroups = ext.vk13_features.computeFullSubgroups;
	caps->subgroup_size = ext.vk11_props.subgroupSize;
	caps->min_size = ext.vk13_props.minSubgroupSize;
	caps->max_size = ext.vk13_props.maxSubgroupSize;
	caps->required_stages = ext.vk13_props.requiredSubgroupSizeStages;
}

bool Device::supports_subgroup_size_log2(bool subgroup_full_group, uint8_t subgroup_minimum_size_log2,
                                         uint8_t subgroup_maximum_size_log2, VkShaderStageFlagBits stage) const
{
	granite_subgroup_caps caps;
	get_subgroup_caps(&caps);
	return granite_subgroup_size_supported(&caps, subgroup_full_group, subgroup_minimum_size_log2,
	                                       subgroup_maximum_size_log2, stage) != 0;
}

/* --- what the device allocator (memory_allocator.c) takes from the device */

void DeviceAllocator::init(Device *device)
{
	const auto &features = device->get_device_features();
	granite_device_allocator_init(&allocator, device->get_device(), device->get_physical_device(),
	                              &device->get_device_table(), &device->get_memory_properties(),
	                              device->get_gpu_properties().limits.nonCoherentAtomSize,
	                              features.memory_priority_features.memoryPriority,
	                              features.vk12_features.bufferDeviceAddress,
	                              features.supports_memory_budget);
}

/* --- views and samplers ------------------------------------------------ */

bool ViewFactory::init(Vulkan::Device *device_)
{
	device = device_;
	return true;
}

VkSampler ViewFactory::create_sampler(const VkSamplerCreateInfo *info)
{
	VkSampler samp = VK_NULL_HANDLE;
	if (device->get_device_table().vkCreateSampler(device->get_device(), info, nullptr, &samp) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return samp;
}

void ViewFactory::destroy_sampler(VkSampler sampler)
{
	device->get_device_table().vkDestroySampler(device->get_device(), sampler, nullptr);
}

bool ViewFactory::create_image_view(const VkImageViewCreateInfo &info, VkImageUsageFlags usage,
                                    CachedImageView &view)
{
	VkImageViewUsageCreateInfo view_usage_create_info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
	auto tmpinfo = info;
	view = {};
	view_usage_create_info.usage = usage;
	view_usage_create_info.pNext = tmpinfo.pNext;
	tmpinfo.pNext = &view_usage_create_info;
	return device->get_device_table().vkCreateImageView(device->get_device(), &tmpinfo, nullptr, &view.view) == VK_SUCCESS;
}

void ViewFactory::free_image_view(const CachedImageView &view)
{
	if (view.view)
		device->get_device_table().vkDestroyImageView(device->get_device(), view.view, nullptr);
}

bool ViewFactory::create_buffer_view(const BufferViewCreateInfo &info, CachedBufferView &view)
{
	VkBufferViewCreateInfo vk_info = { VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
	view = {};
	vk_info.buffer = info.buffer->get_buffer();
	vk_info.format = info.format;
	vk_info.offset = info.offset;
	vk_info.range = info.range;
	return device->get_device_table().vkCreateBufferView(device->get_device(), &vk_info, nullptr, &view.view) == VK_SUCCESS;
}

void ViewFactory::free_buffer_view(const CachedBufferView &view)
{
	if (view.view)
		device->get_device_table().vkDestroyBufferView(device->get_device(), view.view, nullptr);
}

/* --- render passes (render_pass.c makes them) ---------------------------- */

RenderPass::RenderPass(granite_hash hash, Device *device_, const RenderPassInfo &info)
	: IntrusiveHashMapEnabled<RenderPass>(hash)
	, device(device_)
{
	VK_ASSERT(info.num_color_attachments);
	VK_ASSERT(!(info.clear_attachments & info.load_attachments));

	memset(&signature, 0, sizeof(signature));
	signature.num_color = info.num_color_attachments;
	for (unsigned i = 0; i < info.num_color_attachments; i++)
	{
		VK_ASSERT(info.color_attachments[i]);
		signature.formats[i] = info.color_attachments[i]->get_format();
		signature.samples[i] = info.color_attachments[i]->get_image().get_create_info().samples;
	}
	samples = signature.samples[0];

	render_pass = granite_render_pass_create(device->get_device(), &device->get_device_table(), signature.num_color,
	                                         signature.formats, signature.samples, info.clear_attachments,
	                                         info.load_attachments, info.store_attachments);
	if (render_pass == VK_NULL_HANDLE)
		LOGE("Failed to create render pass.");
}

RenderPass::~RenderPass()
{
	granite_render_pass_destroy(device->get_device(), &device->get_device_table(), render_pass);
}

/* --- the upload blocks (buffer_pool.c decides) -------------------------- */

void BufferPool::init(Device *device_, VkDeviceSize block_size_, VkDeviceSize alignment_, VkBufferUsageFlags usage_)
{
	device = device_;
	granite_buffer_pool_init(&pool, block_size_, alignment_, usage_);
}

void BufferPool::set_max_retained_blocks(size_t max_blocks)
{
	/* (all it keeps, made now: recycling never grows the list) */
	if (!granite_buffer_pool_set_max_retained_blocks(&pool, max_blocks))
		LOGE("No room for %u retained buffer blocks.\n", unsigned(max_blocks));
}

/* (a kept block's reference adopted, and dropped) */
static void buffer_pool_release(void *, void *buffer)
{
	BufferHandle(static_cast<Buffer *>(buffer));
}

void BufferPool::reset()
{
	granite_buffer_pool_clear(&pool, buffer_pool_release, nullptr);
}

BufferPool::~BufferPool()
{
	VK_ASSERT(pool.count == 0);
	reset();
	granite_buffer_pool_deinit(&pool);
}

BufferBlock BufferPool::make_block(BufferHandle buffer, VkDeviceSize size)
{
	BufferBlock block;
	block.buffer = std::move(buffer);
	// Try to map it, will fail unless the memory is host visible.
	block.mapped = static_cast<uint8_t *>(device->map_host_buffer(*block.buffer, MEMORY_ACCESS_WRITE_BIT));
	block.offset = 0;
	block.alignment = pool.alignment;
	block.size = size;
	return block;
}

BufferBlock BufferPool::request_block(VkDeviceSize minimum_size)
{
	VkDeviceSize size;
	void *kept = granite_buffer_pool_take(&pool, minimum_size, &size);
	if (kept)
		return make_block(BufferHandle(static_cast<Buffer *>(kept)), size);

	BufferCreateInfo info;
	info.domain = (pool.usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0 ? BufferDomain::Host : BufferDomain::LinkedDeviceHost;
	info.size = size;
	info.usage = pool.usage;
	BufferHandle buffer = device->create_buffer(info, nullptr);
	device->set_name(*buffer, "chain-allocated-block");
	return make_block(std::move(buffer), size);
}

void BufferPool::recycle_block(BufferBlock &block)
{
	VK_ASSERT(block.size >= pool.block_size);
	/* (kept: the pool takes the block's reference) */
	if (granite_buffer_pool_keep(&pool, block.buffer.get(), block.size))
		block.buffer.release();
	block = {};
}

BufferBlockAllocation BufferBlock::allocate(VkDeviceSize allocate_size)
{
	VkDeviceSize at;
	if (!granite_buffer_block_carve(&offset, alignment, size, allocate_size, &at))
		return { nullptr, {}, 0, 0 };
	return { mapped + at, buffer, at, allocate_size };
}

void BufferBlock::unmap(Device &device_)
{
	device_.unmap_host_buffer(*buffer, MEMORY_ACCESS_WRITE_BIT);
	mapped = nullptr;
}

/* --- descriptor sets (descriptor_set.c) -------------------------------- */

DescriptorSetAllocator::DescriptorSetAllocator(granite_hash hash, Device *device_, const DescriptorSetLayout &layout,
                                               const uint32_t *stages_for_binds)
	: IntrusiveHashMapEnabled<DescriptorSetAllocator>(hash)
	, device(device_)
{
	const granite_set_bindings bindings = granite_bindings_from(layout);

	const auto &features = device->get_device_features();
	if (!granite_descriptor_allocator_init(
	        &allocator, device->get_device(), &device->get_device_table(), &bindings, stages_for_binds,
	        device->num_thread_indices, uint32_t(device->per_frame.size()), features.vk12_features.descriptorIndexing,
	        features.vk14_features.pushDescriptor,
	        features.descriptor_pool_overallocation_features.descriptorPoolOverallocation == VK_TRUE))
		LOGE("No room for the descriptor set states.\n");
}

DescriptorSetAllocator::~DescriptorSetAllocator()
{
	granite_descriptor_allocator_deinit(&allocator);
}

void DescriptorSetAllocator::begin_frame()
{
	if (!granite_descriptor_allocator_begin_frame(&allocator, device->num_thread_indices,
	                                              uint32_t(device->per_frame.size()), device->frame_context_index))
		LOGE("No room for the descriptor set states.\n");
}

BindlessDescriptorPool::BindlessDescriptorPool(Device *device_, DescriptorSetAllocator *allocator_,
                                               VkDescriptorPool desc_pool, uint32_t num_sets, uint32_t num_desc)
	: device(device_)
{
	(void)num_sets;
	if (!granite_bindless_pool_init(&pool, &allocator_->allocator, desc_pool, num_desc))
		LOGE("No room for a bindless pool's writes.\n");
}

BindlessDescriptorPool::~BindlessDescriptorPool()
{
	if (pool.pool)
		device->destroy_descriptor_pool(pool.pool);
	granite_bindless_pool_deinit(&pool);
}

void BindlessDescriptorPool::push_texture(const ImageView &view)
{
	VK_ASSERT(pool.write_count < pool.total);
	granite_bindless_pool_push_texture(&pool, view.get_view().view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL);
}

void BindlessDescriptorPoolDeleter::operator()(BindlessDescriptorPool *pool)
{
	pool->device->handle_pool.bindless_descriptor_pool.free(pool);
}

/* The cached objects' constructors, which need the device (what was
 * shader.cpp; the rest of it is C, in pipeline_layout.c,
 * descriptor_binder.c and program_pipelines.c, or inline in shader.hpp). */
PipelineLayout::PipelineLayout(granite_hash hash, Device *device_, const CombinedResourceLayout &layout_)
	: Util::IntrusiveHashMapEnabled<PipelineLayout>(hash)
	, device(device_)
	, layout(layout_)
{
	VkDescriptorSetLayout pool_layouts[VULKAN_NUM_DESCRIPTOR_SETS];
	VkDescriptorSetLayout push_layouts[VULKAN_NUM_DESCRIPTOR_SETS];
	granite_set_bindings sets[VULKAN_NUM_DESCRIPTOR_SETS];
	granite_descriptor_allocator *allocators[VULKAN_NUM_DESCRIPTOR_SETS];
	for (unsigned i = 0; i < VULKAN_NUM_DESCRIPTOR_SETS; i++)
	{
		set_allocators[i] = device->request_descriptor_set_allocator(layout.sets[i], layout.stages_for_bindings[i]);
		pool_layouts[i] = set_allocators[i]->get_layout_for_pool();
		push_layouts[i] = set_allocators[i]->get_layout_for_push();
		sets[i] = granite_bindings_from(layout.sets[i]);
		allocators[i] = set_allocators[i]->get_set_allocator();
	}
	granite_pipeline_layout_create(device->get_device(), &device->get_device_table(), layout.descriptor_set_mask,
	                               layout.bindless_descriptor_set_mask, pool_layouts, push_layouts, sets,
	                               layout.stages_for_sets, &layout.push_constant_range, &pipeline_layout);
	granite_binder_layout_init(&binder_layout, hash, layout.push_constant_layout_hash, &pipeline_layout, allocators,
	                           layout.descriptor_set_mask, layout.bindless_descriptor_set_mask);
}

PipelineLayout::~PipelineLayout()
{
	granite_pipeline_layout_destroy(device->get_device(), &device->get_device_table(), &pipeline_layout);
}

Shader::Shader(granite_hash hash, Device *device_, const uint32_t *data, size_t size,
               const ResourceLayout *resource_layout)
	: Util::IntrusiveHashMapEnabled<Shader>(hash)
	, device(device_)
{
	module = granite_shader_module_create(device->get_device(), &device->get_device_table(), data, size);

	if (resource_layout)
		layout = *resource_layout;

	if (layout.bindless_set_mask != 0 && !device->get_device_features().vk12_features.descriptorIndexing)
		LOGE("Sufficient features for descriptor indexing is not supported on this device.\n");
}

Shader::~Shader()
{
	granite_shader_module_destroy(device->get_device(), &device->get_device_table(), module);
}

Program::Program(Device *device_, Shader *vertex, Shader *fragment)
    : device(device_)
{
	shaders[unsigned(ShaderStage::Vertex)] = vertex;
	shaders[unsigned(ShaderStage::Fragment)] = fragment;
	granite_program_pipelines_init(&pipelines);
	device->bake_program(*this);
}

Program::Program(Device *device_, Shader *compute_shader)
    : device(device_)
{
	shaders[unsigned(ShaderStage::Compute)] = compute_shader;
	granite_program_pipelines_init(&pipelines);
	device->bake_program(*this);
}

void Program::stage_pipeline(granite_hash hash, const Pipeline &pipeline)
{
#ifdef ENABLE_PCSX2_PROFILER
	pcsx2_profile_pipeline_handover();
#endif
	granite_program_pipelines_stage(&pipelines, hash, pipeline, device->get_device(), &device->get_device_table());
}

Program::~Program()
{
	granite_program_pipelines_destroy(&pipelines, device->get_device(), &device->get_device_table());
}

/* The image and buffer handles' constructors and deleters, which need the
 * device (what was image.cpp and buffer.cpp; an image view's framebuffer
 * is made in render_pass.c, and its accessors are inline in image.hpp). */
ImageView::ImageView(Device *device_, const CachedImageView &view_, const ImageViewCreateInfo &info_)
	: Cookie(device_)
	, device(device_)
	, view(view_)
	, info(info_)
{
	const ImageCreateInfo &image_info = info.image->get_create_info();
	if ((image_info.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && info.levels == 1 && info.layers == 1)
	{
		RenderPassInfo rp;
		rp.num_color_attachments = 1;
		rp.color_attachments[0] = this;
		compatible_render_pass = &device->request_render_pass(rp, true);
		framebuffer = granite_framebuffer_create(device->get_device(), &device->get_device_table(),
		                                         compatible_render_pass->get_render_pass(), view.view,
		                                         image_info.width, image_info.height);
	}
}

void ImageView::free_cached_view(CachedImageView &cached)
{
	device->destroy_image_view(cached);
}

ImageView::~ImageView()
{
	if (framebuffer != VK_NULL_HANDLE)
		device->destroy_framebuffer(framebuffer);
	free_cached_view(view);
	for (unsigned i = 0; i < mip_view_count; i++)
		free_cached_view(mip_views[i]);
}

Image::Image(Device *device_, VkImage image_, const CachedImageView &default_view, const DeviceAllocation &alloc_,
             const ImageCreateInfo &create_info_, VkImageViewType view_type)
    : Cookie(device_)
    , device(device_)
    , image(image_)
    , alloc(alloc_)
    , create_info(create_info_)
{
	if (view_type != VK_IMAGE_VIEW_TYPE_MAX_ENUM)
	{
		ImageViewCreateInfo info;
		info.image = this;
		info.view_type = view_type;
		info.format = create_info.format;
		info.levels = create_info.levels;
		info.layers = create_info.layers;
		view = ImageViewHandle(device->handle_pool.image_views.allocate(device, default_view, info));
	}
}

Image::~Image()
{
	device->destroy_image(image);
	if (alloc.get_memory())
		device->free_memory(alloc);
}

void ImageViewDeleter::operator()(ImageView *view)
{
	view->device->handle_pool.image_views.free(view);
}

void ImageDeleter::operator()(Image *image)
{
	image->device->handle_pool.images.free(image);
}

Buffer::Buffer(Device *device_, VkBuffer buffer_, const DeviceAllocation &alloc_, const BufferCreateInfo &info_,
               VkDeviceAddress bda_)
    : Cookie(device_)
    , device(device_)
    , buffer(buffer_)
    , alloc(alloc_)
    , info(info_)
    , bda(bda_)
{
}

Buffer::~Buffer()
{
	if (owns_buffer)
	{
		device->destroy_buffer(buffer);
		device->free_memory(alloc);
	}
}

void BufferDeleter::operator()(Buffer *buffer)
{
	buffer->device->handle_pool.buffers.free(buffer);
}

BufferView::BufferView(Device *device_,
                       const CachedBufferView &view_,
                       const BufferViewCreateInfo &create_info_)
	: Cookie(device_)
	, device(device_)
	, view(view_)
	, info(create_info_)
{
}

BufferView::~BufferView()
{
	device->destroy_buffer_view(view);
}

void BufferViewDeleter::operator()(BufferView *view)
{
	view->device->handle_pool.buffer_views.free(view);
}
}
