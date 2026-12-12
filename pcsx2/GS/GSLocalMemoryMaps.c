/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <string.h>

#include <memalign.h>

#include "GSLocalMemoryMaps.h"
#include "GSOffset.h"
#include "GSPage2Tile.h"
#include "Renderers/Common/GSFlatMap.h"
#include "Renderers/Common/GSKeyHash.h"

int gs_po4_pool_init(gs_po4_pool* pool)
{
	pool->entries = (GSPixelOffset4*)memalign_alloc(32, GS_PO4_POOL * sizeof(GSPixelOffset4));
	gs_po4_pool_clear(pool);
	return pool->entries != NULL;
}

void gs_po4_pool_free(gs_po4_pool* pool)
{
	if (pool->entries)
		memalign_free(pool->entries);
	pool->entries = NULL;
	gs_po4_pool_clear(pool);
}

u64 gs_fzb_key(const GIFRegFRAME* FRAME, const GIFRegZBUF* ZBUF)
{
	/* every field whole: FRAME and ZBUF take any of the six-bit formats,
	 * not only the ones a render target is meant to have */
	return (u64)FRAME->FBP | ((u64)ZBUF->ZBP << 9) | ((u64)FRAME->FBW << 18)
		| ((u64)FRAME->PSM << 24) | ((u64)ZBUF->PSM << 30);
}

u64 gs_fzb_key_for_memory(const GIFRegFRAME* FRAME, const GIFRegZBUF* ZBUF, u32 bytes)
{
	return gs_fzb_key(FRAME, ZBUF) | ((u64)(gs_zbuf_page_for_memory(ZBUF, bytes) >> 9) << 36) | ((u64)(gs_frame_page_for_memory(FRAME, bytes) >> 9) << 37);
}

/* Where a buffer at bp starts, from one at 0, in the units of a row */
static u32 gs_po4_base(u32 psm, u32 bp, u32 bw)
{
	const gs_offset o0 = gs_offset_make(&gs_psm[psm].info, 0, bw, psm);
	const gs_offset ob = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	return (gs_offset_pa(&ob, 0, 0) - gs_offset_pa(&o0, 0, 0)) << (gs_psm[psm].bpp >> 5);
}

static __fi GSPixelOffset4* gs_pixel_offset4_get_memory(gs_po4_pool* pool, const GIFRegFRAME* FRAME,
	const GIFRegZBUF* ZBUF, u32 base[2], u32 bytes)
{
	const u32 fpsm = FRAME->PSM, zpsm = ZBUF->PSM, bw = FRAME->FBW;
	const u32 key = fpsm | (zpsm << 6) | (bw << 12) | ((bytes == 2u * VM_SIZE) << 18);
	GSPixelOffset4* off;
	gs_offset fo, zo, fo0, zo0;
	gs_pa_helper fr, zr;
	int fs, zs, i;
	unsigned n;

	base[0] = gs_po4_base(fpsm, FRAME->FBP << 5, bw);
	base[1] = gs_po4_base(zpsm, ZBUF->ZBP << 5, bw);
	if (bytes == 2u * VM_SIZE && (gs_frame_page_for_memory(FRAME, bytes) & 512u))
		base[0] += ((VM_SIZE / GS_PAGE_SIZE)
					   << (gs_psm[fpsm].info.page_shift_x + gs_psm[fpsm].info.page_shift_y))
				   << (gs_psm[fpsm].bpp >> 5);

	/* The table contains offsets from page zero. Add the upper bank in
	 * its pixel units, then the table's bpp-dependent normalization. */
	if (bytes == 2u * VM_SIZE && (gs_zbuf_page_for_memory(ZBUF, bytes) & 512u))
		base[1] += ((VM_SIZE / GS_PAGE_SIZE)
			<< (gs_psm[zpsm].info.page_shift_x + gs_psm[zpsm].info.page_shift_y)) << (gs_psm[zpsm].bpp >> 5);

	if (pool->count && pool->entries[pool->last].key == key)
		return &pool->entries[pool->last];
	for (n = 0; n < pool->count; n++)
		if (pool->entries[n].key == key)
		{
			pool->last = n;
			return &pool->entries[n];
		}
	if (!pool->entries || pool->count == GS_PO4_POOL)
		return NULL;

	off      = &pool->entries[pool->count];
	off->key = key;
	fs = gs_psm[fpsm].bpp >> 5;
	zs = gs_psm[zpsm].bpp >> 5;

	/* x = 0 on each row, the buffers at 0 */
	fo = gs_offset_make(&gs_psm[fpsm].info, 0, bw, fpsm);
	zo = gs_offset_make(&gs_psm[zpsm].info, 0, bw, zpsm);
	for (i = 0; i < 2048; i++)
	{
		if (bytes == 2u * VM_SIZE)
		{
			gs_pa_memory_helper f, z;
			gs_pa_init_for_memory(&f, &fo, 0, i, bytes);
			gs_pa_init_for_memory(&z, &zo, 0, i, bytes);
			off->row[i].x = (int)(gs_pa_value_for_memory(&f, 0) << fs);
			off->row[i].y = (int)(gs_pa_value_for_memory(&z, 0) << zs);
		}
		else
		{
			off->row[i].x = (int)(gs_offset_pa(&fo, 0, i) << fs);
			off->row[i].y = (int)(gs_offset_pa(&zo, 0, i) << zs);
		}
	}

	/* every fourth x along row 0 of a 2048-wide buffer at 0, from x = 0 */
	fo0 = gs_offset_make(&gs_psm[fpsm].info, 0, 32, fpsm);
	zo0 = gs_offset_make(&gs_psm[zpsm].info, 0, 32, zpsm);
	gs_pa_init(&fr, &fo0, 0, 0);
	gs_pa_init(&zr, &zo0, 0, 0);
	for (i = 0; i < 512; i++)
	{
		/* (a difference that can be negative: shifted unsigned) */
		off->col[i].x = (int)((u32)(gs_pa_value(&fr, i * 4) - gs_pa_value(&fr, 0)) << fs);
		off->col[i].y = (int)((u32)(gs_pa_value(&zr, i * 4) - gs_pa_value(&zr, 0)) << zs);
	}

	pool->last = pool->count++;
	return off;
}

