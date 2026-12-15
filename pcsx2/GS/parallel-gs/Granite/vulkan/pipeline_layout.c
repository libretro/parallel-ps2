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

/* Shader modules and pipeline layouts (pipeline_layout.h). */

#include <stdlib.h>
#include <string.h>

#include "pipeline_layout.h"

/* Granite's log (logging.hpp), the frontend's from any thread. */
void pgs_log(int level, const char *fmt, ...);

/* --- update templates ------------------------------------------------- */

static void granite_template_add(const granite_set_bindings *set, uint32_t mask, VkDescriptorType type,
	VkDescriptorUpdateTemplateEntry *entries, uint32_t capacity, uint32_t *count)
{
	uint32_t b;
	/* (lowest binding first) */
	for (b = 0; b < GRANITE_NUM_BINDINGS; b++)
	{
		uint32_t i;
		if (!(mask & (1u << b)))
			continue;
		for (i = 0; i < set->array_size[b]; i++)
		{
			VkDescriptorUpdateTemplateEntry *entry;
			if (*count >= capacity)
			{
				pgs_log(3, "More than %u descriptor update template entries; the rest are dropped.\n", capacity);
				return;
			}
			entry                  = &entries[(*count)++];
			entry->descriptorType  = type;
			entry->dstBinding      = b;
			entry->dstArrayElement = i;
			entry->descriptorCount = 1;
			entry->offset          = sizeof(granite_resource_binding) * (b + i);
			entry->stride          = sizeof(granite_resource_binding);
		}
	}
}

uint32_t granite_update_template_entries(const granite_set_bindings *set, VkDescriptorUpdateTemplateEntry *entries,
	uint32_t capacity)
{
	uint32_t count = 0;
	granite_template_add(set, set->uniform_buffer_mask, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, entries, capacity, &count);
	granite_template_add(set, set->storage_buffer_mask, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, entries, capacity, &count);
	granite_template_add(set, set->sampled_texel_buffer_mask, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, entries,
		capacity, &count);
	granite_template_add(set, set->storage_texel_buffer_mask, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, entries,
		capacity, &count);
	granite_template_add(set, set->sampled_image_mask, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, entries, capacity,
		&count);
	granite_template_add(set, set->separate_image_mask, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, entries, capacity, &count);
	granite_template_add(set, set->sampler_mask & ~set->immutable_sampler_mask, VK_DESCRIPTOR_TYPE_SAMPLER, entries,
		capacity, &count);
	granite_template_add(set, set->storage_image_mask, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, entries, capacity, &count);
	granite_template_add(set, set->input_attachment_mask, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, entries, capacity,
		&count);
	return count;
}

/* --- pipeline layouts -------------------------------------------------- */

/* (a set's entries: every binding at most 127 elements, of each type) */
#define GRANITE_TEMPLATE_ROOM 512

