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

/* Resource layouts (resource_layout.h). */

#include <string.h>

#include "resource_layout.h"
#include "hash.h"

void pgs_log(int level, const char *fmt, ...);

/* (the fragment stage: Vulkan's order, tessellation and geometry
 * skipped) */
#define GRANITE_STAGE_FRAGMENT 4

static uint32_t granite_set_active(const granite_set_layout *s)
{
	return s->sampled_image_mask | s->storage_image_mask | s->uniform_buffer_mask | s->storage_buffer_mask |
	       s->rtas_mask | s->sampled_texel_buffer_mask | s->storage_texel_buffer_mask | s->input_attachment_mask |
	       s->sampler_mask | s->separate_image_mask;
}

void granite_combined_layout_merge(granite_combined_layout *combined,
	const granite_resource_layout *const *stages)
{
	unsigned i, set, binding;

	memset(combined, 0, sizeof(*combined));
	if (stages[GRANITE_STAGE_FRAGMENT])
		combined->render_target_mask |= stages[GRANITE_STAGE_FRAGMENT]->output_mask;

	for (i = 0; i < GRANITE_NUM_SHADER_STAGES_ALL; i++)
	{
		const granite_resource_layout *shader = stages[i];
		const uint32_t stage_mask = 1u << i;
		if (!shader)
			continue;

		for (set = 0; set < GRANITE_NUM_DESCRIPTOR_SETS; set++)
		{
			granite_set_layout *c = &combined->sets[set];
			const granite_set_layout *s = &shader->sets[set];
			uint32_t active = granite_set_active(s);

			c->sampled_image_mask |= s->sampled_image_mask;
			c->storage_image_mask |= s->storage_image_mask;
			c->uniform_buffer_mask |= s->uniform_buffer_mask;
			c->storage_buffer_mask |= s->storage_buffer_mask;
			c->rtas_mask |= s->rtas_mask;
			c->sampled_texel_buffer_mask |= s->sampled_texel_buffer_mask;
			c->storage_texel_buffer_mask |= s->storage_texel_buffer_mask;
			c->input_attachment_mask |= s->input_attachment_mask;
			c->sampler_mask |= s->sampler_mask;
			c->separate_image_mask |= s->separate_image_mask;

			if (active)
				combined->stages_for_sets[set] |= stage_mask;

			for (binding = 0; active; binding++, active >>= 1)
			{
				uint8_t *meta;
				uint8_t shader_meta;
				if (!(active & 1u))
					continue;
				combined->stages_for_bindings[set][binding] |= stage_mask;
				meta = &c->meta[binding];
				shader_meta = s->meta[binding];
				if (GRANITE_META_ARRAY_SIZE(*meta) &&
				    GRANITE_META_ARRAY_SIZE(*meta) != GRANITE_META_ARRAY_SIZE(shader_meta))
					pgs_log(3, "Mismatch between array sizes in different shaders.\n");
				else
					*meta = (uint8_t)((*meta & GRANITE_META_REQUIRES_SIZE) | GRANITE_META_ARRAY_SIZE(shader_meta));
				*meta |= (uint8_t)(shader_meta & GRANITE_META_REQUIRES_SIZE);
			}
		}

		/* One push constant range for them all: splitting it gains
		 * nothing. */
		if (shader->push_constant_size != 0)
		{
			combined->push_constant_range.stageFlags |= stage_mask;
			if (shader->push_constant_size > combined->push_constant_range.size)
				combined->push_constant_range.size = shader->push_constant_size;
		}

		combined->spec_constant_mask[i] = shader->spec_constant_mask;
		combined->combined_spec_constant_mask |= shader->spec_constant_mask;
		combined->bindless_descriptor_set_mask |= shader->bindless_set_mask;
	}

	for (set = 0; set < GRANITE_NUM_DESCRIPTOR_SETS; set++)
	{
		if (combined->stages_for_sets[set] == 0)
			continue;
		combined->descriptor_set_mask |= 1u << set;

		for (binding = 0; binding < GRANITE_NUM_BINDINGS; binding++)
		{
			uint8_t *meta = &combined->sets[set].meta[binding];
			const unsigned size = GRANITE_META_ARRAY_SIZE(*meta);
			unsigned k;
			if (size == GRANITE_UNSIZED_ARRAY)
			{
				for (k = 1; k < GRANITE_NUM_BINDINGS; k++)
					if (combined->stages_for_bindings[set][k] != 0)
						pgs_log(3, "Using bindless for set = %u, but binding = %u has a descriptor attached to it.\n",
							set, k);
				/* one descriptor set layout for every bindless set */
				combined->stages_for_bindings[set][binding] = VK_SHADER_STAGE_ALL;
			}
			else if (size == 0)
				*meta = (uint8_t)((*meta & GRANITE_META_REQUIRES_SIZE) | 1u);
			else
			{
				/* (within the set: an array running past its last
				 * binding aliases nothing there) */
				for (k = 1; k < size && binding + k < GRANITE_NUM_BINDINGS; k++)
					if (combined->stages_for_bindings[set][binding + k] != 0)
						pgs_log(3, "Detected binding aliasing for (%u, %u). Binding array with %u elements starting at (%u, %u) overlaps.\n",
							set, binding + k, size, set, binding);
			}
		}
	}

	combined->push_constant_layout_hash = granite_hash_u32(
		granite_hash_u32(GRANITE_HASH_INIT, combined->push_constant_range.stageFlags),
		combined->push_constant_range.size);
}

uint64_t granite_combined_layout_hash(const granite_combined_layout *combined)
{
	granite_hash h = GRANITE_HASH_INIT;
	h = granite_hash_words(h, (const uint32_t *)(const void *)combined->sets, sizeof(combined->sets));
	h = granite_hash_words(h, &combined->stages_for_bindings[0][0], sizeof(combined->stages_for_bindings));
	h = granite_hash_u32(h, combined->push_constant_range.stageFlags);
	h = granite_hash_u32(h, combined->push_constant_range.size);
	h = granite_hash_words(h, combined->spec_constant_mask, sizeof(combined->spec_constant_mask));
	return granite_hash_u32(h, combined->render_target_mask);
}

uint64_t granite_set_allocator_hash(const granite_set_layout *set, const uint32_t *stages_for_bindings)
{
	granite_hash h = granite_hash_words(GRANITE_HASH_INIT, (const uint32_t *)(const void *)set, sizeof(*set));
	return granite_hash_words(h, stages_for_bindings, sizeof(uint32_t) * GRANITE_NUM_BINDINGS);
}

uint64_t granite_program_hash(uint64_t first_hash, uint64_t fragment_hash, int graphics)
{
	granite_hash h = granite_hash_u64(GRANITE_HASH_INIT, first_hash);
	if (graphics)
		h = granite_hash_u64(h, fragment_hash);
	return granite_hash_u32(h, 0);
}
