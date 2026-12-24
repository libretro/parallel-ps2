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

/* The same picture on every instruction set: no multiply-adds fused
 * behind the code's back (GCC and Clang get -ffp-contract=off from both
 * build systems) */
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#endif

#include <stdlib.h>
#include <string.h>

#include <memalign.h>

#include "GSTextureCacheSW.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"
#include "../Common/GSBuddy.h"
#include "../HW/GSObjectPool.h"

/* (the scanline drawer's loads) */
#define GS_SW_TEXTURE_ALIGN 32

/* The textures and their pixels come from room made with the cache: the
 * objects from a pool, the pixels from one 64 MiB block in pieces of
 * 4 KiB and up. There are none past either: the cache's textures no draw
 * of this frame uses give theirs up. */
#define GS_SW_PIXELS_SHIFT 26
#define GS_SW_PIXELS_PIECE_SHIFT 12
static gs_object_pool_t s_sw_texture_objects;
static gs_buddy s_sw_pixels;
/* the pieces of s_sw_pixels ever handed out (gs_sw_pixels_clear_handed) */
#define GS_SW_PIXELS_PIECES (1u << (GS_SW_PIXELS_SHIFT - GS_SW_PIXELS_PIECE_SHIFT))
static u32 s_sw_pixels_handed[GS_SW_PIXELS_PIECES / 32];
static unsigned s_sw_room_users;
/* (the cache whose textures give up pixels for another's) */
static gs_sw_texture_cache* s_sw_cache;
static int gs_sw_texture_cache_drop_oldest(gs_sw_texture_cache* c, const gs_sw_texture* keep, int with_pixels);

void gs_sw_texture_room_acquire(void)
{
	if (s_sw_room_users++)
		return;
	gs_object_pool_init(&s_sw_texture_objects, sizeof(gs_sw_texture), GS_SW_TEXTURE_OBJECTS);
	if (!s_sw_pixels.size)
	{
		gs_buddy_init(&s_sw_pixels, GS_SW_PIXELS_SHIFT, GS_SW_PIXELS_PIECE_SHIFT);
		memset(s_sw_pixels_handed, 0, sizeof(s_sw_pixels_handed));
	}
}

int gs_sw_texture_room_holds(const void* p)
{
	const unsigned char* b = (const unsigned char*)p;
	return s_sw_pixels.base && b >= s_sw_pixels.base && b < s_sw_pixels.base + s_sw_pixels.size;
}

void gs_sw_texture_room_release(void)
{
	/* (the pixels' block stays while a texture still has a piece) */
	if (s_sw_room_users && --s_sw_room_users == 0 && !s_sw_pixels.used)
		gs_buddy_deinit(&s_sw_pixels);
}

/* A texture's pixels start all zero: a draw samples past what it read
 * (texture bounds somewhere are wrong), and reads zeros there. Clearing a
 * whole buffer each time one is handed out cost more than anything else
 * the software renderer does with memory: the buffer is sized from TW and
 * TH, and a frame of Ridge Racer V made 22 of 1.4 MB on average while its
 * reads wrote a small part of each. So the room keeps every byte not handed
 * out zero instead. A texture gives its buffer back with the bytes its
 * reads wrote cleared (m_buff_written_lo..hi), and a buffer handed out
 * needs clearing only where the allocator wrote its free-list links (the
 * start of each smallest piece), and in full in a piece never handed out
 * before, whose memory came from the system as it was. The sanitizer
 * build's pieces are each their own allocation: cleared whole. */

static void gs_sw_pixels_clear_handed(u8* p, size_t size)
{
#if GS_BUDDY_SANITIZED
	memset(p, 0, size);
#else
	const size_t piece = (size_t)1 << GS_SW_PIXELS_PIECE_SHIFT;
	size_t i = (size_t)(p - s_sw_pixels.base) >> GS_SW_PIXELS_PIECE_SHIFT;
	u8* q;
	for (q = p; q < p + size; q += piece, i++)
	{
		if (s_sw_pixels_handed[i >> 5] & (1u << (i & 31)))
			memset(q, 0, GS_BUDDY_LINK_BYTES);
		else
		{
			s_sw_pixels_handed[i >> 5] |= 1u << (i & 31);
			memset(q, 0, piece);
		}
	}
#endif
}

/* size bytes for t's pixels, all zero: with none, the oldest of the
 * cache's other textures no draw of this frame uses give theirs up */
