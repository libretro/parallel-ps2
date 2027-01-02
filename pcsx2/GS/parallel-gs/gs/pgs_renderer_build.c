/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The renderer's pipelines built ahead: the variants a frame may need,
 * on threads of their own before the first frame, and a shading variant
 * a frame misses, on the variant builder while the frame draws with the
 * dynamic ubershader. See pgs_renderer.h. MSVC C89. */

#include <stdlib.h>
#include <string.h>

#include <features/features_cpu.h>
#include "pgs_renderer.h"
#include "pgs_prebuild.h"
#include "../Granite/vulkan/cmdbuf_handles.h"
#include "../Granite/util/logging.h"
#include "../Granite/util/thread_id.h"

/* A growable list of pipeline states (at load only). */
typedef struct pgs_compile_list
{
	granite_pipeline_compile *items;
	size_t count, capacity;
} pgs_compile_list;

static int pgs_compile_list_push(pgs_compile_list *list, const granite_pipeline_compile *c)
{
	if (list->count == list->capacity)
	{
		size_t n = list->capacity ? list->capacity * 2 : 64;
		granite_pipeline_compile *grown = (granite_pipeline_compile *)realloc(list->items, n * sizeof(*grown));
		if (!grown)
			return 0;
		list->items = grown;
		list->capacity = n;
	}
	list->items[list->count++] = *c;
	return 1;
}

static granite_pipeline pgs_build_one(const pgs_renderer *r, const granite_pipeline_compile *task)
{
	return task->program->shaders[GRANITE_SHADER_STAGE_COMPUTE] ?
		granite_pipeline_compile_build_compute(&r->device->pipeline_builder, task, GRANITE_COMPILE_ASYNC_THREAD) :
		granite_pipeline_compile_build_graphics(&r->device->pipeline_builder, task, GRANITE_COMPILE_ASYNC_THREAD);
}

/* --- the threads building ahead ------------------------------------------- */

static void pgs_compilation_task_join(pgs_compilation_task *task)
{
	if (task->thread)
		sthread_join(task->thread);
	task->thread = NULL;
	free(task->dealt);
	task->dealt = NULL;
	task->num_dealt = 0;
	task->joined = 1;
}

void pgs_renderer_drain_compilation_tasks(pgs_renderer *r)
{
	size_t i;
	retro_atomic_store_release_int(&r->compilation_tasks_active, 0);
	for (i = 0; i < r->num_compilation_tasks; i++)
		pgs_compilation_task_join(&r->compilation_tasks[i]);
	r->num_compilation_tasks = 0;
	r->num_small_compile_tasks = 0;
	/* What they built and nothing took is the programs' to destroy. */
	if (r->device)
		granite_device_close_pipeline_handoff(r->device);
	r->handoff_open = 0;
}

void pgs_renderer_stop_compilation_tasks(pgs_renderer *r)
{
	pgs_renderer_drain_compilation_tasks(r);
	pgs_renderer_stop_variant_builder(r);
}

void pgs_renderer_drain_compilation_tasks_nonblock(pgs_renderer *r)
{
	size_t i, left = 0;
	for (i = 0; i < r->num_compilation_tasks; i++)
	{
		/* (each stays where it is: its thread writes to it) */
		pgs_compilation_task *task = &r->compilation_tasks[i];
		if (task->joined)
			continue;
		/* The worker publishes done last: acquired, its writes are
		 * visible and its join cannot block. */
		if (retro_atomic_load_acquire_int(&task->done))
			pgs_compilation_task_join(task);
		else
			left++;
	}
	if (!left)
		r->num_compilation_tasks = 0;
	if (r->handoff_open && !r->num_compilation_tasks)
	{
		granite_device_close_pipeline_handoff(r->device);
		r->handoff_open = 0;
	}
}

static void pgs_compilation_task_entry(void *self)
{
	pgs_compilation_task *state = (pgs_compilation_task *)self;
	pgs_renderer *r = state->renderer;
	size_t k;
	/* (pipelines only, never a command buffer: index 0 shared) */
	granite_thread_index_register(0);
	sthread_setname("PGS-Compile");
	/* the small passes first, the next one not taken each time */
	while (retro_atomic_load_acquire_int(&r->compilation_tasks_active) &&
	       (k = retro_atomic_fetch_add_size(&r->small_compile_next, 1)) < state->num_small)
	{
		const granite_pipeline_compile *task = &r->small_compile_tasks[k];
		granite_pipeline built = pgs_build_one(r, task);
		if (built.pipeline != VK_NULL_HANDLE)
			granite_device_hand_over_pipeline(r->device, state->builder, task->program, task->hash, built);
		retro_atomic_fetch_add_size(&r->small_built, 1);
		retro_eventcount_notify(&r->small_built_event);
	}
	for (k = 0; k < state->num_dealt; k++)
	{
		const granite_pipeline_compile *task = &state->dealt[k];
		granite_pipeline built;
		/* (the device may be going before the threads are done) */
		if (!retro_atomic_load_acquire_int(&r->compilation_tasks_active))
			break;
		built = pgs_build_one(r, task);
		if (built.pipeline != VK_NULL_HANDLE)
			granite_device_hand_over_pipeline(r->device, state->builder, task->program, task->hash, built);
		retro_eventcount_notify(&r->small_built_event);
	}
	/* published last: the non-blocking drain joins on seeing this */
	retro_atomic_store_release_int(&state->done, 1);
	retro_eventcount_notify(&r->small_built_event);
}

