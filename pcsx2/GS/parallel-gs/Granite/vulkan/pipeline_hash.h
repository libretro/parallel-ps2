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

#ifndef GRANITE_PIPELINE_HASH_H
#define GRANITE_PIPELINE_HASH_H

#include <stddef.h>
#include <stdint.h>
#include "hash.h"

/* The keys a command buffer finds its pipelines by (pipeline_hash.c):
 * what a compute or graphics pipeline is built from, hashed. */

/* the user specialisation constants a pipeline takes */
#define GRANITE_NUM_USER_SPEC_CONSTANTS 8

#ifdef __cplusplus
extern "C" {
#endif

/* A compute pipeline's key: its program and layout, the specialisation
 * constants in spec_mask (the layout's and the state's, ANDed) with
 * their values, and, when it controls its subgroup size, the sizes, the
 * full-group flag and the device's subgroup size range (subgroup_size_tag:
 * how the requirement lowers to a pipeline depends on it). */
granite_hash granite_compute_pipeline_hash(uint64_t program_hash, uint64_t layout_hash, uint32_t spec_mask,
	const uint32_t *spec_constants, int subgroup_control, uint32_t subgroup_minimum_size_log2,
	uint32_t subgroup_maximum_size_log2, uint32_t subgroup_full_group, uint32_t subgroup_size_tag);

/* A graphics pipeline's key: its compatible render pass, program and
 * layout, its static state words, the blend constants when blending reads
 * them and they are not dynamic, and the specialisation constants in
 * spec_mask with their values. The blend factors are VkBlendFactor
 * values. */
granite_hash granite_graphics_pipeline_hash(uint64_t render_pass_hash, uint64_t program_hash, uint64_t layout_hash,
	const uint32_t *static_words, size_t static_size, int blend_enable, int dynamic_blend_constants,
	uint32_t src_color_blend, uint32_t src_alpha_blend, uint32_t dst_color_blend, uint32_t dst_alpha_blend,
	const float *blend_constants, uint32_t spec_mask, const uint32_t *spec_constants);

#ifdef __cplusplus
}
#endif

#endif
