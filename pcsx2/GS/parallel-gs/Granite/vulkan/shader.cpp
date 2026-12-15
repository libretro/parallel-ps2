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
#include "shader.hpp"
#include "device.hpp"
#ifdef ENABLE_PCSX2_PROFILER
extern "C" void pcsx2_profile_pipeline_handover(void);
#endif

using namespace Util;

namespace Vulkan
{
PipelineLayout::PipelineLayout(Hash hash, Device *device_, const CombinedResourceLayout &layout_)
	: IntrusiveHashMapEnabled<PipelineLayout>(hash)
	, device(device_)
	, layout(layout_)
{
	VkDescriptorSetLayout pool_layouts[VULKAN_NUM_DESCRIPTOR_SETS];
	VkDescriptorSetLayout push_layouts[VULKAN_NUM_DESCRIPTOR_SETS];
	granite_set_bindings sets[VULKAN_NUM_DESCRIPTOR_SETS];
	for (unsigned i = 0; i < VULKAN_NUM_DESCRIPTOR_SETS; i++)
	{
		set_allocators[i] = device->request_descriptor_set_allocator(layout.sets[i], layout.stages_for_bindings[i]);
		pool_layouts[i] = set_allocators[i]->get_layout_for_pool();
		push_layouts[i] = set_allocators[i]->get_layout_for_push();
		sets[i] = granite_bindings_from(layout.sets[i]);
	}
	granite_pipeline_layout_create(device->get_device(), &device->get_device_table(), layout.descriptor_set_mask,
	                               layout.bindless_descriptor_set_mask, pool_layouts, push_layouts, sets,
	                               layout.stages_for_sets, &layout.push_constant_range, &pipeline_layout);

	binder_layout.hash = hash;
	binder_layout.push_constant_layout_hash = layout.push_constant_layout_hash;
	binder_layout.pipeline_layout = &pipeline_layout;
	for (unsigned i = 0; i < VULKAN_NUM_DESCRIPTOR_SETS; i++)
		binder_layout.allocators[i] = set_allocators[i]->get_set_allocator();
	binder_layout.descriptor_set_mask = layout.descriptor_set_mask;
	binder_layout.bindless_set_mask = layout.bindless_descriptor_set_mask;
}

PipelineLayout::~PipelineLayout()
{
	granite_pipeline_layout_destroy(device->get_device(), &device->get_device_table(), &pipeline_layout);
}

// Implicitly also checks for endian issues.
static const uint16_t reflection_magic[] = { 'G', 'R', 'A', ResourceLayout::Version };

bool ResourceLayout::unserialize(const uint8_t *data, size_t size)
{
	if (size != sizeof(*this) + sizeof(reflection_magic))
	{
		LOGE("Reflection size mismatch.\n");
		return false;
	}

	if (memcmp(data, reflection_magic, sizeof(reflection_magic)) != 0)
	{
		LOGE("Magic mismatch.\n");
		return false;
	}

	memcpy(this, data + sizeof(reflection_magic), sizeof(*this));
	return true;
}

Util::Hash Shader::hash(const uint32_t *data, size_t size)
{
	Util::Hasher hasher;
	hasher.data(data, size);
	return hasher.get();
}

Shader::Shader(Hash hash, Device *device_, const uint32_t *data, size_t size,
               const ResourceLayout *resource_layout)
	: IntrusiveHashMapEnabled<Shader>(hash)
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

void Program::set_shader(ShaderStage stage, Shader *handle)
{
	shaders[Util::ecast(stage)] = handle;
}

Program::Program(Device *device_, Shader *vertex, Shader *fragment)
    : device(device_)
{
	set_shader(ShaderStage::Vertex, vertex);
	set_shader(ShaderStage::Fragment, fragment);
	device->bake_program(*this);
	/* A pipeline built ahead is staged here during play. */
	staged.reserve(0);
}

Program::Program(Device *device_, Shader *compute_shader)
    : device(device_)
{
	set_shader(ShaderStage::Compute, compute_shader);
	device->bake_program(*this);
	/* A pipeline built ahead is staged here during play. */
	staged.reserve(0);
}

Pipeline Program::get_pipeline(Hash hash) const
{
	auto *ret = pipelines.find(hash);
	return ret ? ret->get() : Pipeline{};
}

Pipeline Program::add_pipeline(Hash hash, const Pipeline &pipeline)
{
	return pipelines.emplace_yield(hash, pipeline)->get();
}

Pipeline Program::take_staged_pipeline(Hash hash)
{
	StagedPipeline *ret = staged.find(hash);
	Pipeline pipeline = {};
	if (ret)
	{
		pipeline = ret->pipeline;
		staged.erase(hash);
	}
	return pipeline;
}

void Program::stage_pipeline(Hash hash, const Pipeline &pipeline)
{
#ifdef ENABLE_PCSX2_PROFILER
	pcsx2_profile_pipeline_handover();
#endif
	if (pipelines.find(hash) || staged.find(hash))
		destroy_pipeline(pipeline);
	else
		staged.insert(hash)->pipeline = pipeline;
}

void Program::reserve_pipelines(size_t n)
{
	pipelines.reserve(n);
	staged.reserve(n);
}

bool Program::has_pipeline(Hash hash) const
{
	return pipelines.find(hash) || staged.find(hash);
}

void Program::destroy_pipeline(const Pipeline &pipeline)
{
	device->get_device_table().vkDestroyPipeline(device->get_device(), pipeline.pipeline, nullptr);
}

Program::~Program()
{
	/* (one taken left the set: what is here was never used) */
	staged.for_each([this](StagedPipeline &pipe) {
		destroy_pipeline(pipe.pipeline);
	});
	pipelines.for_each([this](Util::IntrusivePODWrapper<Pipeline> &pipe) {
		destroy_pipeline(pipe.get());
	});
}
}