/* --- shading variants built while a frame draws ----------------------------- */

static void pgs_variant_builder_entry(void *self)
{
	pgs_renderer *r = (pgs_renderer *)self;
	/* as the compile threads: pipelines only, no command buffer */
	granite_thread_index_register(0);
	sthread_setname("PGS-Variant");
	for (;;)
	{
		granite_pipeline_compile job;
		pgs_variant_built built;
		if (retro_atomic_load_acquire_int(&r->variant_stop))
			break;
		if (retro_spsc_read_avail(&r->variant_jobs) < sizeof(job))
		{
			const int key = retro_eventcount_prepare_wait(&r->variant_wake);
			if (retro_spsc_read_avail(&r->variant_jobs) >= sizeof(job) ||
			    retro_atomic_load_acquire_int(&r->variant_stop))
				retro_eventcount_cancel_wait(&r->variant_wake);
			else
				retro_eventcount_commit_wait(&r->variant_wake, key);
			continue;
		}
		retro_spsc_read(&r->variant_jobs, &job, sizeof(job));
		built.program = job.program;
		built.hash = job.hash;
		built.pipeline = granite_pipeline_compile_build_compute(&r->device->pipeline_builder, &job,
		                                                        GRANITE_COMPILE_ASYNC_THREAD);
		/* (answered built or not; room for every job asked) */
		retro_spsc_write(&r->variant_results, &built, sizeof(built));
	}
}

void pgs_renderer_start_variant_builder(pgs_renderer *r)
{
	if (r->variant_running || !r->ubershader_dynamic)
		return;
	if (!retro_spsc_init(&r->variant_jobs, PGS_VARIANT_JOBS * sizeof(granite_pipeline_compile)))
		return;
	if (!retro_spsc_init(&r->variant_results, PGS_VARIANT_JOBS * sizeof(pgs_variant_built)))
		goto fail_jobs;
	if (!retro_eventcount_init(&r->variant_wake))
		goto fail_results;
	retro_atomic_store_release_int(&r->variant_stop, 0);
	r->variant_in_flight = 0;
	r->variant_thread = sthread_create(pgs_variant_builder_entry, r);
	if (!r->variant_thread)
	{
		retro_eventcount_free(&r->variant_wake);
		goto fail_results;
	}
	r->variant_running = 1;
	return;

fail_results:
	retro_spsc_free(&r->variant_results);
fail_jobs:
	retro_spsc_free(&r->variant_jobs);
}

/* The frame's thread: what the builder finished, staged for the miss that
 * takes it. */
static void pgs_renderer_take_built_variants(pgs_renderer *r)
{
	pgs_variant_built built;
	unsigned i;
	while (retro_spsc_read_avail(&r->variant_results) >= sizeof(built))
	{
		retro_spsc_read(&r->variant_results, &built, sizeof(built));
		for (i = 0; i < r->variant_in_flight; i++)
			if (r->variant_pending[i] == built.hash)
			{
				r->variant_pending[i] = r->variant_pending[--r->variant_in_flight];
				break;
			}
		if (built.pipeline.pipeline != VK_NULL_HANDLE)
			granite_device_stage_pipeline(r->device, built.program, built.hash, built.pipeline);
		else
			r->variant_refused[PGS_VARIANT_REFUSED_WORD(built.hash)] |= PGS_VARIANT_REFUSED_BIT(built.hash);
	}
}

void pgs_renderer_stop_variant_builder(pgs_renderer *r)
{
	if (!r->variant_running)
		return;
	retro_atomic_store_release_int(&r->variant_stop, 1);
	retro_eventcount_notify(&r->variant_wake);
	sthread_join(r->variant_thread);
	r->variant_thread = NULL;
	/* what it built and nothing took is the programs' to destroy */
	pgs_renderer_take_built_variants(r);
	retro_eventcount_free(&r->variant_wake);
	retro_spsc_free(&r->variant_results);
	retro_spsc_free(&r->variant_jobs);
	r->variant_in_flight = 0;
	r->variant_running = 0;
}

/* The frame's thread, the builder running: 1 when the pipeline the state
 * bound stands for is not built (asked of the builder if it is not asked
 * yet, and with @record listed for the next session then, whether or not
 * this one gets to draw with it), or under LRPS2_TEST_PGS_DYNAMIC. */
int pgs_renderer_variant_missing(void *self, granite_cmdbuf *cmd, int record)
{
	pgs_renderer *r = (pgs_renderer *)self;
	granite_pipeline_compile job;
	unsigned i;

	pgs_renderer_take_built_variants(r);
	if (r->test_dynamic)
		return 1;
	granite_cmdbuf_extract_pipeline_state(cmd, &job);
	if (granite_program_pipelines_has(&job.program->pipelines, job.hash))
		return 0;
	if (r->variant_refused[PGS_VARIANT_REFUSED_WORD(job.hash)] & PGS_VARIANT_REFUSED_BIT(job.hash))
		return 1;
	granite_device_collect_built_pipelines(r->device);
	if (granite_program_pipelines_has(&job.program->pipelines, job.hash))
		return 0;
	for (i = 0; i < r->variant_in_flight; i++)
		if (r->variant_pending[i] == job.hash)
			break;
	if (i == r->variant_in_flight && r->variant_in_flight < PGS_VARIANT_JOBS &&
	    retro_spsc_write_avail(&r->variant_jobs) >= sizeof(job))
	{
		retro_spsc_write(&r->variant_jobs, &job, sizeof(job));
		r->variant_pending[r->variant_in_flight++] = job.hash;
		r->variants_asked++;
		retro_eventcount_notify(&r->variant_wake);
		if (record)
			granite_device_record_compute_pipeline(r->device, &job);
	}
	return 1;
}

