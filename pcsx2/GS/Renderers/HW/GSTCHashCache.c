/* See GSTCHashCache.h. C89. */
#include <stdlib.h>
#include <string.h>

#include "GSTCHashCache.h"
#include "../Common/GSKeyHash.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureFormat.h"
#include "../../GSDrawQuery.h"
#include "../../GSOptionEnums.h"
#include "../../GSAlphaRange.h"

#include <encodings/xxh3.h>
#include <libretro.h>

extern retro_log_printf_t log_cb;
/* GSLocalMemoryMultiISA.c's format table (C++ sees it as GSLocalMemoryPsm) */
extern gs_lm_psm gs_lm_psm_table[64];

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
	gs_flat_map_init(&c->palette_seen, sizeof(gs_tc_hash_key), sizeof(u64));
	gs_flat_map_reserve(&c->palette_seen, GS_TC_PALETTE_SEEN_MAX);
	c->memory_usage = 0;
	c->auto_index = true;
}

void gs_tc_hash_free(gs_tc_hash_cache* c)
{
	gs_stable_map_free(&c->map);
	gs_flat_map_free(&c->palette_seen);
	c->memory_usage = 0;
}

void gs_tc_hash_clear(gs_tc_hash_cache* c)
{
	size_t i;
	for (i = 0; i < GS_STABLE_MAP_COUNT(&c->map); i++)
		gs_device_recycle(g_gs_device_c,
			(gs_texture*)((gs_tc_hash_entry*)gs_stable_map_at(&c->map, i))->texture);
	gs_stable_map_clear(&c->map);
	gs_flat_map_clear(&c->palette_seen);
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

/* --- reading textures out of local memory --- */

/* A level's size and rectangle, and that widened to whole blocks */
typedef struct gs_tc_level
{
	int tw, th;
	int rect[4];
	int block_rect[4];
} gs_tc_level;

static const gs_lm_psm* gs_tc_level_get(gs_tc_level* l, const GIFRegTEX0* TEX0, gs_tc_region region)
{
	const gs_lm_psm* const psm = &gs_lm_psm_table[TEX0->PSM];
	const int bx = psm->attr.bs.x, by = psm->attr.bs.y;
	l->tw = gs_tc_region_has_x(region) ? gs_tc_region_max_x(region) - gs_tc_region_min_x(region) : (1 << TEX0->TW);
	l->th = gs_tc_region_has_y(region) ? gs_tc_region_max_y(region) - gs_tc_region_min_y(region) : (1 << TEX0->TH);
	gs_tc_region_rect(region, l->tw, l->th, l->rect);
	l->block_rect[0] = l->rect[0] & ~(bx - 1);
	l->block_rect[1] = l->rect[1] & ~(by - 1);
	l->block_rect[2] = (l->rect[2] + bx - 1) & ~(bx - 1);
	l->block_rect[3] = (l->rect[3] + by - 1) & ~(by - 1);
	return psm;
}

#define GS_TC_VECTOR_ALIGN(x) (((x) + 31u) & ~31u)

static void gs_tc_hash_level(xxh3_state_t* st, gs_local_memory* mem, const GIFRegTEX0* TEX0,
	const GIFRegTEXA* TEXA, gs_tc_region region, u8* scratch)
{
	gs_tc_level l;
	const gs_lm_psm* const psm = gs_tc_level_get(&l, TEX0, region);
	const gs_offset off = gs_offset_make(&psm->attr.info, TEX0->TBP0, TEX0->TBW, TEX0->PSM);

	/* A texture smaller than a block is expanded and the texels hashed,
	 * not the padding around them, which can be anything; so is one of a
	 * format not covering all 32 bits of its pixels, whose other bits a
	 * game often has other textures or targets in. (Expanding is quicker
	 * than the hashing anyway.) */
	if (l.tw < psm->attr.bs.x || l.th < psm->attr.bs.y || psm->attr.fmsk != 0xFFFFFFFFu
		|| gs_tc_region_max_x(region) > 0 || gs_tc_region_min_y(region) > 0)
	{
		const bool palette = psm->attr.pal > 0;
		const u32 pitch = GS_TC_VECTOR_ALIGN((u32)l.block_rect[2] << (palette ? 0 : 2));
		const u32 row_size = (u32)l.tw << (palette ? 0 : 2);
		const u8* ptr = scratch + pitch * (u32)(l.rect[1] - l.block_rect[1])
			+ ((u32)(l.rect[0] - l.block_rect[0]) << (palette ? 0 : 2));
		(palette ? psm->rtxP : psm->rtx)(mem, &off, l.block_rect, scratch, (int)pitch, TEXA);
		if (pitch == row_size)
			xxh3_update(st, ptr, pitch * (u32)l.th);
		else
		{
			int y;
			for (y = 0; y < l.th; y++, ptr += pitch)
				xxh3_update(st, ptr, row_size);
		}
	}
	else
	{
		gs_bn_helper bn;
		const int right = l.block_rect[2] >> off.swz.block_shift_x;
		const int bottom = l.block_rect[3] >> off.swz.block_shift_y;
		for (gs_bn_init(&bn, &off, l.block_rect[0], l.block_rect[1]); bn.blk_y < bottom; gs_bn_next_y(&bn))
			for (; bn.blk_x < right; gs_bn_next_x(&bn))
				xxh3_update(st, mem->m_vm8 + ((size_t)gs_bn_value(&bn) << 8), 256);
	}
}

u64 gs_tc_hash_texture(gs_local_memory* mem, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA,
	gs_tc_region region, u8* scratch)
{
	xxh3_state_t st;
	xxh3_reset(&st, 0);
	gs_tc_hash_level(&st, mem, TEX0, TEXA, region, scratch);
	return xxh3_digest(&st);
}

void gs_tc_hash_make_key(gs_tc_hash_key* key, const gs_tc_hash_read* rd, const GIFRegTEX0* TEX0,
	const GIFRegTEXA* TEXA, const u32* clut, const int* lod, gs_tc_region region)
{
	const gs_psm_attr* const psm = &gs_lm_psm_table[TEX0->PSM].attr;
	xxh3_state_t st;

	memset(key, 0, sizeof(*key));
	key->TEX0.U64 = TEX0->U64 & 0x00000003FFF00000ull; /* PSM, TW, TH */
	key->TEXA.U64 = (psm->pal == 0 && psm->fmt > 0) ? (TEXA->U64 & 0x000000FF000080FFull) : 0;
	key->CLUTHash = clut ? gs_tc_palette_key_hash(clut, psm->pal) : 0;
	key->region_width = (u16)(gs_tc_region_max_x(region) - gs_tc_region_min_x(region));
	key->region_height = (u16)(gs_tc_region_max_y(region) - gs_tc_region_min_y(region));

	xxh3_reset(&st, 0);
	gs_tc_hash_level(&st, rd->mem, TEX0, TEXA, region, rd->scratch);
	if (lod)
	{
		const int nmips = lod[1] - lod[0] + 1;
		int i;
		for (i = 1; i < nmips; i++)
		{
			const GIFRegTEX0 MIP_TEX0 = gs_draw_tex0_layer(rd->q, (u32)(lod[0] + i));
			gs_tc_hash_level(&st, rd->mem, &MIP_TEX0, TEXA, gs_tc_region_for_mip(region, (u32)i), rd->scratch);
		}
	}
	key->TEX0Hash = xxh3_digest(&st);
}

void gs_tc_preload(const gs_tc_hash_read* rd, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA,
	gs_tc_region region, bool paltex, GS_TC_TEX* tex, int level, GSAlphaMinMax* alpha_minmax)
{
	gs_texture* const t = (gs_texture*)tex;
	gs_tc_level l;
	const gs_lm_psm* const psm = gs_tc_level_get(&l, TEX0, region);
	const gs_offset off = gs_offset_make(&psm->attr.info, TEX0->TBP0, TEX0->TBW, TEX0->PSM);
	const gs_lm_read_texture_fn rtx = paltex ? psm->rtxP : psm->rtx;
	const gs_texture_rect unoffset = {0, 0, 0, 0};
	gs_texture_rect r = unoffset;
	gs_texture_map map;
	u32 pitch = (u32)(l.block_rect[2] - l.block_rect[0]) * (paltex ? 1u : 4u);
	u8 amin = 0, amax = 0;

	r.right = l.tw;
	r.bottom = l.th;
	/* Written into the texture where it can be, else through the scratch */
	if (!memcmp(l.rect, l.block_rect, sizeof(l.rect))
		&& (!alpha_minmax || (rd->partial && !paltex
			&& gs_lm_alpha_minmax(rd->mem, &off, l.block_rect, TEX0->PSM, TEXA, &amin, &amax)))
		&& t->m_ops->map(t, &map, &r, level))
	{
		rtx(rd->mem, &off, l.block_rect, map.bits, map.pitch, TEXA);
		t->m_ops->unmap(t);
		if (alpha_minmax)
		{
			alpha_minmax->min = amin;
			alpha_minmax->max = amax;
		}
	}
	else
	{
		const u8* ptr;
		pitch = GS_TC_VECTOR_ALIGN(pitch);
		rtx(rd->mem, &off, l.block_rect, rd->scratch, (int)pitch, TEXA);
		ptr = rd->scratch + pitch * (u32)(l.rect[1] - l.block_rect[1])
			+ ((u32)(l.rect[0] - l.block_rect[0]) << (paltex ? 0 : 2));
		if (alpha_minmax)
			*alpha_minmax = gs_rgba8_alpha_minmax(ptr, (u32)l.tw, (u32)l.th, pitch);
		t->m_ops->update(t, &r, ptr, (int)pitch, level);
	}
}

static bool gs_tc_hash_takes(const gs_tc_hash_read* rd, const GIFRegTEX0* TEX0)
{
	if (TEX0->PSM >= PSMT8H && TEX0->PSM <= PSMT4HH)
		return gs_tc_can_preload_size(TEX0->TW, TEX0->TH, rd->preloading);
	return rd->preloading == GS_PRELOAD_FULL
		&& TEX0->TW <= GS_TC_HASH_MAX_TEX_SIZE && TEX0->TH <= GS_TC_HASH_MAX_TEX_SIZE;
}

gs_tc_hash_entry* gs_tc_hash_lookup(gs_tc_hash_cache* c, const gs_tc_hash_read* rd, const GIFRegTEX0* TEX0,
	const GIFRegTEXA* TEXA, bool* paltex, const u32* clut, const int* lod, gs_tc_region region)
{
	gs_tc_hash_key key;
	gs_tc_hash_entry* found;
	gs_tc_hash_entry* e;
	gs_texture* tex;
	GSAlphaMinMax alpha_minmax;
	bool compute_alpha_minmax;
	int tw, th, tlevels, inserted;

	if (!gs_tc_hash_takes(rd, TEX0))
		return NULL;

	/* an index texture's key leaves the palette out */
	gs_tc_hash_make_key(&key, rd, TEX0, TEXA, !*paltex ? clut : NULL, lod, region);
	found = gs_tc_hash_find(c, &key);

	/* A paletted texture seen before with another palette: its index
	 * texture, shared by every palette */
	if (!found && !*paltex && clut && c->auto_index && gs_lm_psm_table[TEX0->PSM].attr.pal > 0)
	{
		gs_tc_hash_key index_key = key;
		gs_tc_hash_entry* indexed;
		index_key.CLUTHash = 0;
		indexed = gs_tc_hash_find(c, &index_key);
		if (indexed && ((gs_texture*)indexed->texture)->m_format == GS_TEX_UNORM8)
		{
			*paltex = true;
			found = indexed;
		}
		else
		{
			u64* first;
			if (c->palette_seen.count >= GS_TC_PALETTE_SEEN_MAX)
				gs_flat_map_clear(&c->palette_seen);
			first = (u64*)gs_flat_map_insert(&c->palette_seen, &index_key,
				gs_key_hash(&index_key, sizeof(index_key)), &inserted);
			if (first && inserted)
				*first = key.CLUTHash;
			else if (first && *first != key.CLUTHash)
				*paltex = true; /* made below as the index texture */
		}
	}

	if (found)
	{
		*paltex = *paltex && ((gs_texture*)found->texture)->m_format == GS_TEX_UNORM8;
		found->refcount++;
		return found;
	}

	/* made and expanded */
	tw = gs_tc_region_has_x(region) ? gs_tc_region_max_x(region) - gs_tc_region_min_x(region) : (1 << TEX0->TW);
	th = gs_tc_region_has_y(region) ? gs_tc_region_max_y(region) - gs_tc_region_min_y(region) : (1 << TEX0->TH);
	tlevels = 1;
	if (lod)
	{
		const int levels = gs_device_mipmap_levels_for_size(tw, th);
		tlevels = rd->mipmap_mode >= GS_MIPMAP_ENABLED ?
			(lod[1] - lod[0] + 1 < levels ? lod[1] - lod[0] + 1 : levels) : -1;
	}
	tex = gs_device_create_texture(g_gs_device_c, tw, th, tlevels, *paltex ? GS_TEX_UNORM8 : GS_TEX_COLOR, false);
	if (!tex)
	{
		if (log_cb)
			log_cb(RETRO_LOG_ERROR, "GS: no %dx%d texture for the hash cache; this draw goes without one.\n", tw, th);
		return NULL;
	}

	/* the alpha range of all but index textures, whose palette may use
	 * few of its colours */
	compute_alpha_minmax = !*paltex;
	alpha_minmax.min = 0;
	alpha_minmax.max = 255;
	gs_tc_preload(rd, TEX0, TEXA, region, *paltex, (GS_TC_TEX*)tex, 0, compute_alpha_minmax ? &alpha_minmax : NULL);
	if (lod)
	{
		const int nmips = lod[1] - lod[0] + 1;
		int mip;
		for (mip = 1; mip < nmips; mip++)
		{
			const GIFRegTEX0 MIP_TEX0 = gs_draw_tex0_layer(rd->q, (u32)(lod[0] + mip));
			GSAlphaMinMax mm;
			gs_tc_preload(rd, &MIP_TEX0, TEXA, gs_tc_region_for_mip(region, (u32)mip), *paltex,
				(GS_TC_TEX*)tex, mip, compute_alpha_minmax ? &mm : NULL);
			if (compute_alpha_minmax)
			{
				if (mm.min < alpha_minmax.min)
					alpha_minmax.min = mm.min;
				if (mm.max > alpha_minmax.max)
					alpha_minmax.max = mm.max;
			}
		}
	}

	if (*paltex)
		key.CLUTHash = 0;
	e = gs_tc_hash_insert(c, &key, (GS_TC_TEX*)tex, &alpha_minmax, compute_alpha_minmax, &inserted);
	if (!e || !inserted)
		gs_device_recycle(g_gs_device_c, tex);
	if (e && !inserted)
	{
		/* An entry there already under the key without the palette, one
		 * not indexed: the draw takes that, as a hit above would */
		*paltex = *paltex && ((gs_texture*)e->texture)->m_format == GS_TEX_UNORM8;
		e->refcount++;
	}
	return e;
}
