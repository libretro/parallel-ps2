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

/* Pipeline records and the handoff (pipeline_records.h). */

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_spsc.h>

#include "pipeline_records.h"

struct granite_pipeline_records
{
	granite_compute_pipeline_record compute[GRANITE_COMPUTE_PIPELINE_RECORDS];
	granite_graphics_pipeline_record graphics[GRANITE_GRAPHICS_PIPELINE_RECORDS];
	/* slots taken, and records written: a record counts once written */
	retro_atomic_int_t compute_claimed;
	retro_atomic_int_t compute_written;
	retro_atomic_int_t graphics_claimed;
	retro_atomic_int_t graphics_written;
};

granite_pipeline_records *granite_pipeline_records_create(void)
{
	granite_pipeline_records *records = (granite_pipeline_records *)calloc(1, sizeof(*records));
	if (!records)
		return NULL;
	retro_atomic_int_init(&records->compute_claimed, 0);
	retro_atomic_int_init(&records->compute_written, 0);
	retro_atomic_int_init(&records->graphics_claimed, 0);
	retro_atomic_int_init(&records->graphics_written, 0);
	return records;
}

void granite_pipeline_records_free(granite_pipeline_records *records)
{
	free(records);
}

void granite_pipeline_records_add_compute(granite_pipeline_records *records,
	const granite_compute_pipeline_record *record)
{
	unsigned slot;
	if (!records)
		return;
	slot = (unsigned)retro_atomic_fetch_add_int(&records->compute_claimed, 1);
	if (slot >= GRANITE_COMPUTE_PIPELINE_RECORDS)
		return;
	records->compute[slot] = *record;
	retro_atomic_fetch_add_int(&records->compute_written, 1);
}

void granite_pipeline_records_add_graphics(granite_pipeline_records *records,
	const granite_graphics_pipeline_record *record)
{
	unsigned slot;
	if (!records)
		return;
	slot = (unsigned)retro_atomic_fetch_add_int(&records->graphics_claimed, 1);
	if (slot >= GRANITE_GRAPHICS_PIPELINE_RECORDS)
		return;
	records->graphics[slot] = *record;
	retro_atomic_fetch_add_int(&records->graphics_written, 1);
}

unsigned granite_pipeline_records_compute(const granite_pipeline_records *records,
	const granite_compute_pipeline_record **out)
{
	unsigned n;
	if (!records)
	{
		*out = NULL;
		return 0;
	}
	*out = records->compute;
	n = (unsigned)retro_atomic_load_acquire_int((retro_atomic_int_t *)&records->compute_written);
	return n < GRANITE_COMPUTE_PIPELINE_RECORDS ? n : GRANITE_COMPUTE_PIPELINE_RECORDS;
}

unsigned granite_pipeline_records_graphics(const granite_pipeline_records *records,
	const granite_graphics_pipeline_record **out)
{
	unsigned n;
	if (!records)
	{
		*out = NULL;
		return 0;
	}
	*out = records->graphics;
	n = (unsigned)retro_atomic_load_acquire_int((retro_atomic_int_t *)&records->graphics_written);
	return n < GRANITE_GRAPHICS_PIPELINE_RECORDS ? n : GRANITE_GRAPHICS_PIPELINE_RECORDS;
}

int granite_pipeline_handoff_open(granite_pipeline_handoff *handoff, unsigned num_builders, const size_t *jobs,
	granite_stage_pipeline_fn stage, void *user)
{
	unsigned i;
	granite_pipeline_handoff_close(handoff, stage, user);
	if (!num_builders)
		return 1;
	handoff->queues = (struct retro_spsc *)calloc(num_builders, sizeof(*handoff->queues));
	if (!handoff->queues)
		return 0;
	for (i = 0; i < num_builders; i++)
	{
		if (!retro_spsc_init(&handoff->queues[i], (jobs[i] ? jobs[i] : 1) * sizeof(granite_built_pipeline)))
		{
			while (i--)
				retro_spsc_free(&handoff->queues[i]);
			free(handoff->queues);
			handoff->queues = NULL;
			return 0;
		}
	}
	handoff->count = num_builders;
	return 1;
}

void granite_pipeline_handoff_give(granite_pipeline_handoff *handoff, unsigned builder, void *program, uint64_t hash,
	granite_pipeline pipeline, VkDevice device, const struct VulkanDeviceTable *table)
{
	granite_built_pipeline built;
	/* (sized for every job the builder has: only a builder handing over
	 * more than it was dealt finds it full, and then the miss builds) */
	if (builder >= handoff->count || retro_spsc_write_avail(&handoff->queues[builder]) < sizeof(built))
	{
		table->vkDestroyPipeline(device, pipeline.pipeline, NULL);
		return;
	}
	built.program = program;
	built.hash = hash;
	built.pipeline = pipeline;
	retro_spsc_write(&handoff->queues[builder], &built, sizeof(built));
}

void granite_pipeline_handoff_collect(granite_pipeline_handoff *handoff, granite_stage_pipeline_fn stage, void *user)
{
	unsigned i;
	for (i = 0; i < handoff->count; i++)
	{
		granite_built_pipeline built;
		while (retro_spsc_read_avail(&handoff->queues[i]) >= sizeof(built))
		{
			retro_spsc_read(&handoff->queues[i], &built, sizeof(built));
			stage(built.program, built.hash, built.pipeline, user);
		}
	}
}

void granite_pipeline_handoff_close(granite_pipeline_handoff *handoff, granite_stage_pipeline_fn stage, void *user)
{
	unsigned i;
	if (!handoff->queues)
		return;
	granite_pipeline_handoff_collect(handoff, stage, user);
	for (i = 0; i < handoff->count; i++)
		retro_spsc_free(&handoff->queues[i]);
	free(handoff->queues);
	handoff->queues = NULL;
	handoff->count = 0;
}