/* --- what is built ahead ------------------------------------------------------ */

/* ascending, for the binary search below */
static int pgs_compare_hash(const void *a, const void *b)
{
	const granite_hash x = *(const granite_hash *)a;
	const granite_hash y = *(const granite_hash *)b;
	return x < y ? -1 : (x > y ? 1 : 0);
}

static int pgs_compare_program(const void *a, const void *b)
{
	const uintptr_t x = (uintptr_t)*(granite_program *const *)a;
	const uintptr_t y = (uintptr_t)*(granite_program *const *)b;
	return x < y ? -1 : (x > y ? 1 : 0);
}

/* The ubershader's variants at each rate, and the dynamic one's. */
static void pgs_enumerate_shading(pgs_renderer *r, uint32_t rate, uint32_t sampling_rate_x_log2,
	uint32_t sampling_rate_y_log2, pgs_compile_list *tasks, pgs_compile_list *small_tasks)
{
	granite_cmdbuf *cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
	granite_pipeline_compile deferred;
	pgs_ubershader_variant *variants;
	uint32_t sample_x[2], sample_y[2];
	const unsigned num_rates = rate ? 2 : 1;
	unsigned rr;

	memset(&deferred, 0, sizeof(deferred));
	granite_cmdbuf_set_program(cmd, r->ubershader_program);
	/* the native rate, which a pass that cannot super-sample drops to, and
	 * the one set */
	sample_x[0] = 0;
	sample_y[0] = 0;
	sample_x[1] = sampling_rate_x_log2;
	sample_y[1] = sampling_rate_y_log2;

	/* the variants at each rate (pgs_prebuild.c), with the subgroup size
	 * the pass asks for */
	variants = (pgs_ubershader_variant *)malloc(PGS_UBERSHADER_VARIANTS_MAX * sizeof(*variants));
	granite_cmdbuf_set_spec_constant_mask(cmd, 0xff);
	granite_cmdbuf_enable_subgroup_size_control(cmd, 1);

	for (rr = 0; variants && rr < num_rates; rr++)
	{
		const uint32_t minimum_subgroup_size_log2 = sample_x[rr] + sample_y[rr];
		uint32_t num_variants, v, c;
		if (granite_device_supports_subgroup_size_log2(r->device, 1, 6, 6, VK_SHADER_STAGE_COMPUTE_BIT))
			granite_cmdbuf_set_subgroup_size_log2(cmd, 1, 6, 6);
		else if (granite_device_supports_subgroup_size_log2(r->device, 1, (uint8_t)minimum_subgroup_size_log2, 6,
		                                                    VK_SHADER_STAGE_COMPUTE_BIT))
			granite_cmdbuf_set_subgroup_size_log2(cmd, 1, minimum_subgroup_size_log2, 6);
		else
			continue;

		num_variants = pgs_ubershader_variants(sample_x[rr], sample_y[rr], r->vram_size - 1,
		                                       pgs_renderer_can_super_sample(r), variants);
		for (v = 0; v < num_variants; v++)
		{
			for (c = 0; c < 8; c++)
				granite_cmdbuf_set_spec_constant(cmd, c, variants[v].spec[c]);
			granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
			/* (the plain variants, which nearly every draw takes, are waited for) */
			if (variants[v].small || !r->variants_on_demand)
				pgs_compile_list_push(variants[v].small ? small_tasks : tasks, &deferred);
		}

		/* The dynamic ubershader at this rate, and the native rate the
		 * pass's single-sample dispatch drops to, with the pass's subgroup
		 * size: whatever variant a pass needs draws at once. */
		if (r->ubershader_dynamic)
		{
			granite_cmdbuf_set_program(cmd, r->ubershader_dynamic);
			granite_cmdbuf_set_spec_constant_mask(cmd, PGS_DYNAMIC_SPEC_MASK);
			granite_cmdbuf_set_spec_constant(cmd, 0, sample_x[rr]);
			granite_cmdbuf_set_spec_constant(cmd, 1, sample_y[rr]);
			granite_cmdbuf_set_spec_constant(cmd, 4, r->vram_size - 1);
			granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
			pgs_compile_list_push(small_tasks, &deferred);
			if (sample_y[rr] != 0)
			{
				granite_cmdbuf_set_spec_constant(cmd, 0, 0);
				granite_cmdbuf_set_spec_constant(cmd, 1, 0);
				granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
				pgs_compile_list_push(small_tasks, &deferred);
			}
			granite_cmdbuf_set_program(cmd, r->ubershader_program);
			granite_cmdbuf_set_spec_constant_mask(cmd, 0xff);
		}
	}
	free(variants);
	granite_device_submit_discard(r->device, &cmd);
}

