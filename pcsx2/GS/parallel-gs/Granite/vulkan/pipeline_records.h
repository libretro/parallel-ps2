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

#ifndef GRANITE_PIPELINE_RECORDS_H
#define GRANITE_PIPELINE_RECORDS_H

#ifdef __cplusplus
#include "vulkan_headers.hpp"
#else
#include "../../../Renderers/Vulkan/VKLoader.h"
#endif
#include "program_pipelines.h"
#include "pipeline_hash.h"

/* The pipelines a device built on a miss, kept for the next device to
 * build ahead, and the queues pipelines built ahead go through to the
 * recording thread (pipeline_records.c). The records' layouts are what
 * the pipeline list on disk holds: they do not change. */

#define GRANITE_RECORD_ATTACHMENTS 8

/* What a compatible render pass is made from: its attachments' formats
 * and sample counts. */
typedef struct granite_render_pass_signature
{
	uint32_t formats[GRANITE_RECORD_ATTACHMENTS];
	uint32_t samples[GRANITE_RECORD_ATTACHMENTS];
	uint32_t num_color;
} granite_render_pass_signature;

/* A compute pipeline as it is made, without the driver: the program by
 * its hash, the state words, the specialisation constants and the
 * subgroup tag. */
typedef struct granite_compute_pipeline_record
{
	uint64_t program_hash;
	uint64_t pipeline_hash;
	uint32_t static_words[3];
	uint32_t spec_constants[GRANITE_NUM_USER_SPEC_CONSTANTS];
	uint32_t spec_masks; /* the specialisation constant mask */
	uint32_t subgroup_size_tag;
} granite_compute_pipeline_record;

/* A graphics pipeline the same way, with its compatible render pass by
 * its key and by what it is made from, and its blend constants. */
typedef struct granite_graphics_pipeline_record
{
	uint64_t program_hash;
	uint64_t pipeline_hash;
	uint64_t render_pass_hash;
	uint32_t static_words[3];
	uint32_t spec_constants[GRANITE_NUM_USER_SPEC_CONSTANTS];
	uint32_t spec_masks; /* the specialisation constant mask */
	uint32_t subgroup_size_tag;
	uint32_t blend_constants[4]; /* the floats' bits */
	granite_render_pass_signature pass;
} granite_graphics_pipeline_record;

#define GRANITE_COMPUTE_PIPELINE_RECORDS 4096
#define GRANITE_GRAPHICS_PIPELINE_RECORDS 1024

/* The records: room for GRANITE_*_PIPELINE_RECORDS of each, a slot
 * claimed with one atomic add, so any thread may record. */
typedef struct granite_pipeline_records granite_pipeline_records;

/* A pipeline built ahead, on its way to its program. */
typedef struct granite_built_pipeline
{
	void *program;
	uint64_t hash;
	granite_pipeline pipeline;
} granite_built_pipeline;

/* The queues: one per builder, as long as the jobs it may build, so
 * nothing locks and nothing is dropped. */
typedef struct granite_pipeline_handoff
{
	struct retro_spsc *queues;
	unsigned count;
} granite_pipeline_handoff;

/* What collecting does with each pipeline handed over. */
typedef void (*granite_stage_pipeline_fn)(void *program, uint64_t hash, granite_pipeline pipeline, void *user);

#ifdef __cplusplus
extern "C" {
#endif

/* NULL when out of memory (then nothing is recorded). */
granite_pipeline_records *granite_pipeline_records_create(void);
void granite_pipeline_records_free(granite_pipeline_records *records);

/* Any thread: kept if there is room. */
void granite_pipeline_records_add_compute(granite_pipeline_records *records,
	const granite_compute_pipeline_record *record);
void granite_pipeline_records_add_graphics(granite_pipeline_records *records,
	const granite_graphics_pipeline_record *record);

/* The records so far; only while no thread records any. */
unsigned granite_pipeline_records_compute(const granite_pipeline_records *records,
	const granite_compute_pipeline_record **out);
unsigned granite_pipeline_records_graphics(const granite_pipeline_records *records,
	const granite_graphics_pipeline_record **out);

/* The recording thread, before the builders start: a queue for each of
 * @num_builders with room for @jobs[i] pipelines (closed first if open).
 * 0 when out of memory. */
int granite_pipeline_handoff_open(granite_pipeline_handoff *handoff, unsigned num_builders, const size_t *jobs,
	granite_stage_pipeline_fn stage, void *user);

/* Builder @builder only: @pipeline for @program, or destroyed when its
 * queue is full or there is none. */
void granite_pipeline_handoff_give(granite_pipeline_handoff *handoff, unsigned builder, void *program, uint64_t hash,
	granite_pipeline pipeline, VkDevice device, const struct VulkanDeviceTable *table);

/* The recording thread: each pipeline handed over so far to @stage. */
void granite_pipeline_handoff_collect(granite_pipeline_handoff *handoff, granite_stage_pipeline_fn stage, void *user);

/* The recording thread, the builders joined: the rest collected, the
 * queues freed. */
void granite_pipeline_handoff_close(granite_pipeline_handoff *handoff, granite_stage_pipeline_fn stage, void *user);

#ifdef __cplusplus
}
#endif

#endif
