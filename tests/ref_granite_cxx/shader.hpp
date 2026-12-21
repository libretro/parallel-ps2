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

#include "vulkan_common.hpp"
#include "descriptor_set.hpp"
#include "hash.h"
#include "../ref_pgs_cxx/intrusive.hpp"
#include "granite_limits.h"
#include "vulkan_headers.h"
#include "object_cache.h"

namespace Vulkan
{
class Device;

/* What a shader binds (resource_layout.h), zero until its reflection is
 * read in. */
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
static_assert(sizeof(ResourceLayout) == sizeof(granite_resource_layout), "ResourceLayout adds nothing to the C");
static_assert(sizeof(DescriptorSetLayout) % 8 == 0, "Size of DescriptorSetLayout does not align to 64 bits.");

/* What a program's shaders bind together (resource_layout.h). */
typedef granite_combined_layout CombinedResourceLayout;

/* (pipeline_layout.h: every member at offset 0, as update templates read it) */
typedef granite_resource_binding ResourceBinding;

/* The device's cached objects, C structs (object_cache.h): a pipeline
 * layout, a shader, a program and its pipelines (program_pipelines.h). */
typedef granite_layout PipelineLayout;
typedef granite_shader Shader;
typedef granite_program Program;
typedef granite_pipeline Pipeline;
}
