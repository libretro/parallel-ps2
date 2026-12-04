/* gs_tc_hash_lookup and what it is made of (the key, the hash of a level,
 * the preload), built as C89, over a local memory whose formats read
 * texels by a stand-in for the real expansions: each texel a byte of the
 * block it lies in, so that what a texture reads is exactly the blocks
 * under it.
 *
 *  - a texture the cache does not take (preloading off, too large) gets
 *    nothing;
 *  - a texture is made once, of the draw's size and levels, its levels
 *    each uploaded once with what the format reads of exactly the
 *    texture's rectangle; looked up again with the same bytes it is found
 *    (a reference more, nothing made), with any of its blocks changed it
 *    is another, with a block beside it changed the same;
 *  - smaller than a block: the texels hashed, not the rest of the block;
 *  - the mip levels' bytes are in the key;
 *  - a paletted texture: expanded with its first palette, an index
 *    texture at its second, shared by every palette after; not with
 *    indexing off; indices when the draw expands the palette itself;
 *  - an index texture's key already holding an expanded one: that one
 *    taken, with a reference, the texture made for it given back;
 *  - no texture to be had: nothing, and nothing kept;
 *  - written in place when the texture maps and the range of alpha can be
 *    read from memory, else through the scratch; the alpha range is the
 *    texels'.
 * Every texture made is held by an entry or given back, never both.
 *
 * And the palette map: one palette per CLUT's contents and size, a
 * reference per lookup, its texture (the CLUT) made once when first
 * wanted and counted; the palettes nothing holds dropped to make room,
 * from either map, never one held; with every one held, none to be had;
 * a clear gives every texture back. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/Renderers/HW/GSTCHashCache.h"
#include "GS/Renderers/HW/GSTCPaletteMap.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/Renderers/Common/GSTextureFormat.h"
#include "GS/GSDrawQuery.h"
#include "GS/GSAlphaRange.h"
#include "GS/GSOptionEnums.h"
#include "GS/GSPsm.h"

retro_log_printf_t log_cb;
/* (GSTCSurface.c's, which the lookup does not reach) */
void gs_tc_target_apply_dirty(gs_tc_target* t)
{
	(void)t;
}
gs_lm_psm gs_lm_psm_table[64];

#define MAX_TEX 1024
#define TEX_BYTES (128 * 128 * 4)

typedef struct test_tex
{
	gs_texture base;
	int levels;
	unsigned uploads[8];   /* by level, update or map */
	unsigned maps;         /* of those, written in place */
	u64 sum[8];            /* what each level was given */
	int recycled;
	int map_level;
} test_tex;

static int s_fails;
static test_tex s_tex[MAX_TEX];
static unsigned s_made;
static unsigned s_hash_made; /* the hash cache's, before the palettes' */
static int s_create_fails;
static int s_maps;     /* a texture maps */
static int s_lm_alpha; /* the alpha range can be read from memory */
static GIFRegTEX0 s_mip[8];
static u8 s_map_buf[TEX_BYTES];
static gs_local_memory s_mem;
static u8* s_scratch;

#define CHECK(c, what) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s\n", what); } } while (0)

/* --- what the cache is given --- */

static u64 rows_sum(const u8* p, int w, int h, int pitch, int bpp)
{
	u64 s = 1469598103934665603ull;
	int x, y;
	for (y = 0; y < h; y++)
		for (x = 0; x < w * bpp; x++)
			s = (s ^ p[y * pitch + x]) * 1099511628211ull;
	return s;
}

static int t_update(struct gs_texture* t, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	test_tex* const x = (test_tex*)t;
	x->uploads[layer]++;
	x->sum[layer] = rows_sum((const u8*)data, r->right - r->left, r->bottom - r->top, pitch,
		t->m_format == GS_TEX_UNORM8 ? 1 : 4);
	return 1;
}

static int t_map(struct gs_texture* t, gs_texture_map* m, const gs_texture_rect* r, int layer)
{
	test_tex* const x = (test_tex*)t;
	(void)r;
	if (!s_maps)
		return 0;
	m->bits = s_map_buf;
	m->pitch = 128 * 4;
	x->map_level = layer;
	return 1;
}

static void t_unmap(struct gs_texture* t)
{
	test_tex* const x = (test_tex*)t;
	const int l = x->map_level;
	x->uploads[l]++;
	x->maps++;
	x->sum[l] = rows_sum(s_map_buf, t->m_size.x >> l, t->m_size.y >> l, 128 * 4,
		t->m_format == GS_TEX_UNORM8 ? 1 : 4);
}