static void* gs_sw_pixels_alloc(size_t size, gs_sw_texture* t)
{
	void* p;
	while (!(p = gs_buddy_alloc(&s_sw_pixels, size)) && s_sw_cache
		&& gs_sw_texture_cache_drop_oldest(s_sw_cache, t, 1))
		;
	if (p)
	{
		gs_sw_pixels_clear_handed((u8*)p, size);
		t->m_buff_written_lo = t->m_buff_written_hi = 0;
	}
	return p;
}

/* t's pixels back to the room, what its reads wrote cleared */
static void gs_sw_pixels_give_back(gs_sw_texture* t)
{
	if (!t->m_buff)
		return;
#if !GS_BUDDY_SANITIZED
	if (t->m_buff_written_hi > t->m_buff_written_lo)
		memset((u8*)t->m_buff + t->m_buff_written_lo, 0, t->m_buff_written_hi - t->m_buff_written_lo);
#endif
	gs_buddy_free(&s_sw_pixels, t->m_buff);
	t->m_buff = NULL;
	t->m_buff_written_lo = t->m_buff_written_hi = 0;
}

/* Whether TEX0's texture spans more than one page */
static int gs_sw_tex0_repeating(const GIFRegTEX0* TEX0)
{
	if (TEX0->TBW < 2)
	{
		if (TEX0->PSM == PSMT8)
			return TEX0->TW > 7 || TEX0->TH > 6;
		if (TEX0->PSM == PSMT4)
			return TEX0->TW > 7 || TEX0->TH > 7;
	}
	return ((u32)TEX0->TBW << 6u) < (1u << TEX0->TW);
}

void gs_sw_texture_pages(gs_page_looper* out, const gs_sw_texture* t, int l, int top, int r, int b)
{
	gs_offset_page_looper(out, &t->m_offset, l, top, r, b);
	out->first = (int)(t->m_bank * GS_MAX_PAGES);
}

/* What a texture is, from TEX0: the rest as a new one has it */
static void gs_sw_texture_set(gs_sw_texture* t, u32 tw0, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA, u32 bank)
{
	const gs_psm_attr* psm = &gs_psm[TEX0->PSM];

	t->m_TEX0     = *TEX0;
	t->m_TEXA     = *TEXA;
	t->m_tw       = tw0;
	t->m_bank     = bank;
	t->m_age      = 0;
	t->m_complete = 0;
	gs_page2tile_map_put(t->m_p2t);
	t->m_p2t      = NULL;
	/* (one row at least 32 bytes: the smallest block the buffer is made
	 * of) */
	if (t->m_tw == 0)
	{
		const u32 least = psm->pal == 0 ? 3 : 5;
		t->m_tw         = TEX0->TW > least ? TEX0->TW : least;
	}

	memset(t->m_valid, 0, sizeof(t->m_valid));
	t->m_sharedbits = gs_util_shared_bits_ptr(TEX0->PSM);
	t->m_offset     = gs_offset_make(&psm->info, TEX0->TBP0, TEX0->TBW, TEX0->PSM);
	gs_sw_texture_pages(&t->m_pages, t, 0, 0, 1 << TEX0->TW, 1 << TEX0->TH);

	/* (repeating mode always works, only slightly slower) */
	t->m_repeating = (u8)gs_sw_tex0_repeating(TEX0);
	if (t->m_repeating)
		t->m_p2t = gs_sw_texture_page2tile(TEX0);
}

gs_sw_texture* gs_sw_texture_new_empty(void)
{
	gs_sw_texture* t = (gs_sw_texture*)gs_object_pool_take(&s_sw_texture_objects, sizeof(*t));
	if (t)
		memset(t, 0, sizeof(*t));
	return t;
}

static gs_sw_texture* gs_sw_texture_new_bank(u32 tw0, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA, u32 bank)
{
	gs_sw_texture* t = gs_sw_texture_new_empty();
	if (t)
		gs_sw_texture_set(t, tw0, TEX0, TEXA, bank);
	return t;
}

gs_sw_texture* gs_sw_texture_new(u32 tw0, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	return gs_sw_texture_new_bank(tw0, TEX0, TEXA, 0);
}

void gs_sw_texture_reset(gs_sw_texture* t, u32 tw0, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA)
{
	gs_sw_texture_set(t, tw0, TEX0, TEXA, 0);
}

void gs_sw_texture_free(gs_sw_texture* t)
{
	if (!t)
		return;
	gs_page2tile_map_put(t->m_p2t);
	gs_sw_pixels_give_back(t);
	gs_object_pool_give(&s_sw_texture_objects, t);
}

