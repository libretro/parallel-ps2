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


#include <string.h>

#include "pipeline_compile.h"
#include "pipeline_hash.h"
#include "program_pipelines.h"
#include "../util/logging.h"

void granite_pipeline_compile_hash_compute(granite_pipeline_compile *compile)
{
	const granite_static_state *s = &compile->static_state;
	compile->hash = granite_compute_pipeline_hash(
		compile->program->hash, compile->layout->hash,
		compile->layout->layout.combined_spec_constant_mask & compile->potential_static_state.spec_constant_mask,
		compile->potential_static_state.spec_constants, s->state.subgroup_control_size,
		s->state.subgroup_minimum_size_log2, s->state.subgroup_maximum_size_log2, s->state.subgroup_full_group,
		compile->subgroup_size_tag);
}

void granite_pipeline_compile_hash_graphics(granite_pipeline_compile *compile)
{
	const granite_static_state *s = &compile->static_state;
	compile->hash = granite_graphics_pipeline_hash(
		compile->compatible_render_pass->hash, compile->program->hash, compile->layout->hash, s->words,
		sizeof(s->words), s->state.blend_enable, s->state.dynamic_blend_constants, s->state.src_color_blend,
		s->state.src_alpha_blend, s->state.dst_color_blend, s->state.dst_alpha_blend,
		compile->potential_static_state.blend_constants,
		compile->layout->layout.combined_spec_constant_mask & compile->potential_static_state.spec_constant_mask,
		compile->potential_static_state.spec_constants);
}

granite_pipeline granite_pipeline_compile_build_compute(const granite_pipeline_builder *builder,
	const granite_pipeline_compile *compile, int mode)
{
	const granite_static_state *s = &compile->static_state;
	granite_compute_pipeline_desc desc;
	granite_pipeline none;
	memset(&none, 0, sizeof(none));

	if (mode == GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED && !builder->can_fail_on_compile)
		return none;
	if (!granite_compute_pipeline_desc_init(
		    &desc, compile->layout->pipeline_layout.layout,
		    compile->program->shaders[GRANITE_SHADER_STAGE_COMPUTE]->module,
		    compile->layout->layout.combined_spec_constant_mask & compile->potential_static_state.spec_constant_mask,
		    compile->potential_static_state.spec_constants, &builder->caps, s->state.subgroup_control_size,
		    s->state.subgroup_full_group, s->state.subgroup_minimum_size_log2, s->state.subgroup_maximum_size_log2,
		    mode == GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED))
	{
		pgs_log(3, "Subgroup size configuration not supported.\n");
		return none;
	}
	/* Built ahead: the caller's to hand over, nothing holds it yet. */
	return granite_pipeline_create(builder->table, builder->device, compile->cache, 0, &desc.info, 0,
	                               mode == GRANITE_COMPILE_ASYNC_THREAD ? NULL : &compile->program->pipelines,
	                               compile->hash);
}

granite_pipeline granite_pipeline_compile_build_graphics(const granite_pipeline_builder *builder,
	const granite_pipeline_compile *compile, int mode)
{
	const granite_static_state *s = &compile->static_state;
	const granite_combined_layout *resource_layout = &compile->layout->layout;
	granite_graphics_pipeline_state state;
	granite_graphics_pipeline_desc desc;
	granite_pipeline none;
	unsigned i;
	memset(&none, 0, sizeof(none));

	if (mode == GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED && !builder->can_fail_on_compile)
		return none;

	state.layout = compile->layout->pipeline_layout.layout;
	state.render_pass = compile->compatible_render_pass->render_pass;
	state.num_color_attachments = compile->compatible_render_pass->signature.num_color;
	state.sample_count = compile->compatible_render_pass->samples;
	state.render_target_mask = resource_layout->render_target_mask;
	for (i = 0; i < GRANITE_NUM_SHADER_STAGES; i++)
	{
		const granite_shader *shader = compile->program->shaders[i];
		state.modules[i] = shader ? shader->module : VK_NULL_HANDLE;
		state.stage_spec_masks[i] = resource_layout->spec_constant_mask[i];
	}
	state.spec_mask = compile->potential_static_state.spec_constant_mask;
	state.spec_constants = compile->potential_static_state.spec_constants;
	state.write_mask = s->state.write_mask;
	state.blend_enable = s->state.blend_enable;
	state.dynamic_blend_constants = s->state.dynamic_blend_constants;
	state.src_color_blend = s->state.src_color_blend;
	state.dst_color_blend = s->state.dst_color_blend;
	state.color_blend_op = s->state.color_blend_op;
	state.src_alpha_blend = s->state.src_alpha_blend;
	state.dst_alpha_blend = s->state.dst_alpha_blend;
	state.alpha_blend_op = s->state.alpha_blend_op;
	state.blend_constants = compile->potential_static_state.blend_constants;
	state.fail_on_compile_required = mode == GRANITE_COMPILE_FAIL_ON_COMPILE_REQUIRED;

	granite_graphics_pipeline_desc_init(&desc, &state);
	/* Built ahead: the caller's to hand over, nothing holds it yet. */
	return granite_pipeline_create(builder->table, builder->device, compile->cache, 1, &desc.info, desc.dynamic_mask,
	                               mode == GRANITE_COMPILE_ASYNC_THREAD ? NULL : &compile->program->pipelines,
	                               compile->hash);
}