const gs_texture_ops gs_test_lookup_ops = {NULL, t_update, t_map, t_unmap, NULL};

void lookup_recycled(gs_texture* t)
{
	((test_tex*)t)->recycled++;
}

gs_texture* gs_device_create_texture(gs_device* dev, int w, int h, int mipmap_levels, unsigned format,
	bool prefer_reuse)
{
	test_tex* t;
	(void)dev;
	(void)prefer_reuse;
	if (s_create_fails || s_made >= MAX_TEX)
		return NULL;
	t = &s_tex[s_made++];
	memset(t, 0, sizeof(*t));
	t->base.m_ops = &gs_test_lookup_ops;
	t->base.m_size.x = w;
	t->base.m_size.y = h;
	t->base.m_format = (u8)format;
	t->levels = mipmap_levels;
	return &t->base;
}

int gs_device_mipmap_levels_for_size(int width, int height)
{
	int n = 1;
	int m = width > height ? width : height;
	while (m > 1)
	{
		m >>= 1;
		n++;
	}
	return n;
}

GIFRegTEX0 gs_draw_tex0_layer(const gs_draw_query* q, u32 lod)
{
	(void)q;
	return s_mip[lod];
}

int gs_lm_alpha_minmax(const gs_local_memory* mem, const gs_offset* off, const int r[4], u32 psm,
	const GIFRegTEXA* TEXA, u8* amin, u8* amax)
{
	(void)mem; (void)off; (void)r; (void)psm; (void)TEXA;
	if (!s_lm_alpha)
		return 0;
	*amin = 3;
	*amax = 7;
	return 1;
}

GSAlphaMinMax gs_rgba8_alpha_minmax(const void* data, u32 width, u32 height, u32 stride)
{
	GSAlphaMinMax mm;
	u32 x, y;
	mm.min = 255;
	mm.max = 0;
	for (y = 0; y < height; y++)
		for (x = 0; x < width; x++)
		{
			const u8 a = ((const u8*)data)[y * stride + x * 4 + 3];
			if (a < mm.min)
				mm.min = a;
			if (a > mm.max)
				mm.max = a;
		}
	return mm;
}

/* The stand-in expansion: texel (x, y) a byte of its block */
static u8 texel(const gs_local_memory* mem, const gs_offset* off, int x, int y)
{
	const u32 bn = gs_offset_bn(off, x, y) % GS_MAX_BLOCKS;
	return mem->m_vm8[(bn << 8) + ((((u32)y & 7) << 5) | ((u32)x & 31))];
}

static void fake_rtx(gs_local_memory* mem, const gs_offset* off, const int r[4], u8* dst, int dstpitch,
	const GIFRegTEXA* TEXA)
{
	int x, y;
	(void)TEXA;
	for (y = r[1]; y < r[3]; y++)
		for (x = r[0]; x < r[2]; x++)
		{
			const u8 b = texel(mem, off, x, y);
			u8* const p = dst + (y - r[1]) * dstpitch + (x - r[0]) * 4;
			p[0] = b;
			p[1] = (u8)(b + 1);
			p[2] = (u8)(b ^ 0x5a);
			p[3] = (u8)(b & 0x7f);
		}
}

static void fake_rtxP(gs_local_memory* mem, const gs_offset* off, const int r[4], u8* dst, int dstpitch,
	const GIFRegTEXA* TEXA)
{
	int x, y;
	(void)TEXA;
	for (y = r[1]; y < r[3]; y++)
		for (x = r[0]; x < r[2]; x++)
			dst[(y - r[1]) * dstpitch + (x - r[0])] = texel(mem, off, x, y);
}

/* What the texture's level should have been given: the rectangle read */
static u64 expected(const GIFRegTEX0* TEX0, int w, int h, int indices)
{
	static u8 buf[TEX_BYTES];
	const gs_offset off = gs_offset_make(&gs_psm[TEX0->PSM].info, TEX0->TBP0, TEX0->TBW, TEX0->PSM);
	int r[4];
	r[0] = r[1] = 0;
	r[2] = w;
	r[3] = h;
	if (indices)
		fake_rtxP(&s_mem, &off, r, buf, w, NULL);
	else
		fake_rtx(&s_mem, &off, r, buf, w * 4, NULL);
	return rows_sum(buf, w, h, indices ? w : w * 4, indices ? 1 : 4);
}