/* Every format's host transfer and local copy, upload and binning pass. */
static void pgs_enumerate_transfers(pgs_renderer *r, pgs_compile_list *small_tasks)
{
	granite_pipeline_compile deferred;
	granite_cmdbuf *cmd;
	uint32_t v, c, num_variants;

	memset(&deferred, 0, sizeof(deferred));
	{
		/* every format's host transfer and local copy, first pass and copy
		 * (pgs_prebuild.c); waited for, as the first frames copy */
		pgs_pipeline_variant variants[PGS_COPY_VARIANTS_MAX];
		cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
		granite_cmdbuf_set_program(cmd, r->vram_copy_program);
		num_variants = pgs_copy_variants(r->vram_size - 1, pgs_renderer_can_super_sample(r), VRAM_COPY_SOURCE_DYNAMIC,
		                                 variants);
		granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
		granite_cmdbuf_set_spec_constant_mask(cmd, 0x7f);
		for (v = 0; v < num_variants; v++)
		{
			for (c = 0; c < 7; c++)
				granite_cmdbuf_set_spec_constant(cmd, c, variants[v].spec[c]);
			granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
			pgs_compile_list_push(small_tasks, &deferred);
		}
		granite_device_submit_discard(r->device, &cmd);
	}
	{
		/* every format with its palette's, a page or all memory, both
		 * builds, with indirection or without (pgs_prebuild.c) */
		pgs_pipeline_variant variants[PGS_UPLOAD_VARIANTS_MAX];
		cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
		granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
		granite_cmdbuf_set_spec_constant_mask(cmd, 0xf);
		num_variants = pgs_upload_variants(PGS_PAGE_SIZE - 1, r->vram_size - 1, variants);
		for (v = 0; v < num_variants; v++)
		{
			granite_cmdbuf_set_program(cmd, r->upload_programs[variants[v].program]);
			for (c = 0; c < 4; c++)
				granite_cmdbuf_set_spec_constant(cmd, c, variants[v].spec[c]);
			granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
			pgs_compile_list_push(small_tasks, &deferred);
		}
		granite_device_submit_discard(r->device, &cmd);
	}
	{
		/* flat and hierarchical, native and super-sampled, every shared
		 * size, feedback or not (pgs_prebuild.c) */
		pgs_pipeline_variant variants[PGS_BINNING_VARIANTS_MAX];
		cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
		granite_cmdbuf_set_program(cmd, r->binning_program);
		granite_cmdbuf_set_spec_constant_mask(cmd, 0x1f);
		granite_cmdbuf_enable_subgroup_size_control(cmd, 1);
		num_variants = pgs_binning_variants(variants);
		for (v = 0; v < num_variants; v++)
		{
			pgs_renderer_set_binning_subgroup_config(r, cmd, variants[v].program);
			for (c = 1; c < 5; c++)
				granite_cmdbuf_set_spec_constant(cmd, c, variants[v].spec[c]);
			granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
			pgs_compile_list_push(small_tasks, &deferred);
		}
		granite_device_submit_discard(r->device, &cmd);
	}
}

/* The scanout's, which every frame draws with: drawn into the 8-bit RGBA
 * images every circuit, merge and deinterlace pass renders to - the four
 * display formats at each super-sample count the device takes, read from
 * the buffer or a promoted image; the merge's opaque, alpha-blended and
 * PMODE.ALP-blended blits (the constant dynamic); the weave. */