GSPixelOffset4* gs_pixel_offset4_get(gs_po4_pool* pool, const GIFRegFRAME* FRAME, const GIFRegZBUF* ZBUF, u32 base[2])
{
	return gs_pixel_offset4_get_memory(pool, FRAME, ZBUF, base, VM_SIZE);
}

GSPixelOffset4* gs_pixel_offset4_get_for_memory(gs_po4_pool* pool, const GIFRegFRAME* FRAME,
	const GIFRegZBUF* ZBUF, u32 base[2], u32 bytes)
{
	if (bytes != VM_SIZE && bytes != 2u * VM_SIZE)
		return NULL;
	return gs_pixel_offset4_get_memory(pool, FRAME, ZBUF, base, bytes);
}

int gs_p2t_cache_init(gs_p2t_cache* c)
{
	gs_flat_map_init(&c->map, sizeof(u64), sizeof(GSPage2TileMap*));
	memset(&c->tables, 0, sizeof(c->tables));
	c->keys = (unsigned*)malloc(GS_P2T_KEYS * sizeof(unsigned));
	if (!c->keys || !gs_flat_map_reserve(&c->map, GS_P2T_MAPS))
		return 0;
	gs_buddy_init(&c->tables, GS_P2T_SHIFT, 12);
	return 1;
}

static void gs_p2t_table_free(gs_p2t_cache* c, GSPage2TileMap* p2t)
{
	gs_buddy_free(&c->tables, p2t);
}

void gs_p2t_cache_free(gs_p2t_cache* c)
{
	size_t i;
	for (i = 0; i < GS_FLAT_MAP_SLOTS(&c->map); i++)
		if (GS_FLAT_MAP_USED(&c->map, i))
			gs_p2t_table_free(c, *(GSPage2TileMap**)GS_FLAT_MAP_VALUE(&c->map, i));
	gs_flat_map_free(&c->map);
	gs_buddy_deinit(&c->tables);
	free(c->keys);
	c->keys = NULL;
}

/* Frees the maps no texture holds. Taking one out moves entries after it
 * back into its slot (or, past the end, into the last ones), never into
 * a slot already walked: the slot is looked at again. */
