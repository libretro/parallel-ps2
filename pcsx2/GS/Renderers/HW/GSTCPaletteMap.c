/* See GSTCPaletteMap.h. C89. */
#include <string.h>

#include <libretro.h>

#include "GSTCPaletteMap.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"

extern retro_log_printf_t log_cb;

static gs_object_pool_t s_pool;
static gs_node_pool_t s_nodes_16 = GS_NODE_POOL_INIT(GS_STABLE_MAP_NODE_SIZE(16 * sizeof(u32), sizeof(void*)), 16);
static gs_node_pool_t s_nodes_256 = GS_NODE_POOL_INIT(GS_STABLE_MAP_NODE_SIZE(256 * sizeof(u32), sizeof(void*)), 16);

void gs_tc_palette_pools_init(void)
{
	gs_object_pool_init(&s_pool, sizeof(gs_tc_palette), GS_TC_PALETTE_POOL_SIZE);
	gs_node_pool_reserve(&s_nodes_16, GS_TC_PALETTE_POOL_SIZE);
	gs_node_pool_reserve(&s_nodes_256, GS_TC_PALETTE_POOL_SIZE);
}

static u64 gs_tc_palette_tex_bytes(const gs_texture* t)
{
	return (u64)t->m_size.x * (u64)t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1u : 4u);
}

/* Its texture: always 256x1, even for 16 entries, as the shaders sample
 * it at index / 255 */
static void gs_tc_palette_make_texture(gs_tc_palette_map* m, gs_tc_palette* p)
{
	gs_texture* t;
	gs_texture_rect r;
	if (p->m_tex_palette)
		return;
	t = gs_device_create_texture(g_gs_device_c, p->m_pal, 1, 1, GS_TEX_COLOR, false);
	if (!t)
		return;
	r.left = r.top = 0;
	r.right = p->m_pal;
	r.bottom = 1;
	t->m_ops->update(t, &r, p->m_clut, (int)(p->m_pal * sizeof(u32)), 0);
	p->m_tex_palette = (GS_TC_TEX*)t;
	*m->memory_usage += gs_tc_palette_tex_bytes(t);
}

static void gs_tc_palette_destroy(gs_tc_palette_map* m, gs_tc_palette* p)
{
	/* a palette outliving its map while a source holds it shows a double
	 * release here */
	if (p->m_alive != GS_TC_PALETTE_ALIVE)
	{
		if (log_cb)
			log_cb(RETRO_LOG_ERROR, "GS: destroying a palette that is %s (marker 0x%08x, palette %p). "
				"Nothing freed.\n", p->m_alive == 0 ? "already destroyed" : "not a palette at all",
				p->m_alive, (void*)p);
		return;
	}
	p->m_alive = 0;
	if (p->m_tex_palette)
	{
		*m->memory_usage -= gs_tc_palette_tex_bytes((const gs_texture*)p->m_tex_palette);
		gs_device_recycle(g_gs_device_c, (gs_texture*)p->m_tex_palette);
	}
	gs_object_pool_give(&s_pool, p);
}

void gs_tc_palette_map_init(gs_tc_palette_map* m, u64* memory_usage)
{
	gs_stable_map_init(&m->maps[0], 16 * sizeof(u32), sizeof(gs_tc_palette*), &s_nodes_16);
	gs_stable_map_init(&m->maps[1], 256 * sizeof(u32), sizeof(gs_tc_palette*), &s_nodes_256);
	/* (slots for every palette the pool holds, made now: a map's first
	 * palette, during play, does not make them) */
	gs_stable_map_reserve(&m->maps[0], GS_TC_PALETTE_POOL_SIZE);
	gs_stable_map_reserve(&m->maps[1], GS_TC_PALETTE_POOL_SIZE);
	m->memory_usage = memory_usage;
}

void gs_tc_palette_map_clear(gs_tc_palette_map* m)
{
	unsigned k;
	size_t i;
	/* (the keys are copies in the nodes: any order) */
	for (k = 0; k < 2; k++)
	{
		for (i = 0; i < GS_STABLE_MAP_COUNT(&m->maps[k]); i++)
			gs_tc_palette_destroy(m, *(gs_tc_palette**)gs_stable_map_at(&m->maps[k], i));
		gs_stable_map_clear(&m->maps[k]);
	}
}

void gs_tc_palette_map_free(gs_tc_palette_map* m)
{
	gs_tc_palette_map_clear(m);
	gs_stable_map_free(&m->maps[0]);
	gs_stable_map_free(&m->maps[1]);
}

/* Drops the palettes nothing holds; downwards, an erase moving an entry
 * already looked at into the place it frees */
static void gs_tc_palette_drop_unused(gs_tc_palette_map* m, gs_stable_map_t* map)
{
	size_t i;
	for (i = GS_STABLE_MAP_COUNT(map); i-- > 0;)
	{
		gs_tc_palette** const entry = (gs_tc_palette**)gs_stable_map_at(map, i);
		gs_tc_palette* const dead = *entry;
		if (dead->m_refs == 0)
		{
			gs_stable_map_erase(map, entry);
			gs_tc_palette_destroy(m, dead);
		}
	}
}

gs_tc_palette* gs_tc_palette_map_lookup(gs_tc_palette_map* m, const u32* clut, u16 pal, bool need_texture)
{
	gs_stable_map_t* const map = &m->maps[pal == 16 ? 0 : 1];
	const size_t hash = (size_t)gs_tc_palette_key_hash(clut, pal);
	gs_tc_palette** const found = (gs_tc_palette**)(pal == 16 ?
		gs_stable_map_find(map, clut, 16 * sizeof(u32), hash) :
		gs_stable_map_find(map, clut, 256 * sizeof(u32), hash));
	gs_tc_palette* p;
	gs_tc_palette** slot;
	int inserted;

	if (found)
	{
		if (need_texture)
			gs_tc_palette_make_texture(m, *found);
		(*found)->m_refs++;
		return *found;
	}

	if (GS_STABLE_MAP_COUNT(map) > GS_TC_PALETTE_MAP_MAX)
		gs_tc_palette_drop_unused(m, map);
	p = (gs_tc_palette*)gs_object_pool_take(&s_pool, sizeof(*p));
	if (!p)
	{
		/* none left: the palettes no source holds make room */
		gs_tc_palette_drop_unused(m, &m->maps[0]);
		gs_tc_palette_drop_unused(m, &m->maps[1]);
		if (!(p = (gs_tc_palette*)gs_object_pool_take(&s_pool, sizeof(*p))))
			return NULL;
	}
	slot = (gs_tc_palette**)gs_stable_map_insert(map, clut, hash, &inserted);
	if (!slot)
	{
		gs_object_pool_give(&s_pool, p);
		return NULL;
	}

	memcpy(p->m_clut, clut, pal * sizeof(u32));
	p->m_tex_palette = NULL;
	p->m_alive = GS_TC_PALETTE_ALIVE;
	p->m_refs = 1; /* the caller's: the map's own ownership is not counted */
	p->m_pal = pal;
	p->m_alpha_minmax = gs_rgba8_alpha_minmax(p->m_clut, pal, 1, 0);
	if (need_texture)
		gs_tc_palette_make_texture(m, p);
	*slot = p;
	return p;
}

void gs_tc_palette_release(gs_tc_palette* p)
{
	if (p->m_refs)
		p->m_refs--;
}

GSAlphaMinMax gs_tc_palette_alpha_range(const gs_tc_palette* p, u8 min_index, u8 max_index)
{
	return gs_rgba8_alpha_minmax(p->m_clut + min_index, (u32)(max_index - min_index + 1), 1, 0);
}
