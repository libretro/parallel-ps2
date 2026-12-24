/* The software renderer's texture cache (GS/Renderers/SW/GSTextureCacheSW.c)
 * against the hash the C++ GSTextureCacheSW gave (the command line), with
 * local memory a block reader that hashes what it is asked for: scenario.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/GSUtil.h"
#include "GS/GSPsm.h"
#include "GS/GSLocalMemoryMaps.h"
#include "GS/Renderers/Common/GSFlatMap.h"
#include "GS/Renderers/SW/GSTextureCacheSW.h"
#include "GS/Renderers/HW/GSObjectPool.h"
#include "fake.h"

static gs_p2t_cache sc_p2t;

/* (the renderer's side, when a frame's textures fill the room) */
static int sc_finished;
static const gs_sw_texture* sc_in_draw;
static void sc_finish_draws(void* ctx)
{
	(void)ctx;
	sc_finished++;
}
static int sc_draw_uses(void* ctx, const gs_sw_texture* t)
{
	(void)ctx;
	return t == sc_in_draw;
}

void gs_sw_texture_read_block(u32 psm, u32 bp, u8* dst, int dstpitch, const GIFRegTEXA* TEXA)
{
	(void)psm;
	fk_read(bp, dst, dstpitch, TEXA->U64);
}

GSPage2TileMap* gs_sw_texture_page2tile(const GIFRegTEX0* TEX0)
{
	return gs_page2tile_map_get(&sc_p2t, TEX0);
}

typedef gs_sw_texture_cache* CACHE;
typedef gs_sw_texture TEX;
static gs_sw_texture_cache* c_new(void)
{
	gs_sw_texture_cache* c = (gs_sw_texture_cache*)malloc(sizeof(*c));
	gs_sw_texture_cache_init(c);
	return c;
}
static void c_free(gs_sw_texture_cache* c)
{
	gs_sw_texture_cache_free(c);
	free(c);
}
#define C_NEW() c_new()
#define C_FREE(c) c_free(c)
#define LOOKUP(c, t0, ta, tw) gs_sw_texture_cache_lookup(c, t0, ta, tw)
#define INVALIDATE_PAGES(c, p, psm) gs_sw_texture_cache_invalidate_pages(c, p, psm)
#define INVALIDATE_PAGE(c, p) gs_sw_texture_cache_invalidate_page(c, p)
#define REMOVE_ALL(c) gs_sw_texture_cache_remove_all(c)
#define INC_AGE(c) gs_sw_texture_cache_inc_age(c)
#define COUNT(c) (c)->count
#define T_UPDATE(t, l, tp, r, b) gs_sw_texture_update(t, l, tp, r, b)
#define T_NEW(tw, t0, ta) gs_sw_texture_new(tw, t0, ta)
#define T_RESET(t, tw, t0, ta) gs_sw_texture_reset(t, tw, t0, ta)
#define T_FREE(t) gs_sw_texture_free(t)
#define ROOM_ACQUIRE() gs_sw_texture_room_acquire()
#define ROOM_RELEASE() gs_sw_texture_room_release()

#include "scenario.h"