int gs_sw_texture_update(gs_sw_texture* t, int left, int top, int right, int bottom)
{
	const gs_psm_attr* psm;
	gs_bn_helper bn;
	size_t buff_size;
	u8* dst;
	int shift, tw, th, block_pitch, blk_right, blk_bottom;
	int blocks_read = 0;
	const u32 bank_block = t->m_bank * GS_MAX_BLOCKS;
	u32 pitch;

	if (t->m_complete)
		return 1;

	psm   = &gs_psm[t->m_TEX0.PSM];
	shift = psm->pal == 0 ? 2 : 0;
	tw    = 1 << t->m_TEX0.TW;
	th    = 1 << t->m_TEX0.TH;
	if (tw < psm->bs.x)
		tw = psm->bs.x;
	if (th < psm->bs.y)
		th = psm->bs.y;

	/* out to whole blocks */
	left   &= ~(psm->bs.x - 1);
	top    &= ~(psm->bs.y - 1);
	right   = (right + psm->bs.x - 1) & ~(psm->bs.x - 1);
	bottom  = (bottom + psm->bs.y - 1) & ~(psm->bs.y - 1);

	/* (lame, but better than nothing) */
	if (left == 0 && top == 0 && right == tw && bottom == th)
		t->m_complete = 1;

	/* The buffer's size follows the row pitch (m_tw and the format) and
	 * the height: a buffer kept through a reset for another layout is
	 * made again, its contents gone with it. */
	buff_size = ((size_t)(1 << t->m_tw) << shift) * (size_t)th * 4;
	if (t->m_buff && t->m_buff_size != buff_size)
	{
		gs_sw_pixels_give_back(t);
		memset(t->m_valid, 0, sizeof(t->m_valid));
	}
	if (!t->m_buff)
	{
		/* (all zero: gs_sw_pixels_alloc) */
		t->m_buff = gs_sw_pixels_alloc(buff_size, t);
		if (!t->m_buff)
			return 0;
		t->m_buff_size = buff_size;
	}

	pitch       = (u32)(1 << t->m_tw) << shift;
	dst         = (u8*)t->m_buff + pitch * top;
	block_pitch = (int)pitch * psm->bs.y;
	shift      += t->m_offset.swz.block_shift_x;
	blk_bottom  = bottom >> t->m_offset.swz.block_shift_y;
	blk_right   = right >> t->m_offset.swz.block_shift_x;

	for (gs_bn_init(&bn, &t->m_offset, left, top); bn.blk_y < blk_bottom; gs_bn_next_y(&bn), dst += block_pitch)
	{
		for (; bn.blk_x < blk_right; gs_bn_next_x(&bn))
		{
			const u32 block = gs_bn_value(&bn);
			/* repeating: the tile's bit; else the block's */
			const u32 i     = t->m_repeating ? (u32)((bn.blk_y << 7) + bn.blk_x) : block;
			const u32 row   = i >> 5;
			const u32 col   = 1u << (i & 31);

			if (!(t->m_valid[row] & col))
			{
				t->m_valid[row] |= col;
				gs_sw_texture_read_block(t->m_TEX0.PSM, bank_block + block, &dst[bn.blk_x << shift], (int)pitch, &t->m_TEXA);
				blocks_read = 1;
			}
		}
	}
	/* (the rows from top to bottom hold every block written: cleared when
	 * the buffer is given back) */
	if (blocks_read)
	{
		const size_t lo = (size_t)pitch * (size_t)top;
		const size_t hi = (size_t)pitch * (size_t)bottom < t->m_buff_size ? (size_t)pitch * (size_t)bottom : t->m_buff_size;
		if (t->m_buff_written_hi == t->m_buff_written_lo)
		{
			t->m_buff_written_lo = lo;
			t->m_buff_written_hi = hi;
		}
		else
		{
			if (lo < t->m_buff_written_lo)
				t->m_buff_written_lo = lo;
			if (hi > t->m_buff_written_hi)
				t->m_buff_written_hi = hi;
		}
	}
	return 1;
}

/* ---- the cache ---- */