static void pgs_enumerate_scanout(pgs_renderer *r, pgs_compile_list *scanout_tasks)
{
	static const uint32_t psms[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S };
	static const uint32_t super_samples[] = { 1, 4, 8, 16, 32 };
	static const float no_alp[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	granite_render_pass_signature sig;
	granite_render_pass_info ops;
	const granite_cached_render_pass *pass;
	granite_pipeline_compile deferred;
	granite_cmdbuf *cmd;
	uint32_t max_super_samples;
	unsigned promoted, s, f;

	memset(&sig, 0, sizeof(sig));
	sig.formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
	sig.samples[0] = VK_SAMPLE_COUNT_1_BIT;
	sig.num_color = 1;
	pass = granite_device_recreate_render_pass(r->device, &sig, NULL);
	/* the passes the scanout begins: storing, and clearing first */
	memset(&ops, 0, sizeof(ops));
	ops.store_attachments = 1u << 0;
	granite_device_recreate_render_pass(r->device, &sig, &ops);
	ops.clear_attachments = 1u << 0;
	granite_device_recreate_render_pass(r->device, &sig, &ops);
	if (!pass)
		return;

	max_super_samples = pgs_renderer_can_super_sample(r) ? pgs_renderer_max_super_sampling(r) : 1u;
	cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
	memset(&deferred, 0, sizeof(deferred));

	for (promoted = 0; promoted < 2; promoted++)
		for (s = 0; s < 5 && super_samples[s] <= max_super_samples; s++)
			for (f = 0; f < 4; f++)
			{
				granite_cmdbuf_set_opaque_sprite_state(cmd);
				granite_cmdbuf_set_program(cmd, r->sample_quad[promoted]);
				granite_cmdbuf_set_spec_constant_mask(cmd, 0x7);
				granite_cmdbuf_set_spec_constant(cmd, 0, psms[f]);
				granite_cmdbuf_set_spec_constant(cmd, 1, r->vram_size - 1);
				granite_cmdbuf_set_spec_constant(cmd, 2, super_samples[s]);
				granite_cmdbuf_extract_graphics_pipeline_state(cmd, &deferred, pass);
				pgs_compile_list_push(scanout_tasks, &deferred);
			}

	/* (and PS1 mode's movie format, one pipeline at any scale) */
	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	granite_cmdbuf_set_opaque_sprite_state(cmd);
	granite_cmdbuf_set_program(cmd, r->sample_quad_gpu24);
	granite_cmdbuf_extract_graphics_pipeline_state(cmd, &deferred, pass);
	pgs_compile_list_push(scanout_tasks, &deferred);

	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	granite_cmdbuf_set_opaque_sprite_state(cmd);
	granite_cmdbuf_set_program(cmd, r->blit_quad);
	granite_cmdbuf_extract_graphics_pipeline_state(cmd, &deferred, pass);
	pgs_compile_list_push(scanout_tasks, &deferred);
	granite_cmdbuf_set_blend_enable(cmd, 1);
	granite_cmdbuf_set_blend_op(cmd, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD);
	granite_cmdbuf_set_blend_factors(cmd, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE,
	                                 VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ZERO);
	granite_cmdbuf_extract_graphics_pipeline_state(cmd, &deferred, pass);
	pgs_compile_list_push(scanout_tasks, &deferred);
	granite_cmdbuf_set_blend_factors(cmd, VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE,
	                                 VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_ZERO);
	granite_cmdbuf_set_dynamic_blend_constants(cmd, no_alp);
	granite_cmdbuf_extract_graphics_pipeline_state(cmd, &deferred, pass);
	pgs_compile_list_push(scanout_tasks, &deferred);

	granite_cmdbuf_set_opaque_sprite_state(cmd);
	granite_cmdbuf_set_program(cmd, r->weave_quad);
	granite_cmdbuf_extract_graphics_pipeline_state(cmd, &deferred, pass);
	pgs_compile_list_push(scanout_tasks, &deferred);
	granite_device_submit_discard(r->device, &cmd);

	if (r->upscaler_programs[0])
	{
		granite_pipeline_compile upscaler[PGS_UPSCALER_IMAGES];
		pgs_renderer_upscaler_pipelines(r, upscaler);
		for (s = 0; s < PGS_UPSCALER_IMAGES; s++)
			pgs_compile_list_push(scanout_tasks, &upscaler[s]);
	}
}

/* The small passes every frame dispatches, each with all the state it is
 * dispatched with: triangle setup at each rate with or without a texture
 * array, field render and super-sampled copies; the qword clears; the
 * single-sample heuristic; CLUT writes; texture analysis; EXTWRITE. */
static void pgs_enumerate_small(pgs_renderer *r, uint32_t rate, uint32_t sampling_rate_x_log2,
	uint32_t sampling_rate_y_log2, pgs_compile_list *small_tasks)
{
	static const uint8_t arrays[5][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 1, 0, 1 }, { 1, 1, 1 } };
	granite_cmdbuf *cmd = granite_device_request_command_buffer(r->device, GRANITE_QUEUE_GRAPHICS);
	granite_pipeline_compile deferred;
	uint32_t rates[2][2];
	unsigned rr, a;
	uint32_t workgroup;

	memset(&deferred, 0, sizeof(deferred));
	rates[0][0] = 0;
	rates[0][1] = 0;
	rates[1][0] = sampling_rate_x_log2;
	rates[1][1] = sampling_rate_y_log2;

	granite_cmdbuf_enable_subgroup_size_control(cmd, 0);
	granite_cmdbuf_set_program(cmd, r->triangle_setup_program);
	granite_cmdbuf_set_spec_constant_mask(cmd, 0x1f);
	for (rr = 0; rr < (rate ? 2u : 1u); rr++)
		for (a = 0; a < 5; a++)
		{
			granite_cmdbuf_set_spec_constant(cmd, 0, rates[rr][0]);
			granite_cmdbuf_set_spec_constant(cmd, 1, rates[rr][1]);
			granite_cmdbuf_set_spec_constant(cmd, 2, arrays[a][0]);
			granite_cmdbuf_set_spec_constant(cmd, 3, arrays[a][1]);
			granite_cmdbuf_set_spec_constant(cmd, 4, arrays[a][2]);
			granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
			pgs_compile_list_push(small_tasks, &deferred);
		}

	granite_cmdbuf_set_spec_constant_mask(cmd, 0);
	if (r->use_bda)
	{
		granite_cmdbuf_set_program(cmd, r->shaders.qword_clear);
		granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
		pgs_compile_list_push(small_tasks, &deferred);
	}
	if (r->sampler_feedback_program)
	{
		granite_cmdbuf_set_program(cmd, r->sampler_feedback_program);
		granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
		pgs_compile_list_push(small_tasks, &deferred);
	}

	granite_cmdbuf_set_spec_constant_mask(cmd, 1);
	granite_cmdbuf_set_program(cmd, r->single_sample_program);
	workgroup = r->device->gpu_props.limits.maxComputeWorkGroupSize[0];
	granite_cmdbuf_set_spec_constant(cmd, 0, workgroup < 512u ? workgroup : 512u);
	granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
	pgs_compile_list_push(small_tasks, &deferred);
	granite_cmdbuf_set_program(cmd, r->clut_write_program);
	granite_cmdbuf_set_spec_constant(cmd, 0, r->vram_size - 1);
	granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
	pgs_compile_list_push(small_tasks, &deferred);

	if (r->rr5_mirror_program)
	{
		granite_cmdbuf_set_spec_constant_mask(cmd, 0);
		granite_cmdbuf_set_program(cmd, r->rr5_mirror_program);
		granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
		pgs_compile_list_push(small_tasks, &deferred);
	}

	granite_cmdbuf_set_spec_constant_mask(cmd, 3);
	granite_cmdbuf_set_program(cmd, r->shaders.extwrite);
	granite_cmdbuf_set_spec_constant(cmd, 0, r->vram_size - 1);
	granite_cmdbuf_set_spec_constant(cmd, 1, (uint32_t)pgs_renderer_can_super_sample(r));
	granite_cmdbuf_extract_pipeline_state(cmd, &deferred);
	pgs_compile_list_push(small_tasks, &deferred);
	granite_device_submit_discard(r->device, &cmd);
}

