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

#ifndef GRANITE_PIPELINE_LAYOUT_H
#define GRANITE_PIPELINE_LAYOUT_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif
#include "descriptor_set.h"

/* Shader modules and pipeline layouts (pipeline_layout.c): a pipeline layout of up
 * to GRANITE_NUM_DESCRIPTOR_SETS sets, the last that has a push layout
 * made the push descriptor set, and an update template a set that writes
 * a set's descriptors from an array of granite_resource_binding. */

#define GRANITE_NUM_DESCRIPTOR_SETS 4

/* One binding's resource as an update template reads it: every member at
 * offset 0, so a binding's place is its index times the union's size. */
typedef union granite_resource_binding
{
	VkDescriptorBufferInfo buffer;
	VkDescriptorImageInfo image;
	union
	{
		VkBufferView handle;
	} buffer_view;
} granite_resource_binding;

typedef struct granite_pipeline_layout
{
	VkPipelineLayout layout;
	VkDescriptorUpdateTemplate update_template[GRANITE_NUM_DESCRIPTOR_SETS];
	/* the set written with push descriptors, UINT32_MAX for none */
	uint32_t push_set_index;
} granite_pipeline_layout;

#ifdef __cplusplus
extern "C" {
#endif

/* An update template's entries for a set: every uniform and storage
 * buffer, texel buffer, image, sampler (not immutable) and input
 * attachment, one entry an array element (RenderDoc mishandles a count
 * above 1). At most capacity entries (the rest dropped, and logged);
 * returns how many. */
uint32_t granite_update_template_entries(const granite_set_bindings *set, VkDescriptorUpdateTemplateEntry *entries,
	uint32_t capacity);

/* The pipeline layout of the sets in descriptor_set_mask (set i's layouts
 * pool_layouts[i] and push_layouts[i], VK_NULL_HANDLE where it has no push
 * layout), with push_constant_range where its stages are set; then an
 * update template for each set that is not bindless, for the compute or
 * graphics bind point by stages_for_sets. What the driver will not make is
 * left VK_NULL_HANDLE (and logged). */
void granite_pipeline_layout_create(VkDevice device, const struct VulkanDeviceTable *table,
	uint32_t descriptor_set_mask, uint32_t bindless_descriptor_set_mask, const VkDescriptorSetLayout *pool_layouts,
	const VkDescriptorSetLayout *push_layouts, const granite_set_bindings *sets, const uint32_t *stages_for_sets,
	const VkPushConstantRange *push_constant_range, granite_pipeline_layout *out);
void granite_pipeline_layout_destroy(VkDevice device, const struct VulkanDeviceTable *table,
	granite_pipeline_layout *layout);

/* A shader module of size bytes of SPIR-V; VK_NULL_HANDLE when the driver
 * makes none (logged). */
VkShaderModule granite_shader_module_create(VkDevice device, const struct VulkanDeviceTable *table,
	const uint32_t *code, size_t size);
void granite_shader_module_destroy(VkDevice device, const struct VulkanDeviceTable *table, VkShaderModule module);

/* A shader's reflection (its resource layout, @layout_size bytes) read
 * from @data: the magic 'G', 'R', 'A', @version as four 16-bit words, then
 * the layout's bytes as they are in memory (which also catches the other
 * endianness). 0, and @layout untouched, when the size or magic is
 * wrong. */
int granite_resource_layout_read(void *layout, size_t layout_size, const uint8_t *data, size_t size,
	unsigned version);

#ifdef __cplusplus
}
#endif

#endif
