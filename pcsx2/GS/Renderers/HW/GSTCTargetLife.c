/* See GSTCTargetLife.h. C89. */
#include <math.h>
#include <string.h>

#include "GSTCTargetLife.h"
#include "GSObjectPool.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSPsm.h"

static gs_object_pool_t s_pool;
static size_t s_size;

void gs_tc_target_pool_init(size_t size, unsigned count)
{
	s_size = size;
	gs_object_pool_init(&s_pool, size, count);
}

void* gs_tc_target_pool_take(void)
{
	return gs_object_pool_take(&s_pool, s_size);
}

void gs_tc_target_pool_give(void* slot)
{
	if (slot)
		gs_object_pool_give(&s_pool, slot);
}

void gs_tc_target_construct(gs_tc_target* t, GIFRegTEX0 TEX0, int type, int w, int h, float scale, GS_TC_TEX* tex, bool upscaling)
{
	memset(t, 0, sizeof(*t));
	gs_dirty_rect_list_init(&t->m_dirty);
	t->m_type = type;
	t->m_used = type == GS_TC_RENDER_TARGET;
	t->m_TEX0 = TEX0;
	t->m_base_block = TEX0.TBP0;
	t->m_block_shift = 14;
	t->m_end_block = TEX0.TBP0;
	t->m_unscaled_size.x = w;
	t->m_unscaled_size.y = h;
	t->m_scale = scale;
	t->m_texture = tex;
	t->m_downscaled = scale == 1.0f && upscaling;
	t->m_alpha_min = t->m_alpha_max = (TEX0.PSM & 0xf) == PSMCT24 ? 128 : 0;
	t->m_32_bits_fmt |= gs_psm[TEX0.PSM].trbpp != 16;
}

static u64 tc_bytes(const gs_texture* t)
{
	return (u64)(u32)(t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4));
}

void gs_tc_target_release(gs_tc_target* t, u64* memory)
{
	/* (targets are never shared) */
	gs_texture* const tex = (gs_texture*)t->m_texture;
	if (!tex)
		return;
	*memory -= tc_bytes(tex);
	gs_device_recycle(g_gs_device_c, tex);
}

void gs_tc_snapshots_init(gs_tc_snapshots* s, gs_fast_list_heap* heap)
{
	u32 i;
	int type;
	memset(s, 0, sizeof(*s));
	for (i = 0; i < GS_TC_SNAPSHOTS; i++)
		for (type = 0; type < 2; type++)
		{
			gs_fast_list_init(&s->lists[i][type], sizeof(gs_tc_target*));
			if (heap && heap->base)
				gs_fast_list_use_heap(&s->lists[i][type], heap);
		}
}

void gs_tc_snapshots_free(gs_tc_snapshots* s)
{
	u32 i;
	int type;
	for (i = 0; i < GS_TC_SNAPSHOTS; i++)
		for (type = 0; type < 2; type++)
			gs_fast_list_clear(&s->lists[i][type]);
}

void* gs_tc_target_slot(const gs_tc_life_env* e, bool for_snapshot)
{
	void* p = gs_tc_target_pool_take();
	u32 slot;

	if (p || for_snapshot)
		return p;
	/* None left: the snapshots go, then the parked targets. */
	for (slot = 0; slot < GS_TC_SNAPSHOTS && !p; slot++)
	{
		gs_tc_snapshot_discard(e, slot);
		p = gs_tc_target_pool_take();
	}
	if (!p && e->park->count)
	{
		gs_tc_park_flush(e->park, e->drop, 0, 0xFFFFFFFFu, e->drop_env);
		p = gs_tc_target_pool_take();
	}
	return p;
}

static gs_texture* tc_surface(int type, int w, int h, unsigned format, bool clear)
{
	return type == GS_TC_RENDER_TARGET ? gs_device_create_render_target(g_gs_device_c, w, h, format, clear)
	                                   : gs_device_create_depth_stencil(g_gs_device_c, w, h, format, clear);
}

gs_tc_target* gs_tc_target_create(const gs_tc_life_env* e, GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear)
{
	/* (each product a float, as it was; its ceiling exact in a double) */
	const int sw = (int)ceil((double)((float)w * scale));
	const int sh = (int)ceil((double)((float)h * scale));
	void* const slot = gs_tc_target_slot(e, false);
	gs_texture* tex;
	gs_tc_target* t;

	if (!slot)
		return NULL;
	tex = tc_surface(type, sw, sh, type == GS_TC_RENDER_TARGET ? GS_TEX_COLOR : GS_TEX_DEPTH_STENCIL, clear);
	if (!tex)
	{
		gs_tc_target_pool_give(slot);
		return NULL;
	}
	t = (gs_tc_target*)slot;
	gs_tc_target_construct(t, TEX0, type, w, h, scale, (GS_TC_TEX*)tex, e->upscale > 1.0f);
	*e->drop_env->memory += tc_bytes(tex);
	gs_fast_list_insert_front(e->drop_env->lists[type], &t);
	return t;
}