/* The ordered grids a temporal upscaler's frames are drawn on, x | y << 4
 * (PGSFrontendUpscaler.c: 2 and 4 rows and columns, a field's with twice
 * the rows, up to 16 samples) */
static const uint32_t pgs_upscaler_rates[4] = { 0x10, 0x11, 0x21, 0x22 };

/* @small from @start on: what frames at @rate draw with */
static void pgs_renderer_list_rate(pgs_renderer *r, uint32_t rate, const pgs_compile_list *small_tasks, size_t start)
{
	size_t i;
	if (r->num_rate_pipelines + small_tasks->count - start > r->rate_pipelines_capacity)
	{
		const size_t n = (r->num_rate_pipelines + small_tasks->count - start) * 2;
		pgs_rate_pipeline *grown = (pgs_rate_pipeline *)realloc(r->rate_pipelines, n * sizeof(*grown));
		if (!grown)
			return;
		r->rate_pipelines = grown;
		r->rate_pipelines_capacity = n;
	}
	for (i = start; i < small_tasks->count; i++)
	{
		pgs_rate_pipeline *p = &r->rate_pipelines[r->num_rate_pipelines++];
		p->rate = rate;
		p->program = small_tasks->items[i].program;
		p->hash = small_tasks->items[i].hash;
	}
}

int pgs_renderer_prepare_sampling_rate(pgs_renderer *r, uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2)
{
	const uint32_t rate = sampling_rate_x_log2 | (sampling_rate_y_log2 << 4);
	size_t i;
	int listed = 0;

	/* (nothing is built ahead yet: init's; the native rate's are what
	 * init waited for) */
	if (r->prebuilt_sampling_rate == UINT32_MAX || !rate)
		return 1;
	pgs_renderer_drain_compilation_tasks_nonblock(r);
	if (r->handoff_open)
		granite_device_collect_built_pipelines(r->device);

	for (i = 0; i < r->num_rate_pipelines; i++)
	{
		const pgs_rate_pipeline *p = &r->rate_pipelines[i];
		if (p->rate != rate)
			continue;
		listed = 1;
		/* (with the builders done, one missing is one that cannot be
		 * built: a D3D12 variant the bank has not got) */
		if (r->num_compilation_tasks && !granite_program_pipelines_has(&p->program->pipelines, p->hash))
			return 0;
	}
	if (listed)
		return 1;

	/* A rate nothing is being built for. The builders stop after the one
	 * each is at, and start again on this rate once all have. */
	if (r->num_compilation_tasks)
	{
		retro_atomic_store_release_int(&r->compilation_tasks_active, 0);
		return 0;
	}
	pgs_renderer_kick_compilation_tasks(r, NULL, sampling_rate_x_log2, sampling_rate_y_log2);
	/* (no thread could be started: nothing to wait for) */
	return r->num_compilation_tasks == 0;
}

void pgs_renderer_wait_sampling_rate(pgs_renderer *r, uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2)
{
	for (;;)
	{
		const int key = retro_eventcount_prepare_wait(&r->small_built_event);
		if (pgs_renderer_prepare_sampling_rate(r, sampling_rate_x_log2, sampling_rate_y_log2))
		{
			retro_eventcount_cancel_wait(&r->small_built_event);
			return;
		}
		retro_eventcount_commit_wait(&r->small_built_event, key);
	}
}

