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

#include "pipeline_layout.h"
#include "descriptor_binder.h"
#include "program_pipelines.h"

#include "cookie.hpp"
#include "descriptor_set.hpp"
#include "hash.hpp"
#include "intrusive.hpp"
#include "limits.hpp"
#include "vulkan_headers.hpp"
#include "enum_cast.hpp"

namespace Vulkan
{
class Device;

enum class ShaderStage
{
	Vertex = 0,
	Fragment = 4, // Skip over tess/geom to match Vulkan ordering.
	Compute,
	Count
};

struct ResourceLayout
{
	DescriptorSetLayout sets[VULKAN_NUM_DESCRIPTOR_SETS];
	uint32_t input_mask = 0; /* serialized; unused */
	uint32_t output_mask = 0;
	uint32_t push_constant_size = 0;
	uint32_t spec_constant_mask = 0;
	uint32_t bindless_set_mask = 0;
	enum { Version = 7 };

	bool unserialize(const uint8_t *data, size_t size)
	{
		return granite_resource_layout_read(this, sizeof(*this), data, size, Version) != 0;
	}
};
static_assert(sizeof(DescriptorSetLayout) % 8 == 0, "Size of DescriptorSetLayout does not align to 64 bits.");

struct CombinedResourceLayout
{
	uint32_t render_target_mask = 0;
	DescriptorSetLayout sets[VULKAN_NUM_DESCRIPTOR_SETS] = {};
	uint32_t stages_for_bindings[VULKAN_NUM_DESCRIPTOR_SETS][VULKAN_NUM_BINDINGS] = {};
	uint32_t stages_for_sets[VULKAN_NUM_DESCRIPTOR_SETS] = {};
	VkPushConstantRange push_constant_range = {};
	uint32_t descriptor_set_mask = 0;
	uint32_t bindless_descriptor_set_mask = 0;
	uint32_t spec_constant_mask[Util::ecast(ShaderStage::Count)] = {};
	uint32_t combined_spec_constant_mask = 0;
	Util::Hash push_constant_layout_hash = 0;
};

/* (pipeline_layout.h: every member at offset 0, as update templates read it) */
typedef granite_resource_binding ResourceBinding;

class PipelineLayout : public HashedObject<PipelineLayout>
{
public:
	PipelineLayout(Util::Hash hash, Device *device, const CombinedResourceLayout &layout);
	~PipelineLayout();

	const CombinedResourceLayout &get_resource_layout() const
	{
		return layout;
	}

	// Legacy
	VkPipelineLayout get_layout() const
	{
		return pipeline_layout.layout;
	}

	DescriptorSetAllocator *get_allocator(unsigned set) const
	{
		return set_allocators[set];
	}

	VkDescriptorUpdateTemplate get_update_template(unsigned set) const
	{
		return pipeline_layout.update_template[set];
	}

	uint32_t get_push_set_index() const
	{
		return pipeline_layout.push_set_index;
	}

	const granite_binder_layout &get_binder_layout() const
	{
		return binder_layout;
	}

private:
	Device *device;
	CombinedResourceLayout layout;
	DescriptorSetAllocator *set_allocators[VULKAN_NUM_DESCRIPTOR_SETS] = {};
	/* (pipeline_layout.c makes it) */
	granite_pipeline_layout pipeline_layout = {};
	/* what this layout means to a command buffer's descriptor binder */
	granite_binder_layout binder_layout = {};
};

class Shader : public HashedObject<Shader>
{
public:
	Shader(Util::Hash binding, Device *device, const uint32_t *data, size_t size,
	       const ResourceLayout *layout = nullptr);
	~Shader();

	const ResourceLayout &get_layout() const
	{
		return layout;
	}

	VkShaderModule get_module() const
	{
		return module;
	}

	static Util::Hash hash(const uint32_t *data, size_t size)
	{
		return granite_hash_words(GRANITE_HASH_INIT, data, size);
	}

private:
	Device *device;
	VkShaderModule module = VK_NULL_HANDLE;
	ResourceLayout layout;
};

/* (program_pipelines.h) */
typedef granite_pipeline Pipeline;

class Program : public HashedObject<Program>
{
public:
	Program(Device *device, Shader *vertex, Shader *fragment);
	Program(Device *device, Shader *compute);
	~Program();

	inline Shader *get_shader(ShaderStage stage) const
	{
		return shaders[Util::ecast(stage)];
	}

	void set_pipeline_layout(const PipelineLayout *new_layout)
	{
		layout = new_layout;
	}

	const PipelineLayout *get_pipeline_layout() const
	{
		return layout;
	}

	Pipeline get_pipeline(Util::Hash hash) const
	{
		return granite_program_pipelines_get(&pipelines, hash);
	}

	Pipeline add_pipeline(Util::Hash hash, const Pipeline &pipeline)
	{
		return granite_program_pipelines_add(&pipelines, hash, pipeline);
	}

	/* Pipelines built ahead wait here, handed over by the device, until
	 * the recording thread misses on one and takes it into the table.
	 * That thread's alone: nothing locks. */
	Pipeline take_staged_pipeline(Util::Hash hash)
	{
		return granite_program_pipelines_take_staged(&pipelines, hash);
	}

	/* Keeps @pipeline for a later miss, or destroys it when the table
	 * or the staged set already has one for @hash. */
	void stage_pipeline(Util::Hash hash, const Pipeline &pipeline);
	/* Room for @n pipelines in the table and the staged set, made now, so
	 * the ones built ahead go in during play without allocating. Before
	 * any is built. */
	void reserve_pipelines(size_t n)
	{
		granite_program_pipelines_reserve(&pipelines, n);
	}

	/* Whether the table or the staged set has one for @hash. */
	bool has_pipeline(Util::Hash hash) const
	{
		return granite_program_pipelines_has(&pipelines, hash) != 0;
	}

private:
	Device *device;
	Shader *shaders[Util::ecast(ShaderStage::Count)] = {};
	const PipelineLayout *layout = nullptr;
	/* the table and the staged set (program_pipelines.c) */
	granite_program_pipelines pipelines;
};
}