gs_tc_target* gs_tc_target_create_at(const gs_tc_life_env* e, GIFRegTEX0 TEX0, int w, int h, float scale, int type,
	bool clear, u32 bp, u32 bytes)
{
	gs_tc_target* t;
	if (!gs_tc_surface_address_valid(&TEX0, bp, bytes))
		return NULL;
	t = gs_tc_target_create(e, TEX0, w, h, scale, type, clear);
	if (t)
	{
		/* The GS owns the list. Creation's device callbacks are finished;
		 * no consumer observes this new node until its address is complete. */
		gs_tc_surface_set_backing((gs_tc_surface*)t, bp, bytes);
		t->m_end_block = bp;
	}
	return t;
}

gs_tc_target* gs_tc_target_clone(const gs_tc_life_env* e, const gs_tc_target* t)
{
	const gs_texture* const src = (const gs_texture*)t->m_texture;
	const int w = src->m_size.x, h = src->m_size.y;
	void* const slot = gs_tc_target_slot(e, true);
	gs_texture* tex;
	gs_tc_target* c;
	gs_recti r;

	if (!slot)
		return NULL;
	tex = tc_surface(t->m_type, w, h, src->m_format, false);
	if (!tex)
	{
		gs_tc_target_pool_give(slot);
		return NULL;
	}
	r.x = r.y = 0;
	r.z = w;
	r.w = h;
	g_gs_device_c->m_ops->copy_rect(g_gs_device_c, (gs_texture*)src, tex, &r, 0, 0);
	/* (a copy of its own dirty rects: a list points into itself) */
	c = (gs_tc_target*)slot;
	memcpy(c, t, sizeof(*c));
	gs_dirty_rect_list_init(&c->m_dirty);
	gs_dirty_rect_list_copy(&c->m_dirty, &t->m_dirty);
	c->m_texture = (GS_TC_TEX*)tex;
	return c;
}

/* (the destruction takes a target's texture off the cache's memory,
 * which a snapshot's never counted in) */
void gs_tc_snapshot_discard(const gs_tc_life_env* e, u32 slot)
{
	gs_tc_snapshots* const s = e->snap;
	int type;
	for (type = 0; type < 2; type++)
	{
		gs_fast_list* const l = &s->lists[slot][type];
		u16 i;
		for (i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
		{
			gs_tc_target* const t = *(gs_tc_target**)gs_fast_list_data(l, i);
			*e->drop_env->memory += tc_bytes((const gs_texture*)t->m_texture);
			e->drop_env->destroy(e->drop_env->ctx, t);
		}
		gs_fast_list_clear(l);
	}
	s->used[slot] = false;
}

void gs_tc_snapshot_take(const gs_tc_life_env* e, u64 key)
{
	gs_tc_snapshots* const s = e->snap;
	const u32 slot = s->next;
	bool ok = true;
	int type;

	s->next = (s->next + 1) % GS_TC_SNAPSHOTS;
	gs_tc_snapshot_discard(e, slot);
	/* Back to front, each to the front: the order of the lists, which
	 * lookups walk, is kept. */
	for (type = 0; type < 2 && ok; type++)
	{
		gs_fast_list* const l = e->drop_env->lists[type];
		u16 i;
		for (i = gs_fast_list_last(l); i; i = gs_fast_list_prev(l, i))
		{
			gs_tc_target* const c = gs_tc_target_clone(e, *(gs_tc_target**)gs_fast_list_data(l, i));
			if (!c)
			{
				ok = false;
				break;
			}
			gs_fast_list_insert_front(&s->lists[slot][type], &c);
		}
	}
	/* A snapshot missing a target is no snapshot. */
	if (ok)
	{
		s->key[slot] = key;
		s->used[slot] = true;
	}
	else
		gs_tc_snapshot_discard(e, slot);
}

bool gs_tc_snapshot_restore(const gs_tc_life_env* e, u64 key)
{
	gs_tc_snapshots* const s = e->snap;
	u32 slot = GS_TC_SNAPSHOTS, i;
	int type;

	/* The newest with the key, should two have it. */
	for (i = 1; i <= GS_TC_SNAPSHOTS; i++)
	{
		const u32 k = (s->next + GS_TC_SNAPSHOTS - i) % GS_TC_SNAPSHOTS;
		if (s->used[k] && s->key[k] == key)
		{
			slot = k;
			break;
		}
	}
	if (slot == GS_TC_SNAPSHOTS)
		return false;

	s->keep = true;
	e->remove_all(e->drop_env->ctx);
	s->keep = false;

	/* The snapshot's targets become the cache's: the state is loaded once
	 * into what follows it, and a second load of it starts without. */
	for (type = 0; type < 2; type++)
	{
		gs_fast_list* const l = &s->lists[slot][type];
		u16 j;
		for (j = gs_fast_list_last(l); j; j = gs_fast_list_prev(l, j))
		{
			gs_tc_target* const t = *(gs_tc_target**)gs_fast_list_data(l, j);
			*e->drop_env->memory += tc_bytes((const gs_texture*)t->m_texture);
			gs_fast_list_insert_front(e->drop_env->lists[type], &t);
		}
		gs_fast_list_clear(l);
	}
	s->used[slot] = false;
	return true;
}