void pgs_renderer_kick_compilation_tasks(pgs_renderer *r, const pgs_renderer_options *options,
	uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2)
{
	const uint32_t rate = sampling_rate_x_log2 | (sampling_rate_y_log2 << 4);
	const granite_compute_pipeline_record *prebuild = options ? options->prebuild : NULL;
	const granite_graphics_pipeline_record *prebuild_graphics = options ? options->prebuild_graphics : NULL;
	const unsigned num_prebuild = options ? options->num_prebuild : 0;
	const unsigned num_prebuild_graphics = options ? options->num_prebuild_graphics : 0;
	pgs_compile_list tasks, small_tasks, ordered, scanout_tasks, upscaler_tasks;
	granite_hash *first = NULL;
	size_t num_first = 0, i, num_small, num_tasks, num_dealt, target_threads, t;

	/* what the builders have not reached yet is enumerated again below */
	pgs_renderer_drain_compilation_tasks(r);
	r->prebuilt_sampling_rate = rate;
	r->num_rate_pipelines = 0;

	memset(&tasks, 0, sizeof(tasks));
	memset(&small_tasks, 0, sizeof(small_tasks));
	memset(&ordered, 0, sizeof(ordered));
	memset(&scanout_tasks, 0, sizeof(scanout_tasks));
	memset(&upscaler_tasks, 0, sizeof(upscaler_tasks));
	retro_atomic_store_release_int(&r->compilation_tasks_active, 1);

	/* every potential variant, early; what every frame dispatches (the
	 * binning passes and the small ones) built before the first, the
	 * caller waiting for them */
	pgs_enumerate_shading(r, rate, sampling_rate_x_log2, sampling_rate_y_log2, &tasks, &small_tasks);
	pgs_enumerate_transfers(r, &small_tasks);

	/* The pipelines recorded before go first, so what was in use is built
	 * before the variants that may never be; the enumeration then skips
	 * them. A record whose program is gone or whose state no longer hashes
	 * to its key is left out. (The list has no duplicates.) The render
	 * passes of the graphics ones are made again here, before any thread
	 * is handed one. */
	if (num_prebuild + num_prebuild_graphics)
		first = (granite_hash *)malloc((num_prebuild + num_prebuild_graphics) * sizeof(*first));
	for (i = 0; first && i < num_prebuild; i++)
	{
		granite_pipeline_compile compile;
		if (!granite_device_resolve_compute_pipeline_record(r->device, &prebuild[i], &compile))
			continue;
		/* A copy between two formats the last session drew is built with
		 * the small passes, before the device is handed over, as its
		 * first frames may copy so too. */
		if (compile.program == r->vram_copy_program)
		{
			size_t j;
			for (j = 0; j < small_tasks.count && small_tasks.items[j].hash != compile.hash; j++)
				;
			if (j == small_tasks.count)
				pgs_compile_list_push(&small_tasks, &compile);
		}
		else
			pgs_compile_list_push(&ordered, &compile);
		first[num_first++] = compile.hash;
	}
	for (i = 0; first && i < num_prebuild_graphics; i++)
	{
		granite_pipeline_compile compile;
		if (!granite_device_resolve_graphics_pipeline_record(r->device, &prebuild_graphics[i], &compile))
			continue;
		pgs_compile_list_push(&ordered, &compile);
		first[num_first++] = compile.hash;
	}

	/* built with the small passes, before the device is handed over */
	pgs_enumerate_scanout(r, &scanout_tasks);
	pgs_enumerate_small(r, rate, sampling_rate_x_log2, sampling_rate_y_log2, &small_tasks);
	pgs_renderer_list_rate(r, rate, &small_tasks, 0);

	/* The upscaler's rates change with the game's video mode and the
	 * frontend's menu: what frames at each draw with, built after the
	 * recorded ones and not waited for. */
	if (r->upscaler_programs[0])
	{
		const uint32_t most = pgs_renderer_max_super_sampling(r) < 16 ? pgs_renderer_max_super_sampling(r) : 16;
		pgs_compile_list others;
		memset(&others, 0, sizeof(others));
		for (i = 0; i < sizeof(pgs_upscaler_rates) / sizeof(pgs_upscaler_rates[0]); i++)
		{
			const uint32_t x = pgs_upscaler_rates[i] & 15u, y = pgs_upscaler_rates[i] >> 4;
			const size_t start = upscaler_tasks.count;
			if (pgs_upscaler_rates[i] == rate || (1u << (x + y)) > most)
				continue;
			others.count = 0;
			pgs_enumerate_shading(r, pgs_upscaler_rates[i], x, y, &others, &upscaler_tasks);
			pgs_enumerate_small(r, pgs_upscaler_rates[i], x, y, &upscaler_tasks);
			pgs_renderer_list_rate(r, pgs_upscaler_rates[i], &upscaler_tasks, start);
		}
		free(others.items);
	}

	if (num_first)
		qsort(first, num_first, sizeof(*first), pgs_compare_hash);
	/* (each rate's hold the native one's: once each) */
	for (i = 0; i < upscaler_tasks.count; i++)
	{
		const granite_pipeline_compile *task = &upscaler_tasks.items[i];
		size_t k;
		if ((num_first && bsearch(&task->hash, first, num_first, sizeof(*first), pgs_compare_hash)) ||
		    granite_program_pipelines_has(&task->program->pipelines, task->hash))
			continue;
		for (k = 0; k < small_tasks.count && small_tasks.items[k].hash != task->hash; k++)
			;
		if (k < small_tasks.count)
			continue;
		for (k = 0; k < i && upscaler_tasks.items[k].hash != task->hash; k++)
			;
		if (k == i)
			pgs_compile_list_push(&ordered, task);
	}
	for (i = 0; i < tasks.count; i++)
		if ((!num_first || !bsearch(&tasks.items[i].hash, first, num_first, sizeof(*first), pgs_compare_hash)) &&
		    !granite_program_pipelines_has(&tasks.items[i].program->pipelines, tasks.items[i].hash))
			pgs_compile_list_push(&ordered, &tasks.items[i]);
	free(first);
	{
		pgs_compile_list swap = tasks;
		tasks = ordered;
		ordered = swap;
	}
	{
		/* (the small ones ahead of all, so each thread starts on them) */
		size_t n = 0;
		for (i = 0; i < small_tasks.count; i++)
			if (!granite_program_pipelines_has(&small_tasks.items[i].program->pipelines, small_tasks.items[i].hash))
				small_tasks.items[n++] = small_tasks.items[i];
		small_tasks.count = n;
		/* The scanout's with them: the first vsync draws with them. A
		 * record of one is built here, not again with the records. */
		for (i = 0; i < scanout_tasks.count; i++)
		{
			size_t k;
			if (granite_program_pipelines_has(&scanout_tasks.items[i].program->pipelines, scanout_tasks.items[i].hash))
				continue;
			pgs_compile_list_push(&small_tasks, &scanout_tasks.items[i]);
			for (k = 0; k < tasks.count; k++)
				if (tasks.items[k].hash == scanout_tasks.items[i].hash)
				{
					memmove(tasks.items + k, tasks.items + k + 1, (tasks.count - k - 1) * sizeof(*tasks.items));
					tasks.count--;
					break;
				}
		}
		/* tasks = small_tasks then the rest */
		ordered.count = 0;
		for (i = 0; i < small_tasks.count; i++)
			pgs_compile_list_push(&ordered, &small_tasks.items[i]);
		for (i = 0; i < tasks.count; i++)
			pgs_compile_list_push(&ordered, &tasks.items[i]);
		{
			pgs_compile_list swap = tasks;
			tasks = ordered;
			ordered = swap;
		}
	}
	num_small = small_tasks.count;
	retro_atomic_store_release_size(&r->small_built, 0);

	{
		/* Each program's room for what is built for it: grouped by
		 * program, then each group's count reserved. (At load: what this
		 * allocates is the room.) */
		granite_program **programs = (granite_program **)malloc((tasks.count ? tasks.count : 1) * sizeof(*programs));
		size_t run;
		if (programs)
		{
			for (i = 0; i < tasks.count; i++)
				programs[i] = tasks.items[i].program;
			qsort(programs, tasks.count, sizeof(*programs), pgs_compare_program);
			for (i = 0; i < tasks.count; i += run)
			{
				for (run = 1; i + run < tasks.count && programs[i + run] == programs[i]; run++)
					;
				granite_program_pipelines_reserve(&programs[i]->pipelines, run);
			}
			free(programs);
		}
	}

	num_tasks = tasks.count;
	target_threads = (cpu_features_get_core_amount() + 1) / 2;
	if (target_threads == 0)
		target_threads = 1;

	/* The small passes are taken by whichever thread gets to the next one
	 * first; the rest are dealt in turn. */
	free(r->small_compile_tasks);
	r->small_compile_tasks = (granite_pipeline_compile *)malloc((num_small ? num_small : 1) *
	                                                           sizeof(granite_pipeline_compile));
	if (r->small_compile_tasks)
		memcpy(r->small_compile_tasks, tasks.items, num_small * sizeof(granite_pipeline_compile));
	r->num_small_compile_tasks = r->small_compile_tasks ? num_small : 0;
	retro_atomic_store_release_size(&r->small_compile_next, 0);
	num_dealt = num_tasks - num_small;

	/* Each thread hands over through a queue of its own, as long as the
	 * jobs it may build (any small one, and those it is dealt); without
	 * the queues nothing is built ahead. */
	{
		size_t *jobs = (size_t *)malloc(target_threads * sizeof(size_t));
		r->handoff_open = 0;
		if (jobs && r->small_compile_tasks)
		{
			for (t = 0; t < target_threads; t++)
				jobs[t] = num_small + (num_dealt + target_threads - 1 - t) / target_threads;
			r->handoff_open = granite_device_open_pipeline_handoff(r->device, (unsigned)target_threads, jobs);
		}
		free(jobs);
		if (!r->handoff_open)
			goto done;
	}

	free(r->compilation_tasks);
	r->compilation_tasks = (pgs_compilation_task *)calloc(target_threads, sizeof(pgs_compilation_task));
	r->num_compilation_tasks = 0;
	for (t = 0; r->compilation_tasks && t < target_threads; t++)
	{
		/* dealt in turn, so every thread starts on the recorded ones */
		pgs_compilation_task *task = &r->compilation_tasks[r->num_compilation_tasks];
		size_t k, n = 0;
		task->renderer = r;
		task->builder = (unsigned)t;
		task->num_small = num_small;
		retro_atomic_int_init(&task->done, 0);
		task->dealt = (granite_pipeline_compile *)malloc((num_dealt / target_threads + 1) *
		                                                 sizeof(granite_pipeline_compile));
		for (k = num_small + t; task->dealt && k < num_tasks; k += target_threads)
			task->dealt[n++] = tasks.items[k];
		task->num_dealt = n;
		r->num_compilation_tasks++;
	}
	/* (started once the array no longer moves: each thread holds its task) */
	for (t = 0; t < r->num_compilation_tasks; t++)
	{
		pgs_compilation_task *task = &r->compilation_tasks[t];
		task->thread = sthread_create(pgs_compilation_task_entry, task);
		/* (no thread: the task is finished as it stands, its builds left
		 * to the frame) */
		if (!task->thread)
			retro_atomic_store_release_int(&task->done, 1);
	}

	/* (the frames go on at the rate they are drawn at) */
	if (!options)
		goto done;

	/* The small passes before any frame dispatches one: this thread builds
	 * them too while it waits, into their programs' staged sets (it is the
	 * recording thread), then waits only for those others still build. */
	{
		size_t k;
		while ((k = retro_atomic_fetch_add_size(&r->small_compile_next, 1)) < num_small)
		{
			const granite_pipeline_compile *task = &r->small_compile_tasks[k];
			granite_pipeline built = pgs_build_one(r, task);
			/* (staged as a builder's are, so the first use takes it and
			 * records it for the next session as before) */
			if (built.pipeline != VK_NULL_HANDLE)
				granite_device_stage_pipeline(r->device, task->program, task->hash, built);
			retro_atomic_fetch_add_size(&r->small_built, 1);
		}
	}
	while (retro_atomic_load_acquire_size(&r->small_built) < num_small)
	{
		const int key = retro_eventcount_prepare_wait(&r->small_built_event);
		if (retro_atomic_load_acquire_size(&r->small_built) >= num_small)
		{
			retro_eventcount_cancel_wait(&r->small_built_event);
			break;
		}
		retro_eventcount_commit_wait(&r->small_built_event, key);
	}

done:
	free(tasks.items);
	free(small_tasks.items);
	free(ordered.items);
	free(scanout_tasks.items);
	free(upscaler_tasks.items);
}