/* --- the cases --- */

static gs_tc_hash_read s_rd;
static gs_tc_hash_cache s_c;
static gs_node_pool_t s_nodes = GS_NODE_POOL_INIT(
	GS_STABLE_MAP_NODE_SIZE(sizeof(gs_tc_hash_key), sizeof(gs_tc_hash_entry)), 16);

static GIFRegTEX0 tex0(u32 psm, u32 tbp, u32 tbw, u32 tw, u32 th)
{
	GIFRegTEX0 t;
	t.U64 = 0;
	t.PSM = psm;
	t.TBP0 = tbp;
	t.TBW = tbw;
	t.TW = tw;
	t.TH = th;
	return t;
}

static gs_tc_hash_entry* look(const GIFRegTEX0* t, bool* paltex, const u32* clut, const int* lod)
{
	GIFRegTEXA texa;
	gs_tc_region none;
	texa.U64 = 0;
	none.bits = 0;
	return gs_tc_hash_lookup(&s_c, &s_rd, t, &texa, paltex, clut, lod, none);
}

/* Every texture made: held by one entry, or given back once */
static void check_held(void)
{
	unsigned i;
	size_t k;
	for (i = 0; i < s_made; i++)
	{
		int held = 0;
		for (k = 0; k < GS_STABLE_MAP_COUNT(&s_c.map); k++)
			held += ((gs_tc_hash_entry*)gs_stable_map_at(&s_c.map, k))->texture == (GS_TC_TEX*)&s_tex[i];
		CHECK(held + s_tex[i].recycled == 1, "every texture made is held by one entry or given back once");
	}
}

static void put_block_byte(u32 psm, u32 tbp, u32 tbw, int x, int y, u8 v)
{
	const gs_offset off = gs_offset_make(&gs_psm[psm].info, tbp, tbw, psm);
	const u32 bn = gs_offset_bn(&off, x, y) % GS_MAX_BLOCKS;
	s_mem.m_vm8[(bn << 8) + ((((u32)y & 7) << 5) | ((u32)x & 31))] = v;
}

static int c_memory_ok(void)
{
	u64 n = 0;
	size_t k;
	for (k = 0; k < GS_STABLE_MAP_COUNT(&s_c.map); k++)
	{
		const gs_texture* t = (const gs_texture*)((gs_tc_hash_entry*)gs_stable_map_at(&s_c.map, k))->texture;
		n += (u64)t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4);
	}
	return n == s_c.memory_usage;
}

static void case_plain(void)
{
	/* 64x64 CT32 at block 0x400 */
	const GIFRegTEX0 t = tex0(PSMCT32, 0x400, 1, 6, 6);
	bool paltex = false;
	gs_tc_hash_entry* e;
	gs_tc_hash_entry* e2;
	unsigned made;

	e = look(&t, &paltex, NULL, NULL);
	CHECK(e && s_made == 1, "a texture is made");
	if (!e)
		return;
	CHECK(!paltex && s_tex[0].base.m_format == GS_TEX_COLOR && s_tex[0].base.m_size.x == 64
		&& s_tex[0].base.m_size.y == 64 && s_tex[0].levels == 1, "of the draw's size, colours, one level");
	CHECK(s_tex[0].uploads[0] == 1 && s_tex[0].sum[0] == expected(&t, 64, 64, 0),
		"uploaded once with what the format reads of the texture");
	CHECK(e->refcount == 1 && c_memory_ok(), "with one reference, its bytes counted");

	made = s_made;
	e2 = look(&t, &paltex, NULL, NULL);
	CHECK(e2 == e && e->refcount == 2 && s_made == made && s_tex[0].uploads[0] == 1,
		"the same bytes again: found, a reference more, nothing made");

	/* the blocks either side of its two pages are not read */
	s_mem.m_vm8[(0x3ff << 8) + 5] ^= 0x99;
	s_mem.m_vm8[(0x440 << 8) + 5] ^= 0x99;
	e2 = look(&t, &paltex, NULL, NULL);
	CHECK(e2 == e && s_made == made, "a block beside it changed: the same texture");

	put_block_byte(PSMCT32, 0x400, 1, 40, 17, 0x77);
	e2 = look(&t, &paltex, NULL, NULL);
	CHECK(e2 && e2 != e && s_made == made + 1 && s_tex[made].sum[0] == expected(&t, 64, 64, 0),
		"one of its blocks changed: another texture, of the new bytes");
	/* and in the second half of a block, texel (2, 6) */
	made = s_made;
	put_block_byte(PSMCT32, 0x400, 1, 2, 6, 0x13);
	CHECK(look(&t, &paltex, NULL, NULL) != e2 && s_made == made + 1, "every byte of its blocks is in the key");
}