int main(int argc, char** argv)
{
	unsigned long long h;

	gs_util_init();
	if (!gs_p2t_cache_init(&sc_p2t))
		return 1;
	scenario();
	h = fk_hash;
	printf("gstexcachesw: %016llx\n", h);
	{
		/* the hardware renderer's texture, its pixels from the cache's
		 * block, outlives the cache: the block stays for it */
		GIFRegTEX0 t0;
		GIFRegTEXA ta;
		gs_sw_texture_cache* c = c_new();
		gs_sw_texture* t;
		t0.U64 = 0;
		t0.PSM = PSMCT32;
		t0.TBW = 4;
		t0.TW  = 8;
		t0.TH  = 8;
		ta.U64 = 0;
		t      = gs_sw_texture_new(0, &t0, &ta);
		gs_sw_texture_update(t, 0, 0, 256, 256);
		c_free(c);
		memset(t->m_buff, 0x5A, t->m_buff_size);
		gs_sw_texture_free(t);
		c = c_new();
		c_free(c);
	}
	{
		/* a repeating texture (wider than its buffer) holds its map, and
		 * gives it back when it is made something else and when it goes */
		GIFRegTEX0 t0;
		GIFRegTEXA ta;
		gs_sw_texture* t;
		GSPage2TileMap* m;
		t0.U64 = 0;
		t0.PSM = PSMCT32;
		t0.TBW = 1;
		t0.TW  = 8;
		t0.TH  = 6;
		ta.U64 = 0;
		t      = gs_sw_texture_new(0, &t0, &ta);
		m      = t->m_p2t;
		if (!t->m_repeating || !m || m->refs != 1)
		{
			printf("FAIL: a repeating texture holds no map\n");
			return 1;
		}
		t0.TBW = 8;
		gs_sw_texture_reset(t, 0, &t0, &ta);
		if (m->refs != 0 || t->m_p2t)
		{
			printf("FAIL: a reset texture kept its map\n");
			return 1;
		}
		t0.TBW = 1;
		gs_sw_texture_reset(t, 0, &t0, &ta);
		gs_sw_texture_free(t);
	}

	{
		/* The room the textures come from: made by its first user, the
		 * cache or the hardware renderer's CPU draws, and kept by either
		 * while the other comes and goes, then let go by the last (the
		 * pixels' block only once no texture has a piece). Sanitized,
		 * there is none. */
		GIFRegTEX0 t0;
		GIFRegTEXA ta;
		gs_sw_texture* a;
		gs_sw_texture* b;
		gs_sw_texture_cache* c;
		const int pooled = !GS_OBJECT_POOL_SANITIZED;
		t0.U64 = 0;
		t0.PSM = PSMCT32;
		t0.TBW = 4;
		t0.TW  = 6;
		t0.TH  = 6;
		ta.U64 = 0;

		a = gs_sw_texture_new_empty();
		if (!a || a->m_buff || a->m_p2t || a->m_tw || a->m_complete)
		{
			printf("FAIL: an empty texture is not empty\n");
			return 1;
		}
		gs_sw_texture_reset(a, 0, &t0, &ta);
		gs_sw_texture_update(a, 0, 0, 64, 64);
		if (gs_sw_texture_room_holds(a->m_buff))
		{
			printf("FAIL: pixels from a room nobody made\n");
			return 1;
		}
		gs_sw_texture_free(a);

		/* (a cache alone makes it, and lets it go) */
		c = c_new();
		a = gs_sw_texture_new(0, &t0, &ta);
		gs_sw_texture_update(a, 0, 0, 64, 64);
		if (gs_sw_texture_room_holds(a->m_buff) != pooled)
		{
			printf("FAIL: a cache without the room\n");
			return 1;
		}
		gs_sw_texture_free(a);
		c_free(c);

		/* (a release too many is no user, and the room is made again) */
		gs_sw_texture_room_release();
		gs_sw_texture_room_acquire();
		a = gs_sw_texture_new_empty();
		gs_sw_texture_reset(a, 0, &t0, &ta);
		gs_sw_texture_update(a, 0, 0, 64, 64);
		{
			/* the room's bounds: nothing a block's size off a piece */
			const uintptr_t p = (uintptr_t)a->m_buff;
			const uintptr_t far = (uintptr_t)1 << 26;
			int mine = 0;
			void* heap = malloc(64);
			mine = gs_sw_texture_room_holds((const void*)(p - far)) || gs_sw_texture_room_holds((const void*)(p + far)) ||
				gs_sw_texture_room_holds(heap) || gs_sw_texture_room_holds(&mine);
			free(heap);
			if (mine)
			{
				printf("FAIL: the room holds what it does not\n");
				return 1;
			}
		}
		c = c_new();
		c_free(c);
		b = gs_sw_texture_new(0, &t0, &ta);
		gs_sw_texture_update(b, 0, 0, 64, 64);
		if (gs_sw_texture_room_holds(a->m_buff) != pooled || gs_sw_texture_room_holds(b->m_buff) != pooled)
		{
			printf("FAIL: the room not kept for its user while a cache came and went\n");
			return 1;
		}
		gs_sw_texture_free(b);
		gs_sw_texture_room_release();
		if (gs_sw_texture_room_holds(a->m_buff) != pooled)
		{
			printf("FAIL: the pixels' block let go under a texture\n");
			return 1;
		}
		memset(a->m_buff, 0x5A, a->m_buff_size);
		gs_sw_texture_free(a);

		gs_sw_texture_room_acquire();
		gs_sw_texture_room_acquire();
		gs_sw_texture_room_release();
		a = gs_sw_texture_new(0, &t0, &ta);
		gs_sw_texture_update(a, 0, 0, 64, 64);
		if (gs_sw_texture_room_holds(a->m_buff) != pooled)
		{
			printf("FAIL: the room let go with a user left\n");
			return 1;
		}
		gs_sw_texture_free(a);
		gs_sw_texture_room_release();
		gs_sw_texture_room_release();
		a = gs_sw_texture_new(0, &t0, &ta);
		gs_sw_texture_update(a, 0, 0, 64, 64);
		if (gs_sw_texture_room_holds(a->m_buff))
		{
			printf("FAIL: the room kept with no user\n");
			return 1;
		}
		gs_sw_texture_free(a);
	}

	{
		/* One TEX0 in each half of expanded memory is two textures: each
		 * reads its own half's blocks, and only a write to its own half's
		 * pages has it read again. */
		gs_sw_texture_cache* c = c_new();
		gs_sw_texture* half[2];
		gs_page_looper pages;
		GIFRegTEX0 t0;
		GIFRegTEXA ta;
		int bad = 0;
		u32 tw, at;
		ta.U64  = 0;
		t0.U64  = 0;
		t0.TBP0 = 180 * 32;
		t0.PSM  = PSMCT32;
		t0.TBW  = 10;
		t0.TH   = 9;
		/* (512 wide keeps blocks by page, 1024, past TBW, by tile) */
		for (tw = 9; tw <= 10; tw++)
		{
			t0.TW = tw;
			at    = tw == 9 ? 180 : 0;
			half[0] = gs_sw_texture_cache_lookup_bank(c, &t0, &ta, 0, 0);
			half[1] = gs_sw_texture_cache_lookup_bank(c, &t0, &ta, 0, 1);
			bad |= half[0] == half[1] || gs_sw_texture_cache_lookup_bank(c, &t0, &ta, 0, 1) != half[1];
			gs_sw_texture_update(half[0], 0, 0, 64, 32);
			gs_sw_texture_update(half[1], 0, 0, 64, 32);
			bad |= *(u32*)half[0]->m_buff != 180 * 32 || *(u32*)half[1]->m_buff != GS_MAX_BLOCKS + 180 * 32;
			gs_sw_texture_pages(&pages, half[1], 0, 0, 64, 32);
			gs_sw_texture_cache_invalidate_pages(c, &pages, PSMCT32);
			bad |= !(half[0]->m_valid[at] & 1) || (half[1]->m_valid[at] & 1);
		}
		c_free(c);
		if (bad)
		{
			printf("FAIL: textures in the two halves of expanded memory\n");
			return 1;
		}
	}

	{
		/* Past the room there is none: the oldest texture no draw of
		 * this frame uses (a lookup makes it 0) gives way, objects and
		 * pixels alike, and with every one in use, none. */
		gs_sw_texture_cache* c = c_new();
		gs_sw_texture* kept;
		gs_sw_texture* t;
		GIFRegTEX0 t0;
		GIFRegTEXA ta;
		u32 i;
		int bad = 0;
		ta.U64 = 0;
		t0.U64 = 0;
		t0.PSM = PSMCT32;
		t0.TBW = 1;
		t0.TW  = 3;
		t0.TH  = 3;
		for (i = 0; i < GS_SW_TEXTURE_OBJECTS; i++)
		{
			t0.TBP0 = i * 8;
			bad |= !gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		}
		t0.TBP0 = GS_SW_TEXTURE_OBJECTS * 8;
		bad |= c->count != GS_SW_TEXTURE_OBJECTS || gs_sw_texture_cache_lookup(c, &t0, &ta, 0) != NULL;
		/* the fifth two frames old, the rest one: the fifth goes */
		gs_sw_texture_cache_inc_age(c);
		for (i = 0; i < GS_SW_TEXTURE_OBJECTS; i++)
		{
			t0.TBP0 = i * 8;
			if (i != 5)
				gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		}
		gs_sw_texture_cache_inc_age(c);
		t0.TBP0 = 0;
		kept = gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		t0.TBP0 = GS_SW_TEXTURE_OBJECTS * 8;
		t = gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		bad |= !t || c->count != GS_SW_TEXTURE_OBJECTS;
		for (i = 0; i < c->count; i++)
			bad |= c->textures[i]->m_TEX0.TBP0 == 5 * 8;
		t0.TBP0 = 0;
		bad |= gs_sw_texture_cache_lookup(c, &t0, &ta, 0) != kept;
		if (bad)
		{
			printf("FAIL: textures past the room\n");
			return 1;
		}
		gs_sw_texture_cache_remove_all(c);

		/* an old texture with no pixels, which giving way gains nothing */
		t0.TBP0 = 0x3000;
		kept = gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		gs_sw_texture_cache_inc_age(c);
		/* 1024x1024 at 4 bytes, laid out for the drawer: a few fill the
		 * pixels' block, and the one past them has none */
		t0.TBW = 16;
		t0.TW  = 10;
		t0.TH  = 10;
		for (i = 0; i < 64; i++)
		{
			t0.TBP0 = i * 32;
			t = gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
			if (!t || !gs_sw_texture_update(t, 0, 0, 8, 8))
				break;
		}
		bad |= i < 2 || i == 64 || !t || t->m_buff != NULL;
		/* a frame on, it takes the pixels of the oldest */
		gs_sw_texture_cache_inc_age(c);
		t = gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		bad |= !t || !gs_sw_texture_update(t, 0, 0, 8, 8) || c->count != i + 1 || kept->m_index >= c->count
			|| c->textures[kept->m_index] != kept;
		/* every one used this frame: with the frame's draws finished,
		 * one the draw being made does not use gives way, never one it
		 * does */
		c->finish_draws = sc_finish_draws;
		c->draw_uses    = sc_draw_uses;
		sc_in_draw      = t;
		for (i = 0; i < c->count; i++)
			c->textures[i]->m_age = 0; /* (all looked up this frame) */
		t0.TBP0 = 0x2000;
		t = gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		bad |= !t || sc_finished != 0;
		{
			gs_sw_texture* const used = (gs_sw_texture*)sc_in_draw;
			bad |= !gs_sw_texture_update(t, 0, 0, 8, 8) || sc_finished == 0 || used->m_index >= c->count
				|| c->textures[used->m_index] != used || !used->m_buff;
		}
		c->finish_draws = NULL;
		c->draw_uses    = NULL;
		if (bad)
		{
			printf("FAIL: pixels past the room\n");
			return 1;
		}
		c_free(c);
	}

	{
		/* Page-to-tile maps past their block, every one held: none, and
		 * a texture with none reads its every tile again */
		static GSPage2TileMap* held[GS_P2T_MAPS];
		gs_sw_texture_cache* c = c_new();
		GIFRegTEX0 t0;
		GIFRegTEXA ta;
		gs_sw_texture* t;
		u32 i, n;
		int bad = 0;
		t0.U64 = 0;
		ta.U64 = 0;
		t0.PSM = PSMCT32;
		t0.TBW = 1;
		t0.TW  = 10;
		t0.TH  = 10;
		for (n = 0; n < GS_P2T_MAPS; n++)
		{
			t0.TBP0 = n;
			if (!(held[n] = gs_page2tile_map_get(&sc_p2t, &t0)))
				break;
		}
		bad |= n < 2 || n == GS_P2T_MAPS || sc_p2t.tables.used > sc_p2t.tables.size;
		t0.TBP0 = 0x3fff;
		t = gs_sw_texture_cache_lookup(c, &t0, &ta, 0);
		bad |= !t || !t->m_repeating || t->m_p2t != NULL;
		if (t)
		{
			memset(t->m_valid, 0xff, sizeof(t->m_valid));
			gs_sw_texture_cache_invalidate_page(c, (t0.TBP0 >> 5) % GS_MAX_PAGES);
			for (i = 0; i < GS_MAX_PAGES; i++)
				bad |= t->m_valid[i] != 0;
		}
		gs_sw_texture_cache_remove_all(c);
		for (i = 0; i < n; i++)
			gs_page2tile_map_put(held[i]);
		t0.TBP0 = 0x3fff;
		held[0] = gs_page2tile_map_get(&sc_p2t, &t0);
		bad |= held[0] == NULL;
		gs_page2tile_map_put(held[0]);
		if (bad)
		{
			printf("FAIL: page-to-tile maps past their block\n");
			return 1;
		}
		c_free(c);
	}

	/* every texture gave its maps back */
	{
		size_t i;
		int held = 0;
		for (i = 0; i < GS_FLAT_MAP_SLOTS(&sc_p2t.map); i++)
			if (GS_FLAT_MAP_USED(&sc_p2t.map, i))
				held |= (*(GSPage2TileMap**)GS_FLAT_MAP_VALUE(&sc_p2t.map, i))->refs != 0;
		if (held)
		{
			printf("FAIL: a page-to-tile map still held\n");
			return 1;
		}
	}
	{
		/* A buffer is all zero when handed out, outside what its texture's
		 * reads wrote: the room clears only what reads wrote when one is
		 * given back, and the allocator's links when one is handed out
		 * (GSTextureCacheSW.c). Textures of every size come and go in no
		 * order, so pieces split, merge and come back; every byte outside
		 * the rows a texture's reads wrote must still be zero, the reads
		 * leaving each block's number in its first bytes. */
		enum { ZT_LIVE = 24, ZT_ROUNDS = 3000 };
		static const u32 zt_psm[3] = { PSMCT32, PSMCT16, PSMT8 };
		gs_sw_texture_cache* c = c_new();
		gs_sw_texture* live[ZT_LIVE];
		unsigned long long rng = 0x9E3779B97F4A7C15ull;
		int round, k, bad = 0;
		memset(live, 0, sizeof(live));
		for (round = 0; round < ZT_ROUNDS && !bad; round++)
		{
			GIFRegTEX0 t0;
			GIFRegTEXA ta;
			gs_sw_texture* t;
			size_t i;
			int tw, th, l, tp;
			rng = rng * 6364136223846793005ull + 1442695040888963407ull;
			k = (int)((rng >> 33) % ZT_LIVE);
			if (live[k])
			{
				gs_sw_texture_free(live[k]);
				live[k] = NULL;
				continue;
			}
			t0.U64 = 0;
			t0.PSM = zt_psm[(rng >> 40) % 3];
			t0.TW  = 3 + (u32)((rng >> 42) % 8);
			t0.TH  = 3 + (u32)((rng >> 46) % 8);
			t0.TBW = (1u << t0.TW) / 64 ? (1u << t0.TW) / 64 : 1;
			t0.TBP0 = (u32)((rng >> 50) % 4096) & ~31u;
			ta.U64 = 0;
			t = gs_sw_texture_new(0, &t0, &ta);
			if (!t)
				continue;
			tw = 1 << t0.TW;
			th = 1 << t0.TH;
			l  = (int)((rng >> 20) % (unsigned)tw);
			tp = (int)((rng >> 12) % (unsigned)th);
			if (!gs_sw_texture_update(t, l, tp, l + 1 + (int)((rng >> 5) % (unsigned)(tw - l)),
					tp + 1 + (int)((rng >> 26) % (unsigned)(th - tp))) || !t->m_buff)
			{
				gs_sw_texture_free(t);
				continue;
			}
			for (i = 0; i < t->m_buff_size && !bad; i++)
				if ((i < t->m_buff_written_lo || i >= t->m_buff_written_hi) && ((const u8*)t->m_buff)[i])
				{
					printf("FAIL: round %d: a buffer handed out holds %02x at %lu, outside what its reads wrote (%lu..%lu of %lu)\n",
						round, ((const u8*)t->m_buff)[i], (unsigned long)i, (unsigned long)t->m_buff_written_lo,
						(unsigned long)t->m_buff_written_hi, (unsigned long)t->m_buff_size);
					bad = 1;
				}
			live[k] = t;
		}
		for (k = 0; k < ZT_LIVE; k++)
			gs_sw_texture_free(live[k]);
		c_free(c);
		if (bad)
			return 1;
		printf("gstexcachesw: buffers handed out zero outside their reads, %d rounds\n", ZT_ROUNDS);
	}
	gs_p2t_cache_free(&sc_p2t);
	if (argc > 1 && strtoull(argv[1], NULL, 16) != h)
	{
		printf("FAIL: the C++ GSTextureCacheSW gave %s\n", argv[1]);
		return 1;
	}
	return 0;
}
