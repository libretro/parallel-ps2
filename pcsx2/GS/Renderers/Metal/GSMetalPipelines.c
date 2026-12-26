/* SPDX-License-Identifier: LGPL-3.0+ */

#include <stdlib.h>
#include <string.h>

#include <features/features_cpu.h>
#include <libretro.h>

#include "GS/GSBackend.h"
#include "GSMetalPipelines.h"

static const u16 s_target_formats[] = {0, MTL_FORMAT_RGBA8, MTL_FORMAT_RGBA16, MTL_FORMAT_R8, MTL_FORMAT_R16UI,
	MTL_FORMAT_R32UI};

/* GS_HW_BLEND_*, in its order, as MTLBlendFactor */
static const u8 s_blend_factors[16] = {2, 3, 6, 7, 15, 16, 4, 5, 8, 9, 17, 18, 11, 12, 1, 0};

static id make_pipeline(const gs_mtl_pipelines* p, const gs_mtl_pipeline_key* k)
{
	id error = NULL, state, color;
	id desc  = gs_mtl_new("MTLRenderPipelineDescriptor");
	gs_mtl_set_id(desc, "setVertexFunction:", p->functions[k->ps < GS_MTL_PS_TFX ? GS_MTL_VS_CONVERT : GS_MTL_VS_TFX]);
	gs_mtl_set_id(desc, "setFragmentFunction:", p->functions[GS_MTL_VS_COUNT + k->ps]);
	if (k->depth)
	{
		gs_mtl_set(desc, "setDepthAttachmentPixelFormat:", MTL_FORMAT_DEPTH32S8);
		gs_mtl_set(desc, "setStencilAttachmentPixelFormat:", MTL_FORMAT_DEPTH32S8);
	}
	if (k->target != GS_MTL_TARGET_NONE)
	{
		/* MTLColorWriteMask has red at the top */
		const u32 m = k->mask;
		color = gs_mtl_send_uint(gs_mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
		gs_mtl_set(color, "setPixelFormat:", s_target_formats[k->target]);
		gs_mtl_set(color, "setWriteMask:", ((m & 1u) << 3) | ((m & 2u) << 1) | ((m & 4u) >> 1) | ((m & 8u) >> 3));
		if (k->blend)
		{
			gs_mtl_set_bool(color, "setBlendingEnabled:", true);
			gs_mtl_set(color, "setRgbBlendOperation:", GS_MTL_BLEND_OP(k->blend)); /* (in its order) */
			gs_mtl_set(color, "setAlphaBlendOperation:", 0);
			gs_mtl_set(color, "setSourceRGBBlendFactor:", s_blend_factors[GS_MTL_BLEND_SRC(k->blend)]);
			gs_mtl_set(color, "setDestinationRGBBlendFactor:", s_blend_factors[GS_MTL_BLEND_DST(k->blend)]);
			gs_mtl_set(color, "setSourceAlphaBlendFactor:", s_blend_factors[GS_MTL_BLEND_SRC_A(k->blend)]);
			gs_mtl_set(color, "setDestinationAlphaBlendFactor:", s_blend_factors[GS_MTL_BLEND_DST_A(k->blend)]);
		}
	}
	state = ((id (*)(id, SEL, id, id*))GS_MTL_MESSAGE)(p->device,
		GS_MTL_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
	if (!state)
		log_cb(RETRO_LOG_ERROR, "Metal: no pipeline state of function %u, target %u, depth %u, mask %u, blend %08x: %s\n",
			(unsigned)k->ps, (unsigned)k->target, (unsigned)k->depth, (unsigned)k->mask, (unsigned)k->blend,
			gs_mtl_error_text(error));
	gs_mtl_release(&desc);
	return state;
}

/* An entry's pipeline state made and published */
static void make_entry(gs_mtl_pipelines* p, gs_mtl_pipeline* e)
{
	id pool  = gs_mtl_pool_new();
	id state = make_pipeline(p, &e->key);
	if (state)
	{
		/* (the thread that draws and a worker may both have made it) */
		if (!retro_atomic_cas_ptr(&e->state, NULL, (void*)state))
			gs_mtl_release(&state);
	}
	else
		retro_atomic_store_release_int(&p->failed, (int)(e - p->entries) + 1);
	gs_mtl_pool_drain(pool);
}

#ifdef HAVE_THREADS
static void pipeline_thread(void* data)
{
	gs_mtl_pipelines* p = (gs_mtl_pipelines*)data;
	sthread_setname("MTL-Pipelines");
	while (!retro_atomic_load_acquire_int(&p->stop))
	{
		const int ticket = retro_atomic_fetch_add_int(&p->ticket, 1);
		while (retro_atomic_load_acquire_int(&p->entered) <= ticket)
		{
			const int key = retro_eventcount_prepare_wait(&p->wake);
			if (retro_atomic_load_acquire_int(&p->stop))
			{
				retro_eventcount_cancel_wait(&p->wake);
				retro_eventcount_thread_cleanup();
				return;
			}
			if (retro_atomic_load_acquire_int(&p->entered) > ticket)
				retro_eventcount_cancel_wait(&p->wake);
			else
				retro_eventcount_commit_wait(&p->wake, key);
		}
		if (retro_atomic_load_acquire_int(&p->stop))
			break;
		if (!p->entries[ticket].now)
			make_entry(p, &p->entries[ticket]);
		retro_atomic_fetch_add_int(&p->finished, 1);
		retro_eventcount_notify(&p->done);
	}
	retro_eventcount_thread_cleanup();
}
#endif

static u32 key_hash(const gs_mtl_pipeline_key* k)
{
	u32 a, h;
	memcpy(&a, k, 4);
	h = (a * 0x9E3779B1u) ^ (k->blend * 0x85EBCA77u);
	h ^= h >> 15;
	h *= 0xC2B2AE3Du;
	return h ^ (h >> 13);
}

/* A key's entry, entered if it was not there; NULL if the table is full.
 * now: the caller makes it. */
static gs_mtl_pipeline* find_entry(gs_mtl_pipelines* p, const gs_mtl_pipeline_key* key, bool now)
{
	gs_mtl_pipeline* e;
	u32 at = key_hash(key) & (GS_MTL_PIPELINE_SLOTS - 1);
	while (p->slots[at])
	{
		e = &p->entries[p->slots[at] - 1];
		if (!memcmp(&e->key, key, sizeof(*key)))
			return e;
		at = (at + 1) & (GS_MTL_PIPELINE_SLOTS - 1);
	}
	if (p->count >= GS_MTL_PIPELINE_ENTRIES)
		return NULL;
	e            = &p->entries[p->count++];
	e->key       = *key;
	e->now       = now;
	p->slots[at] = (u16)p->count;
	return e;
}

/* The workers shown what was entered */
static void show_entries(gs_mtl_pipelines* p)
{
	retro_atomic_store_release_int(&p->entered, (int)p->count);
#ifdef HAVE_THREADS
	if (p->thread_count)
		retro_eventcount_notify(&p->wake);
#endif
}

bool gs_mtl_pipelines_create(gs_mtl_pipelines* p, id device, const id* functions, const gs_mtl_pipeline_key* keys,
	u32 count, gs_mtl_pipeline_key* failed)
{
	u32 i;
	int which;
	memset(p, 0, sizeof(*p));
	p->device    = device;
	p->functions = functions;
	p->entries   = (gs_mtl_pipeline*)calloc(GS_MTL_PIPELINE_ENTRIES, sizeof(*p->entries));
	p->slots     = (u16*)calloc(GS_MTL_PIPELINE_SLOTS, sizeof(*p->slots));
	retro_atomic_int_init(&p->entered, 0);
	retro_atomic_int_init(&p->ticket, 0);
	retro_atomic_int_init(&p->finished, 0);
	retro_atomic_int_init(&p->failed, 0);
	retro_atomic_int_init(&p->stop, 0);
	memset(failed, 0, sizeof(*failed));
	if (!p->entries || !p->slots)
		return false;
	for (i = 0; i < count; i++)
		find_entry(p, &keys[i], false);
	p->cover = p->count;
	retro_atomic_store_release_int(&p->entered, (int)p->count);

#ifdef HAVE_THREADS
	{
		/* The performance cores but one, as near as that is known */
		u32 want = cpu_features_get_core_amount();
		want     = want > 2 ? want - 1 : 1;
		if (want > GS_MTL_PIPELINE_THREADS)
			want = GS_MTL_PIPELINE_THREADS;
		if (!retro_eventcount_init(&p->wake))
			want = 0;
		else if (!retro_eventcount_init(&p->done))
		{
			retro_eventcount_free(&p->wake);
			want = 0;
		}
		for (i = 0; i < want; i++)
		{
			p->threads[p->thread_count] = sthread_create(pipeline_thread, p);
			if (p->threads[p->thread_count])
				p->thread_count++;
		}
		if (want && !p->thread_count)
		{
			retro_eventcount_free(&p->done);
			retro_eventcount_free(&p->wake);
		}
		/* (the device is being made: the only wait for the workers) */
		while (p->thread_count && retro_atomic_load_acquire_int(&p->finished) < (int)p->cover)
		{
			const int key = retro_eventcount_prepare_wait(&p->done);
			if (retro_atomic_load_acquire_int(&p->finished) >= (int)p->cover)
				retro_eventcount_cancel_wait(&p->done);
			else
				retro_eventcount_commit_wait(&p->done, key);
		}
	}
#endif
	if (!p->thread_count)
		for (i = 0; i < p->cover; i++)
			make_entry(p, &p->entries[i]);

	which = retro_atomic_load_acquire_int(&p->failed);
	if (which)
	{
		*failed = p->entries[which - 1].key;
		return false;
	}
	return true;
}

void gs_mtl_pipelines_destroy(gs_mtl_pipelines* p)
{
	u32 i;
#ifdef HAVE_THREADS
	if (p->thread_count)
	{
		retro_atomic_store_release_int(&p->stop, 1);
		retro_eventcount_notify(&p->wake);
		for (i = 0; i < p->thread_count; i++)
			sthread_join(p->threads[i]);
		retro_eventcount_free(&p->done);
		retro_eventcount_free(&p->wake);
	}
#endif
	for (i = 0; i < p->count; i++)
	{
		id state = (id)retro_atomic_load_acquire_ptr(&p->entries[i].state);
		gs_mtl_release(&state);
	}
	free(p->entries);
	free(p->slots);
	memset(p, 0, sizeof(*p));
}

id gs_mtl_pipelines_find(gs_mtl_pipelines* p, const gs_mtl_pipeline_key* key)
{
	const u32 count          = p->count;
	/* (with no worker there is nobody to make another) */
	const gs_mtl_pipeline* e = find_entry(p, key, false);
	if (!e)
		return NULL;
	if (p->count != count)
	{
		show_entries(p);
		return NULL;
	}
	return (id)retro_atomic_load_acquire_ptr(&e->state);
}

id gs_mtl_pipelines_make(gs_mtl_pipelines* p, const gs_mtl_pipeline_key* key)
{
	const u32 count    = p->count;
	gs_mtl_pipeline* e = find_entry(p, key, true);
	id state;
	if (!e)
		return NULL;
	state = (id)retro_atomic_load_acquire_ptr(&e->state);
	if (state)
		return state;
	make_entry(p, e);
	p->made_drawing++;
	if (p->count != count)
		show_entries(p);
	return (id)retro_atomic_load_acquire_ptr(&e->state);
}
