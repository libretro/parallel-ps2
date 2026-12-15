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

#ifndef GRANITE_RESOURCE_LAYOUT_H
#define GRANITE_RESOURCE_LAYOUT_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif
#include "descriptor_set.h"
#include "pipeline_layout.h"

/* What a shader binds (its reflection, read straight from the shader
 * bank's bytes, so its layout does not change), and what a program's
 * shaders bind together, from which its pipeline layout is made
 * (resource_layout.c). */

/* A binding's metadata, one byte: its array size in the low 7 bits
 * (GRANITE_UNSIZED_ARRAY for bindless), and whether it needs the
 * descriptor's size in the top one. */
#define GRANITE_META_ARRAY_SIZE(meta) ((meta) & 0x7fu)
#define GRANITE_META_REQUIRES_SIZE 0x80u

#define GRANITE_NUM_SHADER_STAGES_ALL 6

typedef struct granite_set_layout
{
	uint32_t sampled_image_mask;
	uint32_t storage_image_mask;
	uint32_t uniform_buffer_mask;
	uint32_t storage_buffer_mask;
	uint32_t rtas_mask;
	uint32_t sampled_texel_buffer_mask;
	uint32_t storage_texel_buffer_mask;
	uint32_t input_attachment_mask;
	uint32_t sampler_mask;
	uint32_t separate_image_mask;
	uint32_t fp_mask;
	uint32_t immutable_sampler_mask;
	uint8_t meta[GRANITE_NUM_BINDINGS];
} granite_set_layout;

typedef struct granite_resource_layout
{
	granite_set_layout sets[GRANITE_NUM_DESCRIPTOR_SETS];
	uint32_t input_mask; /* serialized; unused */
	uint32_t output_mask;
	uint32_t push_constant_size;
	uint32_t spec_constant_mask;
	uint32_t bindless_set_mask;
} granite_resource_layout;

#define GRANITE_RESOURCE_LAYOUT_VERSION 7

typedef struct granite_combined_layout
{
	uint32_t render_target_mask;
	granite_set_layout sets[GRANITE_NUM_DESCRIPTOR_SETS];
	uint32_t stages_for_bindings[GRANITE_NUM_DESCRIPTOR_SETS][GRANITE_NUM_BINDINGS];
	uint32_t stages_for_sets[GRANITE_NUM_DESCRIPTOR_SETS];
	VkPushConstantRange push_constant_range;
	uint32_t descriptor_set_mask;
	uint32_t bindless_descriptor_set_mask;
	uint32_t spec_constant_mask[GRANITE_NUM_SHADER_STAGES_ALL];
	uint32_t combined_spec_constant_mask;
	uint64_t push_constant_layout_hash;
} granite_combined_layout;

#ifdef __cplusplus
extern "C" {
#endif

/* A program's combined layout from its shaders' (@stages, one per shader
 * stage, NULL where it has none; the fragment stage's outputs are its
 * render targets). */
void granite_combined_layout_merge(granite_combined_layout *combined,
	const granite_resource_layout *const *stages);

/* The keys of the device's caches. */
uint64_t granite_combined_layout_hash(const granite_combined_layout *combined);
uint64_t granite_set_allocator_hash(const granite_set_layout *set, const uint32_t *stages_for_bindings);
/* a compute program (@fragment_hash unused) or a graphics one */
uint64_t granite_program_hash(uint64_t first_hash, uint64_t fragment_hash, int graphics);

#ifdef __cplusplus
}
#endif

#endif