static void case_small(void)
{
	/* 4x4 CT32 at block 0x800: a quarter of a block's width and height */
	const GIFRegTEX0 t = tex0(PSMCT32, 0x800, 1, 2, 2);
	bool paltex = false;
	gs_tc_hash_entry* e;
	unsigned made = s_made;

	e = look(&t, &paltex, NULL, NULL);
	CHECK(e && s_made == made + 1 && s_tex[made].sum[0] == expected(&t, 4, 4, 0), "a small texture is made");
	/* byte 200: texel (8, 6) of the block's reading, past the texture */
	s_mem.m_vm8[(0x800 << 8) + 200] ^= 0x55;
	CHECK(look(&t, &paltex, NULL, NULL) == e && s_made == made + 1,
		"smaller than a block: the rest of the block is not in its hash");
	s_mem.m_vm8[(0x800 << 8) + 33] ^= 0x55; /* texel (1, 1) */
	CHECK(look(&t, &paltex, NULL, NULL) != e && s_made == made + 2, "its texels are");

	{
		/* 8x8 T8 at 0x880, half a block each way: its indices hashed */
		const GIFRegTEX0 p = tex0(PSMT8, 0x880, 2, 3, 3);
		paltex = true;
		e = look(&p, &paltex, NULL, NULL);
		CHECK(e && paltex && s_tex[made + 2].sum[0] == expected(&p, 8, 8, 1), "a small paletted texture: indices");
		put_block_byte(PSMT8, 0x880, 2, 7, 7, 0x42);
		CHECK(look(&p, &paltex, NULL, NULL) != e, "its last index is in its hash");
	}
}

static void case_takes(void)
{
	bool paltex = false;
	const unsigned made = s_made;
	GIFRegTEX0 t = tex0(PSMCT32, 0x1000, 16, 11, 4);
	CHECK(!look(&t, &paltex, NULL, NULL), "wider than 1024: not taken");
	t = tex0(PSMCT32, 0x1000, 1, 4, 4);
	s_rd.preloading = GS_PRELOAD_PARTIAL;
	CHECK(!look(&t, &paltex, NULL, NULL), "partial preloading: only the 8H/4HL/4HH formats");
	t.PSM = PSMT8H;
	CHECK(look(&t, &paltex, NULL, NULL) != NULL, "partial preloading takes a small 8H texture");
	s_rd.preloading = GS_PRELOAD_OFF;
	CHECK(!look(&t, &paltex, NULL, NULL) && s_made == made + 1, "preloading off: nothing");
	s_rd.preloading = GS_PRELOAD_FULL;
}