/* Each page the looper covers, once, in the C++ loopPages' order */
#define GS_SW_FOR_PAGES_BEGIN(looper, page)                              \
	{                                                                    \
		gs_page_rows rows_;                                              \
		u32 start_, end_, pos_;                                          \
		u32 touched_[2 * GS_MAX_PAGES / 32];                             \
		memset(touched_, 0, sizeof(touched_));                           \
		gs_page_rows_init(&rows_, looper);                               \
		while (gs_page_rows_next(&rows_, &start_, &end_))                \
			for (pos_ = start_; pos_ < end_; pos_++)                     \
			{                                                            \
				const u32 page = pos_ % (u32)(looper)->space + (u32)(looper)->first; \
				if ((looper)->slow)                                      \
				{                                                        \
					if (touched_[page / 32] & (1u << (page % 32)))       \
						continue;                                        \
					touched_[page / 32] |= 1u << (page % 32);            \
				}                                                        \
				{
#define GS_SW_FOR_PAGES_END \
				}           \
			}               \
	}

/* (the page lists' arrays, made now) */
#define GS_SW_PAGE_LIST_HEAP_SIZE (4 * 1024 * 1024)

void gs_sw_texture_cache_init(gs_sw_texture_cache* c)
{
	u32 i;
	const int heap = gs_fast_list_heap_init(&c->heap, GS_SW_PAGE_LIST_HEAP_SIZE);
	gs_sw_texture_room_acquire();
	c->count        = 0;
	c->finish_draws = NULL;
	c->draw_uses    = NULL;
	c->ctx          = NULL;
	s_sw_cache      = c;
	for (i = 0; i < 2 * GS_MAX_PAGES; i++)
	{
		gs_fast_list_init(&c->map[i], sizeof(gs_sw_texture*));
		if (heap)
			gs_fast_list_use_heap(&c->map[i], &c->heap);
	}
}

void gs_sw_texture_cache_free(gs_sw_texture_cache* c)
{
	gs_sw_texture_cache_remove_all(c);
	if (s_sw_cache == c)
		s_sw_cache = NULL;
	gs_sw_texture_room_release();
	gs_fast_list_heap_free(&c->heap);
}

/* Takes t out of the textures, the last into its place */
static void gs_sw_texture_cache_unlist(gs_sw_texture_cache* c, gs_sw_texture* t)
{
	const u32 i              = t->m_index;
	c->textures[i]           = c->textures[--c->count];
	c->textures[i]->m_index  = i;
}

static gs_sw_texture* gs_sw_list_texture(const gs_fast_list* l, u16 index)
{
	return *(gs_sw_texture* const*)gs_fast_list_data(l, index);
}

gs_sw_texture* gs_sw_texture_cache_lookup(gs_sw_texture_cache* c, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA,
	u32 tw0)
{
	return gs_sw_texture_cache_lookup_bank(c, TEX0, TEXA, tw0, 0);
}

gs_sw_texture* gs_sw_texture_cache_lookup_bank(gs_sw_texture_cache* c, const GIFRegTEX0* TEX0, const GIFRegTEXA* TEXA,
	u32 tw0, u32 bank)
{
	const gs_psm_attr* psm = &gs_psm[TEX0->PSM];
	gs_fast_list* m;
	gs_sw_texture* t;
	u16 i;

	/* the cache lays a texture out at most 1024 texels a side */
	if (TEX0->TW > 10 || TEX0->TH > 10)
		return NULL;

	m = &c->map[(TEX0->TBP0 >> 5) + bank * GS_MAX_PAGES];
	for (i = gs_fast_list_first(m); i; i = gs_fast_list_next(m, i))
	{
		t = gs_sw_list_texture(m, i);
		/* (in the one half, as the page it is listed at may be a wrap's) */
		if (t->m_bank != bank)
			continue;
		/* TBP0 TBW PSM TW TH */
		if (((TEX0->U32[0] ^ t->m_TEX0.U32[0]) | ((TEX0->U32[1] ^ t->m_TEX0.U32[1]) & 3)) != 0)
			continue;
		if ((psm->trbpp == 16 || psm->trbpp == 24) && TEX0->TCC && TEXA->U64 != t->m_TEXA.U64)
			continue;
		if (tw0 != 0 && t->m_tw != tw0)
			continue;
		gs_fast_list_move_front(m, i);
		t->m_age = 0;
		return t;
	}

	/* (with none left, the oldest no draw of this frame uses gives way) */
	while ((c->count == GS_SW_TEXTURE_OBJECTS || !(t = gs_sw_texture_new_bank(tw0, TEX0, TEXA, bank))))
		if (!gs_sw_texture_cache_drop_oldest(c, NULL, 0))
			return NULL;
	t->m_index                = c->count;
	c->textures[c->count++] = t;

	GS_SW_FOR_PAGES_BEGIN(&t->m_pages, page)
		t->m_erase_it[page % GS_MAX_PAGES] = gs_fast_list_insert_front(&c->map[page], &t);
	GS_SW_FOR_PAGES_END
	return t;
}