void granite_pipeline_layout_create(VkDevice device, const struct VulkanDeviceTable *table,
	uint32_t descriptor_set_mask, uint32_t bindless_descriptor_set_mask, const VkDescriptorSetLayout *pool_layouts,
	const VkDescriptorSetLayout *push_layouts, const granite_set_bindings *sets, const uint32_t *stages_for_sets,
	const VkPushConstantRange *push_constant_range, granite_pipeline_layout *out)
{
	VkDescriptorSetLayout layouts[GRANITE_NUM_DESCRIPTOR_SETS];
	VkDescriptorUpdateTemplateEntry entries[GRANITE_TEMPLATE_ROOM];
	VkPipelineLayoutCreateInfo info;
	uint32_t num_sets = 0;
	uint32_t i;

	memset(out, 0, sizeof(*out));
	out->push_set_index = UINT32_MAX;
	for (i = 0; i < GRANITE_NUM_DESCRIPTOR_SETS; i++)
	{
		layouts[i] = pool_layouts[i];
		if (descriptor_set_mask & (1u << i))
		{
			num_sets = i + 1;
			/* The last set in the layout, taken as the most often written,
			 * is the push descriptor set if it can be: only one can. */
			if (push_layouts[i] != VK_NULL_HANDLE)
				out->push_set_index = i;
		}
	}
	if (out->push_set_index != UINT32_MAX)
		layouts[out->push_set_index] = push_layouts[out->push_set_index];

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	if (num_sets)
	{
		info.setLayoutCount = num_sets;
		info.pSetLayouts    = layouts;
	}
	if (push_constant_range->stageFlags != 0)
	{
		info.pushConstantRangeCount = 1;
		info.pPushConstantRanges    = push_constant_range;
	}
	if (table->vkCreatePipelineLayout(device, &info, NULL, &out->layout) != VK_SUCCESS)
		pgs_log(3, "Failed to create pipeline layout.\n");

	for (i = 0; i < GRANITE_NUM_DESCRIPTOR_SETS; i++)
	{
		VkDescriptorUpdateTemplateCreateInfo tinfo;
		if (!(descriptor_set_mask & (1u << i)) || (bindless_descriptor_set_mask & (1u << i)))
			continue;
		memset(&tinfo, 0, sizeof(tinfo));
		tinfo.sType                      = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO;
		tinfo.pipelineLayout             = out->layout;
		tinfo.descriptorUpdateEntryCount = granite_update_template_entries(&sets[i], entries, GRANITE_TEMPLATE_ROOM);
		tinfo.pDescriptorUpdateEntries   = entries;
		if (i == out->push_set_index)
		{
			tinfo.descriptorSetLayout = push_layouts[i];
			tinfo.templateType        = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS;
		}
		else
		{
			tinfo.descriptorSetLayout = pool_layouts[i];
			tinfo.templateType        = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
		}
		tinfo.set               = i;
		tinfo.pipelineBindPoint = (stages_for_sets[i] & VK_SHADER_STAGE_COMPUTE_BIT) ? VK_PIPELINE_BIND_POINT_COMPUTE
																					 : VK_PIPELINE_BIND_POINT_GRAPHICS;
		if (table->vkCreateDescriptorUpdateTemplate(device, &tinfo, NULL, &out->update_template[i]) != VK_SUCCESS)
			pgs_log(3, "Failed to create descriptor update template.\n");
	}
}

void granite_pipeline_layout_destroy(VkDevice device, const struct VulkanDeviceTable *table,
	granite_pipeline_layout *layout)
{
	uint32_t i;
	if (layout->layout != VK_NULL_HANDLE)
		table->vkDestroyPipelineLayout(device, layout->layout, NULL);
	for (i = 0; i < GRANITE_NUM_DESCRIPTOR_SETS; i++)
		if (layout->update_template[i] != VK_NULL_HANDLE)
			table->vkDestroyDescriptorUpdateTemplate(device, layout->update_template[i], NULL);
	layout->layout = VK_NULL_HANDLE;
	memset(layout->update_template, 0, sizeof(layout->update_template));
}

/* --- shader modules ---------------------------------------------------- */

VkShaderModule granite_shader_module_create(VkDevice device, const struct VulkanDeviceTable *table,
	const uint32_t *code, size_t size)
{
	VkShaderModuleCreateInfo info;
	VkShaderModule module = VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = size;
	info.pCode    = code;
	if (table->vkCreateShaderModule(device, &info, NULL, &module) != VK_SUCCESS)
	{
		pgs_log(3, "Failed to create shader module.\n");
		return VK_NULL_HANDLE;
	}
	return module;
}

void granite_shader_module_destroy(VkDevice device, const struct VulkanDeviceTable *table, VkShaderModule module)
{
	if (module != VK_NULL_HANDLE)
		table->vkDestroyShaderModule(device, module, NULL);
}

int granite_resource_layout_read(void *layout, size_t layout_size, const uint8_t *data, size_t size,
	unsigned version)
{
	uint16_t magic[4];
	magic[0] = 'G';
	magic[1] = 'R';
	magic[2] = 'A';
	magic[3] = (uint16_t)version;
	if (size != layout_size + sizeof(magic))
	{
		pgs_log(3, "Reflection size mismatch.\n");
		return 0;
	}
	if (memcmp(data, magic, sizeof(magic)) != 0)
	{
		pgs_log(3, "Magic mismatch.\n");
		return 0;
	}
	memcpy(layout, data + sizeof(magic), layout_size);
	return 1;
}