static void case_mips(void)
{
	/* 32x32 CT32 with two more levels at their own blocks */
	const GIFRegTEX0 t = tex0(PSMCT32, 0x1800, 1, 5, 5);
	const int lod[2] = {0, 2};
	bool paltex = false;
	gs_tc_hash_entry* e;
	unsigned made = s_made;
	s_mip[0] = t;
	s_mip[1] = tex0(PSMCT32, 0x1900, 1, 4, 4);
	s_mip[2] = tex0(PSMCT32, 0x1a00, 1, 3, 3);

	{
		/* alpha (the byte's low seven bits) 20..100, 5..50, 30..120 */
		int i;
		for (i = 0; i < 32 * 256; i++)
		{
			s_mem.m_vm8[(0x1800 << 8) + i] = (u8)(20 + i % 81);
			s_mem.m_vm8[(0x1900 << 8) + i] = (u8)(5 + i % 46);
			s_mem.m_vm8[(0x1a00 << 8) + i] = (u8)(30 + i % 91);
		}
	}
	s_rd.mipmap_mode = GS_MIPMAP_ENABLED;
	e = look(&t, &paltex, NULL, lod);
	{
		/* each level's texels' range, merged */
		static u8 buf[32 * 32 * 4];
		GSAlphaMinMax all, mm;
		int l;
		all.min = 255;
		all.max = 0;
		for (l = 0; l < 3; l++)
		{
			const gs_offset off = gs_offset_make(&gs_psm[PSMCT32].info, s_mip[l].TBP0, 1, PSMCT32);
			int r[4];
			r[0] = r[1] = 0;
			r[2] = r[3] = 32 >> l;
			fake_rtx(&s_mem, &off, r, buf, 128, NULL);
			mm = gs_rgba8_alpha_minmax(buf, (u32)r[2], (u32)r[3], 128);
			if (mm.min < all.min)
				all.min = mm.min;
			if (mm.max > all.max)
				all.max = mm.max;
		}
		CHECK(all.min < 20 && all.max > 100, "(the levels' alpha ranges differ)");
		CHECK(e && e->valid_alpha_minmax && e->alpha_minmax.min == all.min && e->alpha_minmax.max == all.max,
			"the alpha range is every level's");
	}
	CHECK(e && s_tex[made].levels == 3, "three levels made");
	CHECK(s_tex[made].uploads[0] == 1 && s_tex[made].uploads[1] == 1 && s_tex[made].uploads[2] == 1
		&& s_tex[made].sum[1] == expected(&s_mip[1], 16, 16, 0) && s_tex[made].sum[2] == expected(&s_mip[2], 8, 8, 0),
		"each level uploaded once, from its own TEX0");
	CHECK(look(&t, &paltex, NULL, lod) == e, "found again");
	s_mem.m_vm8[(0x1a00 << 8) + 1] ^= 0x3c;
	CHECK(look(&t, &paltex, NULL, lod) != e && s_made == made + 2, "a mip level's bytes are in the key");
	s_rd.mipmap_mode = GS_MIPMAP_DISABLED;
	s_mem.m_vm8[(0x1a00 << 8) + 1] ^= 0x11;
	CHECK(look(&t, &paltex, NULL, lod) && s_tex[made + 2].levels == -1, "mipmapping off: the device's levels");
	s_rd.mipmap_mode = GS_MIPMAP_ENABLED;
}

static u32 s_clut[4][256];

static void case_palettes(void)
{
	/* 16x16 T8 at 0x2000 */
	const GIFRegTEX0 t = tex0(PSMT8, 0x2000, 2, 4, 4);
	bool paltex;
	gs_tc_hash_entry* a;
	gs_tc_hash_entry* b;
	gs_tc_hash_entry* c;
	unsigned made = s_made;

	paltex = false;
	a = look(&t, &paltex, s_clut[0], NULL);
	CHECK(a && !paltex && s_tex[made].base.m_format == GS_TEX_COLOR, "first palette: expanded");
	paltex = false;
	CHECK(look(&t, &paltex, s_clut[0], NULL) == a && !paltex, "the same palette: the same texture");
	paltex = false;
	b = look(&t, &paltex, s_clut[1], NULL);
	CHECK(b && b != a && paltex && s_tex[made + 1].base.m_format == GS_TEX_UNORM8
		&& s_tex[made + 1].sum[0] == expected(&t, 16, 16, 1), "second palette: an index texture");
	paltex = false;
	c = look(&t, &paltex, s_clut[2], NULL);
	CHECK(c == b && paltex && s_made == made + 2, "third palette: the same index texture");

	/* indexing off: each palette expanded */
	s_c.auto_index = false;
	s_mem.m_vm8[(0x2000 << 8) + 7] ^= 1;
	paltex = false;
	a = look(&t, &paltex, s_clut[0], NULL);
	paltex = false;
	b = look(&t, &paltex, s_clut[1], NULL);
	CHECK(a && b && a != b && !paltex && s_tex[s_made - 1].base.m_format == GS_TEX_COLOR,
		"indexing off: every palette expanded");
	s_c.auto_index = true;

	/* the draw expands the palette: indices, whatever palette */
	paltex = true;
	a = look(&t, &paltex, s_clut[3], NULL);
	CHECK(a && paltex && ((gs_texture*)a->texture)->m_format == GS_TEX_UNORM8, "indices when the draw expands");
}

static void case_existing(void)
{
	/* An expanded texture under the key without a palette (no palette
	 * given), then two palettes: the second's index texture would go
	 * under that key */
	const GIFRegTEX0 t = tex0(PSMT8, 0x2800, 2, 4, 4);
	bool paltex;
	gs_tc_hash_entry* none;
	gs_tc_hash_entry* e;
	unsigned made = s_made;
	u32 refs;

	paltex = false;
	none = look(&t, &paltex, NULL, NULL);
	CHECK(none && !paltex, "no palette: expanded");
	paltex = false;
	CHECK(look(&t, &paltex, s_clut[0], NULL) != none, "a palette: its own");
	refs = none->refcount;
	paltex = false;
	e = look(&t, &paltex, s_clut[1], NULL);
	CHECK(e == none && !paltex && none->refcount == refs + 1 && s_made == made + 3
		&& s_tex[made + 2].recycled == 1, "the entry there taken with a reference, the new texture given back");
}