static void gs_p2t_evict(gs_p2t_cache* c)
{
	size_t i = 0;
	while (i < GS_FLAT_MAP_SLOTS(&c->map))
	{
		GSPage2TileMap* p2t;
		u64 key;
		if (!GS_FLAT_MAP_USED(&c->map, i))
		{
			i++;
			continue;
		}
		p2t = *(GSPage2TileMap**)GS_FLAT_MAP_VALUE(&c->map, i);
		if (p2t->refs)
		{
			i++;
			continue;
		}
		memcpy(&key, GS_FLAT_MAP_KEY(&c->map, i), sizeof(key));
		gs_flat_map_erase(&c->map, &key, gs_key_hash(&key, sizeof(key)));
		gs_p2t_table_free(c, p2t);
	}
}

GSPage2TileMap* gs_page2tile_map_get(gs_p2t_cache* c, const GIFRegTEX0* TEX0)
{
	const u64 hash = TEX0->U64 & 0x3ffffffffull; /* TBP0 TBW PSM TW TH */
	const size_t key_hash = gs_key_hash(&hash, sizeof(hash));
	GSPage2TileMap** found = (GSPage2TileMap**)gs_flat_map_find(&c->map, &hash, sizeof(hash), key_hash);
	const gs_int2 bs = gs_psm[TEX0->PSM].bs;
	GSPage2TileMap* p2t;
	GSPage2TileMap** slot;
	gs_offset off;
	gs_bn_helper bn;
	unsigned* keys = c->keys;
	u8* block;
	size_t blocks, n = 0, total, bytes;
	int tw, th, bw_blk, bh_blk, inserted;

	if (found)
	{
		(*found)->refs++;
		return *found;
	}

	tw = 1 << TEX0->TW;
	th = 1 << TEX0->TH;
	if (tw < bs.x)
		tw = bs.x;
	if (th < bs.y)
		th = bs.y;
	/* no more than local memory holds */
	if ((u32)(tw * th) > VM_SIZE)
		tw = th = 2048;

	off = gs_offset_make(&gs_psm[TEX0->PSM].info, TEX0->TBP0, TEX0->TBW, TEX0->PSM);
	bw_blk = tw >> off.swz.block_shift_x;
	bh_blk = th >> off.swz.block_shift_y;

	/* A key a block: its page, and y:x, 7 bits each (at most 128x128
	 * tiles, 1024x1024 32bpp in 8x8 blocks), then sorted and merged into
	 * each page's rows (GSPage2Tile.c). A block is 64 pixels at least, so
	 * the scratch holds every texture's. */
	blocks = (size_t)bh_blk * (size_t)bw_blk;
	for (gs_bn_init(&bn, &off, 0, 0); bn.blk_y < bh_blk; gs_bn_next_y(&bn))
		for (; bn.blk_x < bw_blk; gs_bn_next_x(&bn))
		{
			const u32 page = (gs_bn_value(&bn) >> 5) % GS_MAX_PAGES;
			keys[n++] = GS_PAGE2TILE_KEY(page, (bn.blk_y << 7) + bn.blk_x);
		}
	total = gs_page2tile_sort(keys, keys + blocks, n);

	/* the header and its entries in one piece; with no room, the maps no
	 * texture holds make some, and with none still, none (the texture
	 * reads its whole again where it would have read a tile) */
	bytes = sizeof(GSPage2TileMap) + total * sizeof(gs_int2);
	block = (u8*)gs_buddy_alloc(&c->tables, bytes);
	if (!block || gs_flat_map_full(&c->map))
	{
		gs_p2t_evict(c);
		if (!block)
			block = (u8*)gs_buddy_alloc(&c->tables, bytes);
		if (!block || gs_flat_map_full(&c->map))
		{
			if (block)
				gs_buddy_free(&c->tables, block);
			return NULL;
		}
	}
	p2t = (GSPage2TileMap*)block;
	p2t->entries = (const gs_int2*)(block + sizeof(GSPage2TileMap));
	p2t->refs    = 1;
	gs_page2tile_fill(keys, n, GS_MAX_PAGES, (int*)(block + sizeof(GSPage2TileMap)), p2t->first);

	slot = (GSPage2TileMap**)gs_flat_map_insert(&c->map, &hash, key_hash, &inserted);
	*slot = p2t;
	return p2t;
}
