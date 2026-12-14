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

/* Pipeline keys (pipeline_hash.h). */

#include <string.h>

#include "pipeline_hash.h"

/* VkBlendFactor's CONSTANT_COLOR and CONSTANT_ALPHA */
#define GRANITE_BLEND_FACTOR_CONSTANT_COLOR 10u
#define GRANITE_BLEND_FACTOR_CONSTANT_ALPHA 12u

static int granite_blend_factor_reads_constant(uint32_t factor)
{
	return factor == GRANITE_BLEND_FACTOR_CONSTANT_COLOR || factor == GRANITE_BLEND_FACTOR_CONSTANT_ALPHA;
}

/* the mask, then each constant in it, lowest first */
static granite_hash granite_hash_spec_constants(granite_hash h, uint32_t spec_mask, const uint32_t *spec_constants)
{
	uint32_t bit;
	h = granite_hash_u32(h, spec_mask);
	for (bit = 0; bit < 32; bit++)
		if (spec_mask & (1u << bit))
			h = granite_hash_u32(h, spec_constants[bit]);
	return h;
}

granite_hash granite_compute_pipeline_hash(uint64_t program_hash, uint64_t layout_hash, uint32_t spec_mask,
	const uint32_t *spec_constants, int subgroup_control, uint32_t subgroup_minimum_size_log2,
	uint32_t subgroup_maximum_size_log2, uint32_t subgroup_full_group, uint32_t subgroup_size_tag)
{
	granite_hash h = GRANITE_HASH_INIT;
	h = granite_hash_u64(h, program_hash);
	h = granite_hash_u64(h, layout_hash);
	h = granite_hash_spec_constants(h, spec_mask, spec_constants);
	if (subgroup_control)
	{
		h = granite_hash_u32(h, 1);
		h = granite_hash_u32(h, subgroup_minimum_size_log2);
		h = granite_hash_u32(h, subgroup_maximum_size_log2);
		h = granite_hash_u32(h, subgroup_full_group);
		h = granite_hash_u32(h, subgroup_size_tag);
	}
	else
		h = granite_hash_u32(h, 0);
	return h;
}

granite_hash granite_graphics_pipeline_hash(uint64_t render_pass_hash, uint64_t program_hash, uint64_t layout_hash,
	const uint32_t *static_words, size_t static_size, int blend_enable, int dynamic_blend_constants,
	uint32_t src_color_blend, uint32_t src_alpha_blend, uint32_t dst_color_blend, uint32_t dst_alpha_blend,
	const float *blend_constants, uint32_t spec_mask, const uint32_t *spec_constants)
{
	granite_hash h = GRANITE_HASH_INIT;
	h = granite_hash_u64(h, render_pass_hash);
	h = granite_hash_u64(h, program_hash);
	h = granite_hash_u64(h, layout_hash);
	h = granite_hash_words(h, static_words, static_size);
	if (blend_enable && !dynamic_blend_constants
		&& (granite_blend_factor_reads_constant(src_color_blend) || granite_blend_factor_reads_constant(src_alpha_blend)
			|| granite_blend_factor_reads_constant(dst_color_blend)
			|| granite_blend_factor_reads_constant(dst_alpha_blend)))
	{
		/* (the floats' bits, a word each) */
		uint32_t words[4];
		memcpy(words, blend_constants, sizeof(words));
		h = granite_hash_words(h, words, sizeof(words));
	}
	return granite_hash_spec_constants(h, spec_mask, spec_constants);
}