static void case_writes(void)
{
	const GIFRegTEX0 t = tex0(PSMCT32, 0x3000, 1, 4, 4);
	bool paltex = false;
	gs_tc_hash_entry* e;
	unsigned made = s_made;
	int i;

	for (i = 0; i < 256; i++)
		s_mem.m_vm8[(0x3000 << 8) + i] = (u8)(i * 7 + 20);
	s_maps = 1;
	s_lm_alpha = 1;
	e = look(&t, &paltex, NULL, NULL);
	CHECK(e && s_tex[made].maps == 1 && s_tex[made].sum[0] == expected(&t, 16, 16, 0)
		&& e->valid_alpha_minmax && e->alpha_minmax.min == 3 && e->alpha_minmax.max == 7,
		"written in place, the alpha range read from memory");

	s_rd.partial = false;
	s_mem.m_vm8[(0x3000 << 8) + 3] ^= 1;
	e = look(&t, &paltex, NULL, NULL);
	CHECK(e && s_tex[made + 1].maps == 0 && s_tex[made + 1].sum[0] == expected(&t, 16, 16, 0),
		"whole transfers: through the scratch");
	{
		static u8 buf[16 * 16 * 4];
		const gs_offset off = gs_offset_make(&gs_psm[PSMCT32].info, 0x3000, 1, PSMCT32);
		const int r[4] = {0, 0, 16, 16};
		GSAlphaMinMax mm;
		fake_rtx(&s_mem, &off, r, buf, 64, NULL);
		mm = gs_rgba8_alpha_minmax(buf, 16, 16, 64);
		CHECK(e->alpha_minmax.min == mm.min && e->alpha_minmax.max == mm.max, "the alpha range of the texels");
	}
	s_rd.partial = true;
	s_lm_alpha = 0;
	s_mem.m_vm8[(0x3000 << 8) + 4] ^= 1;
	e = look(&t, &paltex, NULL, NULL);
	CHECK(e && s_tex[made + 2].maps == 0, "an alpha range memory cannot give: through the scratch");
	s_maps = 0;
}

static void case_region(void)
{
	/* 32x32 CT32 at 0x4000 read only at x 4..12, y 8..24 */
	const GIFRegTEX0 t = tex0(PSMCT32, 0x4000, 1, 5, 5);
	GIFRegTEXA texa;
	gs_tc_region reg;
	gs_tc_hash_entry* e;
	bool paltex = false;
	unsigned made = s_made;
	static u8 buf[32 * 32 * 4];
	const gs_offset off = gs_offset_make(&gs_psm[PSMCT32].info, 0x4000, 1, PSMCT32);
	int r[4];

	texa.U64 = 0;
	reg.bits = 0;
	gs_tc_region_set_x(&reg, 4, 12);
	gs_tc_region_set_y(&reg, 8, 24);
	s_maps = 1;
	e = gs_tc_hash_lookup(&s_c, &s_rd, &t, &texa, &paltex, NULL, NULL, reg);
	r[0] = 4; r[1] = 8; r[2] = 12; r[3] = 24;
	fake_rtx(&s_mem, &off, r, buf, 8 * 4, NULL);
	CHECK(e && s_tex[made].base.m_size.x == 8 && s_tex[made].base.m_size.y == 16
		&& s_tex[made].maps == 0 && s_tex[made].sum[0] == rows_sum(buf, 8, 16, 32, 4),
		"a region: its texels, through the scratch");
	put_block_byte(PSMCT32, 0x4000, 1, 2, 9, 0x21);
	CHECK(gs_tc_hash_lookup(&s_c, &s_rd, &t, &texa, &paltex, NULL, NULL, reg) == e && s_made == made + 1,
		"a texel beside the region: the same texture");
	put_block_byte(PSMCT32, 0x4000, 1, 5, 23, 0x21);
	CHECK(gs_tc_hash_lookup(&s_c, &s_rd, &t, &texa, &paltex, NULL, NULL, reg) != e && s_made == made + 2,
		"a texel in it: another");
	s_maps = 0;
}

