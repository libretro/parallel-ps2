/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_METAL_PIPELINES_H
#define GS_METAL_PIPELINES_H

/* The Metal renderer's pipeline states: a table of fixed size, filled by
 * worker threads.
 *
 * The cover (GSMetalPipelineKey.h) is made as the device is, before it is
 * handed over: the worker threads take its keys in order and the caller
 * waits for the last. After that the thread that draws only looks up. A
 * key it does not find is entered, for the workers to make, and is drawn
 * with the cover's until it is there.
 *
 * An entry is entered once, by the thread that draws, and never moves or
 * goes; what is made of it is published into it by the worker that made it
 * (an atomic pointer), and read from it by the thread that draws. The
 * workers take their work by number: the n-th entry is the n-th ticket's,
 * and a worker with a ticket for one not entered yet parks. So nothing is
 * locked, and nothing the workers do holds up a draw. A table that is full
 * takes no more keys, which stay drawn with the cover's. */

#include <boolean.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>
#endif

#include "common/Pcsx2Defs.h"
#include "GSMetalObjC.h"
#include "GSMetalPipelineKey.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GS_MTL_PIPELINE_SLOTS   16384 /* a power of two */
#define GS_MTL_PIPELINE_ENTRIES (GS_MTL_PIPELINE_SLOTS / 2)
#define GS_MTL_PIPELINE_THREADS 8

typedef struct gs_mtl_pipeline
{
	gs_mtl_pipeline_key key;
	retro_atomic_ptr_t state; /* the MTLRenderPipelineState; NULL until it is made */
	bool now;                 /* made by the thread that draws, not a worker */
} gs_mtl_pipeline;

typedef struct gs_mtl_pipelines
{
	id device;
	const id* functions; /* by program, the device's */
	gs_mtl_pipeline* entries;
	u16* slots;                 /* the number of an entry and 1, by hash */
	u32 count;                  /* the drawing thread's */
	retro_atomic_int_t entered; /* count, as the workers see it */
	retro_atomic_int_t ticket;
	retro_atomic_int_t finished;
	retro_atomic_int_t failed;
	retro_atomic_int_t stop;
#ifdef HAVE_THREADS
	retro_eventcount_t wake;
	retro_eventcount_t done;
	sthread_t* threads[GS_MTL_PIPELINE_THREADS];
#endif
	u32 thread_count;
	/* counted for the log and the tests */
	u32 cover;
	u32 made_drawing;
} gs_mtl_pipelines;

/* The cover's keys made, on as many threads as are worth it. False if one
 * could not be made: *failed is then its key. */
bool gs_mtl_pipelines_create(gs_mtl_pipelines* p, id device, const id* functions, const gs_mtl_pipeline_key* keys,
	u32 count, gs_mtl_pipeline_key* failed);
/* The threads stopped after what they have in hand, and everything
 * released: never while the thread that draws may ask */
void gs_mtl_pipelines_destroy(gs_mtl_pipelines* p);
/* The pipeline state of a key, or NULL while there is none: the workers
 * then have it to make. Never waits. */
id gs_mtl_pipelines_find(gs_mtl_pipelines* p, const gs_mtl_pipeline_key* key);
/* As above, but made here and now if there is none (counted: for tests,
 * and for a key the cover should have had) */
id gs_mtl_pipelines_make(gs_mtl_pipelines* p, const gs_mtl_pipeline_key* key);

#ifdef __cplusplus
}
#endif

#endif