/* The blocks of the page in t are read again at its next update */
static void gs_sw_texture_invalidate_page(gs_sw_texture* t, u32 page)
{
	page %= GS_MAX_PAGES; /* (in its half) */
	if (t->m_repeating && !t->m_p2t)
		memset(t->m_valid, 0, sizeof(t->m_valid)); /* (no tile map: every tile) */
	else if (t->m_repeating)
	{
		const gs_int2* j  = t->m_p2t->entries + t->m_p2t->first[page];
		const gs_int2* je = t->m_p2t->entries + t->m_p2t->first[page + 1];
		for (; j != je; j++)
			t->m_valid[j->x] &= (u32)j->y;
	}
	else
		t->m_valid[page] = 0;
	t->m_complete = 0;
}

void gs_sw_texture_cache_invalidate_pages(gs_sw_texture_cache* c, const gs_page_looper* pages, u32 psm)
{
	GS_SW_FOR_PAGES_BEGIN(pages, page)
		const gs_fast_list* m = &c->map[page];
		u16 i;
		for (i = gs_fast_list_first(m); i; i = gs_fast_list_next(m, i))
		{
			gs_sw_texture* t = gs_sw_list_texture(m, i);
			if (gs_util_has_shared_bits_ptr(psm, t->m_sharedbits))
				gs_sw_texture_invalidate_page(t, page);
		}
	GS_SW_FOR_PAGES_END
}

void gs_sw_texture_cache_invalidate_page(gs_sw_texture_cache* c, u32 page)
{
	const gs_fast_list* m = &c->map[page];
	u16 i;
	for (i = gs_fast_list_first(m); i; i = gs_fast_list_next(m, i))
		gs_sw_texture_invalidate_page(gs_sw_list_texture(m, i), page);
}

void gs_sw_texture_cache_remove_all(gs_sw_texture_cache* c)
{
	u32 i;
	for (i = 0; i < c->count; i++)
		gs_sw_texture_free(c->textures[i]);
	c->count = 0;
	for (i = 0; i < 2 * GS_MAX_PAGES; i++)
		gs_fast_list_clear(&c->map[i]);
}

static void gs_sw_texture_cache_drop(gs_sw_texture_cache* c, gs_sw_texture* t)
{
	gs_sw_texture_cache_unlist(c, t);
	GS_SW_FOR_PAGES_BEGIN(&t->m_pages, page)
		gs_fast_list_erase(&c->map[page], t->m_erase_it[page % GS_MAX_PAGES]);
	GS_SW_FOR_PAGES_END
	gs_sw_texture_free(t);
}

/* The oldest texture no draw of this frame uses (a lookup makes its age
 * 0, and the frame's draws all finish before ages go up), but keep, and
 * with_pixels one that has some: gone. With none, the frame's draws
 * finished, one the draw being made does not use. Zero with none. */
static int gs_sw_texture_cache_drop_oldest(gs_sw_texture_cache* c, const gs_sw_texture* keep, int with_pixels)
{
	gs_sw_texture* oldest = NULL;
	u32 i;
	for (i = 0; i < c->count; i++)
	{
		gs_sw_texture* const t = c->textures[i];
		if (t->m_age > 0 && t != keep && (!with_pixels || t->m_buff) && (!oldest || t->m_age > oldest->m_age))
			oldest = t;
	}
	if (!oldest && c->finish_draws)
	{
		c->finish_draws(c->ctx);
		for (i = 0; i < c->count && !oldest; i++)
		{
			gs_sw_texture* const t = c->textures[i];
			if (t != keep && (!with_pixels || t->m_buff) && !c->draw_uses(c->ctx, t))
				oldest = t;
		}
	}
	if (!oldest)
		return 0;
	gs_sw_texture_cache_drop(c, oldest);
	return 1;
}

void gs_sw_texture_cache_inc_age(gs_sw_texture_cache* c)
{
	u32 i;
	/* (downwards: a texture taken out has the last moved into its place) */
	for (i = c->count; i-- > 0;)
	{
		gs_sw_texture* const t = c->textures[i];
		if (++t->m_age > 10)
			gs_sw_texture_cache_drop(c, t);
	}
}