/* --- the palette map --- */

static void case_palette_map(void)
{
	static u32 clut[600][256];
	static gs_tc_palette* held[600];
	gs_tc_palette_map m;
	u64 usage = 0;
	gs_tc_palette* a;
	gs_tc_palette* b;
	unsigned made, i, k;
	GSAlphaMinMax mm;
	const gs_stable_map_slot_t* slots[2];

	gs_tc_palette_pools_init();
	gs_tc_palette_map_init(&m, &usage);
	/* (the maps' slots made with them, for every palette the pool holds) */
	slots[0] = m.maps[0].slots;
	slots[1] = m.maps[1].slots;
	CHECK(slots[0] && slots[1], "the maps' slots made with them");
	for (i = 0; i < 600; i++)
		for (k = 0; k < 256; k++)
			clut[i][k] = (u32)((i * 2654435761u) ^ (k * 0x01000193u));
	clut[0][2] = 0x01000000u; /* entries 2..4 of the first: alpha 1 to 9 */
	clut[0][3] = 0x05000000u;
	clut[0][4] = 0x09000000u;

	made = s_made;
	a = gs_tc_palette_map_lookup(&m, clut[0], 256, false);
	CHECK(a && a->m_refs == 1 && !a->m_tex_palette && s_made == made, "a palette, no texture asked for");
	if (!a)
		return;
	CHECK(gs_tc_palette_map_lookup(&m, clut[0], 256, true) == a && a->m_refs == 2 && a->m_tex_palette
		&& s_made == made + 1, "the same CLUT: the same palette, its texture made when asked");
	CHECK(a->m_tex_palette && ((gs_texture*)a->m_tex_palette)->m_size.x == 256
		&& s_tex[made].sum[0] == rows_sum((const u8*)clut[0], 256, 1, 1024, 4) && usage == 1024,
		"the texture holds the CLUT, its bytes counted");
	CHECK(gs_tc_palette_map_lookup(&m, clut[0], 256, true) == a && s_made == made + 1, "made once");
	b = gs_tc_palette_map_lookup(&m, clut[0], 16, false);
	CHECK(b && b != a && b->m_pal == 16 && GS_STABLE_MAP_COUNT(&m.maps[0]) == 1
		&& GS_STABLE_MAP_COUNT(&m.maps[1]) == 1, "sixteen entries: another palette, in the other map");
	mm = gs_rgba8_alpha_minmax(clut[0], 256, 1, 0);
	CHECK(a->m_alpha_minmax.min == mm.min && a->m_alpha_minmax.max == mm.max, "its alpha range");
	mm = gs_tc_palette_alpha_range(a, 2, 4);
	CHECK(mm.min == 1 && mm.max == 9, "the alpha range of some entries");
	for (i = 0; i < 4; i++)
		gs_tc_palette_release(a);
	CHECK(a->m_refs == 0, "released to none, not below");
	if (b)
		gs_tc_palette_release(b);

	/* more than the pool holds, every other one held: the rest make room */
	for (i = 1; i < 600; i++)
	{
		held[i] = gs_tc_palette_map_lookup(&m, clut[i], 256, (i & 3) == 0);
		CHECK(held[i] != NULL, "room is made for a palette");
		if (held[i] && (i & 1))
		{
			gs_tc_palette_release(held[i]);
			held[i] = NULL;
		}
	}
	CHECK(m.maps[0].slots == slots[0] && m.maps[1].slots == slots[1],
		"past the pool's palettes, the maps' slots are the ones made with them");
	for (i = 1; i < 600; i++)
		if (held[i])
		{
			CHECK(held[i]->m_alive == GS_TC_PALETTE_ALIVE && held[i]->m_refs == 1
				&& gs_tc_palette_map_lookup(&m, clut[i], 256, false) == held[i],
				"a palette held is never dropped");
			gs_tc_palette_release(held[i]);
		}
	{
		u64 bytes = 0;
		size_t n;
		for (k = 0; k < 2; k++)
			for (n = 0; n < GS_STABLE_MAP_COUNT(&m.maps[k]); n++)
				if ((*(gs_tc_palette**)gs_stable_map_at(&m.maps[k], n))->m_tex_palette)
					bytes += 1024;
		CHECK(usage == bytes, "the textures counted are the palettes'");
	}
	for (i = made; i < s_made; i++)
	{
		int in_map = 0;
		size_t n;
		for (k = 0; k < 2; k++)
			for (n = 0; n < GS_STABLE_MAP_COUNT(&m.maps[k]); n++)
				in_map += (*(gs_tc_palette**)gs_stable_map_at(&m.maps[k], n))->m_tex_palette == (GS_TC_TEX*)&s_tex[i];
		CHECK(in_map + s_tex[i].recycled == 1, "a palette's texture is held or given back once");
	}

	{
		/* references on everything there is: no room for more */
		u32 extra[256];
		size_t n;
		unsigned taken = 0;
		for (k = 0; k < 2; k++)
			for (n = 0; n < GS_STABLE_MAP_COUNT(&m.maps[k]); n++)
				(*(gs_tc_palette**)gs_stable_map_at(&m.maps[k], n))->m_refs++;
		for (k = 0; k < 256; k++)
			extra[k] = 0xdead0000u + k;
		while (gs_tc_palette_map_lookup(&m, extra, 256, false) && taken < 1000)
		{
			extra[0]++;
			taken++;
		}
		CHECK(taken < GS_TC_PALETTE_POOL_SIZE, "with every palette held, none to be had");
	}

	gs_tc_palette_map_clear(&m);
	CHECK(GS_STABLE_MAP_COUNT(&m.maps[0]) + GS_STABLE_MAP_COUNT(&m.maps[1]) == 0 && usage == 0,
		"a clear drops every palette");

	/* 16-entry palettes nothing holds make room for 256-entry ones */
	for (i = 0; i < 300; i++)
		if ((a = gs_tc_palette_map_lookup(&m, clut[i], 16, false)) != NULL)
			gs_tc_palette_release(a);
	for (i = 0; i < 300; i++)
		CHECK(gs_tc_palette_map_lookup(&m, clut[i], 256, false) != NULL, "the other map's unused palettes make room");
	gs_tc_palette_map_clear(&m);
	for (i = made; i < s_made; i++)
		CHECK(s_tex[i].recycled == 1, "a clear gives every palette texture back");
	gs_tc_palette_map_free(&m);
}

