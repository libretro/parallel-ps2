/* See GSTCHashCache.h. C89. */
#include <stdlib.h>
#include <string.h>

#include "GSTCHashCache.h"
#include "../Common/GSKeyHash.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"

/* The entries an ageing may line up to purge: one per texture object */
#define GS_TC_HASH_PURGE_MAX GS_TEXTURE_OBJECTS

/* What an ageing lines up to purge, oldest first once sorted */
typedef struct gs_tc_hash_purge
{
	gs_tc_hash_entry* e;
	s32 age;
} gs_tc_hash_purge;
static gs_tc_hash_purge s_purge[GS_TC_HASH_PURGE_MAX];

static int gs_tc_hash_oldest_first(const void* a, const void* b)
{
	const s32 age_a = ((const gs_tc_hash_purge*)a)->age;
	const s32 age_b = ((const gs_tc_hash_purge*)b)->age;
	return (age_a < age_b) - (age_a > age_b);
}

static u64 gs_tc_hash_tex_bytes(GS_TC_TEX* tex)
{
	const gs_texture* t = (const gs_texture*)tex;
	return (u64)t->m_size.x * (u64)t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1u : 4u);
}

void gs_tc_hash_init(gs_tc_hash_cache* c, gs_node_pool_t* nodes, size_t reserve)
{
	gs_stable_map_init(&c->map, sizeof(gs_tc_hash_key), sizeof(gs_tc_hash_entry), nodes);
	gs_stable_map_reserve(&c->map, reserve);
	c->memory_usage = 0;
}

void gs_tc_hash_free(gs_tc_hash_cache* c)
{
	gs_stable_map_free(&c->map);
	c->memory_usage = 0;
}

void gs_tc_hash_clear(gs_tc_hash_cache* c)
{
	size_t i;
	for (i = 0; i < GS_STABLE_MAP_COUNT(&c->map); i++)
		gs_device_recycle(g_gs_device_c,
			(gs_texture*)((gs_tc_hash_entry*)gs_stable_map_at(&c->map, i))->texture);
	gs_stable_map_clear(&c->map);
	c->memory_usage = 0;
}

gs_tc_hash_entry* gs_tc_hash_find(const gs_tc_hash_cache* c, const gs_tc_hash_key* key)
{
	return (gs_tc_hash_entry*)gs_stable_map_find(&c->map, key, sizeof(*key), gs_key_hash(key, sizeof(*key)));
}

gs_tc_hash_entry* gs_tc_hash_insert(gs_tc_hash_cache* c, const gs_tc_hash_key* key, GS_TC_TEX* tex,
	const GSAlphaMinMax* alpha_minmax, bool valid_alpha_minmax, int* inserted)
{
	gs_tc_hash_entry* const e = (gs_tc_hash_entry*)gs_stable_map_insert(&c->map, key,
		gs_key_hash(key, sizeof(*key)), inserted);
	if (e && *inserted)
	{
		e->texture = tex;
		e->refcount = 1;
		e->age = 0;
		e->alpha_minmax = *alpha_minmax;
		e->valid_alpha_minmax = valid_alpha_minmax;
		c->memory_usage += gs_tc_hash_tex_bytes(tex);
	}
	return e;
}

void gs_tc_hash_remove(gs_tc_hash_cache* c, gs_tc_hash_entry* e)
{
	c->memory_usage -= gs_tc_hash_tex_bytes(e->texture);
	gs_device_recycle(g_gs_device_c, (gs_texture*)e->texture);
	gs_stable_map_erase(&c->map, e);
}

void gs_tc_hash_release(gs_tc_hash_entry* e)
{
	if (--e->refcount == 0)
		e->age = 0;
}

static int gs_tc_hash_over(const gs_tc_hash_cache* c)
{
	return GS_STABLE_MAP_COUNT(&c->map) > GS_TC_HASH_MAX_COUNT || c->memory_usage > GS_TC_HASH_MAX_BYTES;
}

void gs_tc_hash_age(gs_tc_hash_cache* c)
{
	const int over = gs_tc_hash_over(c);
	size_t purge_count = 0;
	size_t i;

	/* Last to first: an entry taken out has the last one moved into its
	 * place, one already walked. Over a bound, what is kept lined up to
	 * purge. */
	for (i = GS_STABLE_MAP_COUNT(&c->map); i-- > 0;)
	{
		gs_tc_hash_entry* const e = (gs_tc_hash_entry*)gs_stable_map_at(&c->map, i);
		if (e->refcount > 0)
			continue;
		if (++e->age > GS_TC_HASH_MAX_AGE)
			gs_tc_hash_remove(c, e);
		else if (over && purge_count < GS_TC_HASH_PURGE_MAX)
		{
			s_purge[purge_count].e = e;
			s_purge[purge_count].age = (s32)e->age;
			purge_count++;
		}
	}

	if (over)
	{
		const size_t count = GS_STABLE_MAP_COUNT(&c->map);
		const size_t over_count = count - (count > GS_TC_HASH_MAX_COUNT ? GS_TC_HASH_MAX_COUNT : count);
		qsort(s_purge, purge_count, sizeof(*s_purge), gs_tc_hash_oldest_first);
		/* Oldest first, stopping once under both bounds (at once, if
		 * what aged out was enough) */
		for (i = 0; i < purge_count; i++)
		{
			if (i >= over_count && c->memory_usage <= GS_TC_HASH_MAX_BYTES)
				break;
			gs_tc_hash_remove(c, s_purge[i].e);
		}
	}
}