static void case_no_texture(void)
{
	const GIFRegTEX0 t = tex0(PSMCT32, 0x3800, 1, 4, 4);
	bool paltex = false;
	const size_t count = GS_STABLE_MAP_COUNT(&s_c.map);
	s_create_fails = 1;
	CHECK(!look(&t, &paltex, NULL, NULL) && GS_STABLE_MAP_COUNT(&s_c.map) == count, "no texture: nothing kept");
	s_create_fails = 0;
}

int run_lookup(void)
{
	int i, k;

	gs_psm_init();
	for (i = 0; i < 64; i++)
	{
		gs_lm_psm_table[i].attr = gs_psm[i];
		gs_lm_psm_table[i].rtx = fake_rtx;
		gs_lm_psm_table[i].rtxP = fake_rtxP;
	}
	s_mem.m_vm8 = (u8*)calloc(1, GS_LOCAL_MEMORY_SIZE);
	s_scratch = (u8*)malloc(GS_TC_SCRATCH_SIZE);
	for (i = 0; i < GS_LOCAL_MEMORY_SIZE; i++)
		s_mem.m_vm8[i] = (u8)((i * 2654435761u) >> 13);
	for (k = 0; k < 4; k++)
		for (i = 0; i < 256; i++)
			s_clut[k][i] = (u32)(i * 0x01010101u) ^ (u32)(k * 0x9e3779b9u);

	s_rd.mem = &s_mem;
	s_rd.q = NULL;
	s_rd.scratch = s_scratch;
	s_rd.preloading = GS_PRELOAD_FULL;
	s_rd.mipmap_mode = GS_MIPMAP_ENABLED;
	s_rd.partial = true;
	gs_tc_hash_init(&s_c, &s_nodes, 256);

	case_plain();
	case_small();
	case_takes();
	case_mips();
	case_palettes();
	case_existing();
	case_writes();
	case_region();
	case_no_texture();
	CHECK(c_memory_ok(), "memory_usage is the bytes held");
	check_held();
	s_hash_made = s_made;
	case_palette_map();

	gs_tc_hash_clear(&s_c);
	for (i = 0; i < (int)s_hash_made; i++)
		CHECK(s_tex[i].recycled == 1, "a clear gives every texture back");
	gs_tc_hash_free(&s_c);
	free(s_mem.m_vm8);
	free(s_scratch);
	printf("  lookup: %u textures made over %d cases\n", s_made, 10);
	return s_fails;
}
