/* The texture cache as a whole (GSTCCache.c) held to what the C++ cache
 * it replaced did: random targets and sources (owned, shared, from the
 * hash cache, one of them the temporary) and random operations over
 * them - targets inside another going with the sources made from them,
 * a target's sources going, a source's texture replaced, everything or
 * part removed, the device released, the cache aged - each checked
 * against a model: the target lists in order, the source map, the
 * temporary, both memory counts, the hash entries' references and every
 * texture given back to the device once and only once. C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCSources.h"
#include "GS/Renderers/HW/GSTCTargetLife.h"
#include "GS/Renderers/HW/GSTCTargets.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/GSBackend.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSDrawQuery.h"
#include <libretro.h>

static int s_fails;
static unsigned long s_case;
static unsigned long s_rng = 41;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 1103515245ul + 12345ul;
	return (unsigned)((s_rng >> 8) & 0xFFFFFFul) % n;
}
#define CHECK(c, what)                                                         \
	do                                                                         \
	{                                                                          \
		if (!(c))                                                              \
		{                                                                      \
			if (s_fails++ < 20)                                                \
				printf("  FAIL: %s (case %lu)\n", (what), s_case);             \
		}                                                                      \
	} while (0)

/* --- the device: textures counted, each given back once --- */

#define NTEX 4096
static gs_texture s_tex[NTEX];
static int s_live[NTEX];
static int s_ntex;
static int s_bad_recycle;

static gs_texture* make_tex(int w, int h, unsigned format)
{
	gs_texture* t;
	if (s_ntex == NTEX)
		return NULL;
	t = &s_tex[s_ntex];
	memset(t, 0, sizeof(*t));
	t->m_size.x = w;
	t->m_size.y = h;
	t->m_format = (u8)format;
	s_live[s_ntex++] = 1;
	return t;
}
static u64 bytes_of(const gs_texture* t)
{
	return (u64)(u32)(t->m_size.x * t->m_size.y * (t->m_format == GS_TEX_UNORM8 ? 1 : 4));
}

static void dev_copy(gs_device* d, gs_texture* s, gs_texture* t, const gs_recti* r, u32 x, u32 y)
{
	(void)d; (void)s; (void)t; (void)r; (void)x; (void)y;
}
static struct gs_device_ops s_ops;
static gs_device s_dev;
gs_device* g_gs_device_c = &s_dev;
EmuGSOptions GSConfig;
gs_lm_psm gs_lm_psm_table[64];
int gs_state_n;
int gs_state_transfer_n;

static void log_any(enum retro_log_level l, const char* f, ...)
{
	(void)l;
	(void)f;
}
retro_log_printf_t log_cb = log_any;

gs_texture* gs_device_create_render_target(gs_device* d, int w, int h, unsigned format, bool clear)
{
	(void)d;
	(void)clear;
	return make_tex(w, h, format);
}
gs_texture* gs_device_create_depth_stencil(gs_device* d, int w, int h, unsigned format, bool clear)
{
	(void)d;
	(void)clear;
	return make_tex(w, h, format);
}
gs_texture* gs_device_create_texture(gs_device* d, int w, int h, int levels, unsigned format, bool prefer_reuse)
{
	(void)d;
	(void)levels;
	(void)prefer_reuse;
	return make_tex(w, h, format);
}
int gs_device_mipmap_levels_for_size(int w, int h)
{
	(void)w;
	(void)h;
	return 1;
}
void gs_device_recycle(gs_device* d, gs_texture* t)
{
	const long i = (long)(t - s_tex);
	(void)d;
	if (i < 0 || i >= s_ntex || !s_live[i])
		s_bad_recycle++;
	else
		s_live[i] = 0;
}
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory* mem, const gs_offset* off, const int r[4], u8* dst, int dstpitch,
	const GIFRegTEXA* TEXA)
{
	(void)mem;
	(void)off;
	(void)r;
	(void)dst;
	(void)dstpitch;
	(void)TEXA;
}
GIFRegTEX0 gs_draw_tex0_layer(const gs_draw_query* q, u32 lod)
{
	GIFRegTEX0 t;
	(void)q;
	(void)lod;
	memset(&t, 0, sizeof(t));
	return t;
}

/* --- the host: the renderer's answers, none needed here --- */

static void* h_gpu_clut(void* c) { (void)c; return NULL; }
static float h_upscale(void* c) { (void)c; return 1.0f; }
static bool h_frame_or_z(void* c, u32 b) { (void)c; (void)b; return false; }
static u32 h_block(void* c) { (void)c; return 0; }
static bool h_shares(void* c, u32 b) { (void)c; (void)b; return false; }
static bool h_shuffle(void* c, gs_tc_target* t) { (void)c; (void)t; return false; }
static void h_query(void* c, gs_draw_query* q) { (void)c; memset(q, 0, sizeof(*q)); }
static void h_offset(void* c, s32 a, s32 b, s32 x, s32 y) { (void)c; (void)a; (void)b; (void)x; (void)y; }
static void h_shuffle_draw(void* c, gs_tc_target* t, const int b[4], bool r, bool w)
{
	(void)c; (void)t; (void)b; (void)r; (void)w;
}

/* --- the model --- */

#define MT 48
#define MS 96
#define MH 4
typedef struct
{
	gs_tc_target* t[MT];
	int n;
} mlist;
typedef struct
{
	gs_tc_source* s;
	gs_tc_target* from;
	int kind; /* 0 its own texture, 1 shared, 2 a hash entry's */
	int hash;
	gs_texture* tex;
} msrc;

static gs_tc s_tc;
static mlist s_dst[2];
static msrc s_src[MS];
static int s_nsrc;
static msrc s_tmp;
static int s_has_tmp;
static gs_tc_hash_entry s_hash[MH];
static int s_hash_refs[MH];
static gs_texture* s_shared[MS * 4];
static int s_nshared;

static u64 model_target_memory(void)
{
	u64 m = 0;
	int type, i;
	for (type = 0; type < 2; type++)
		for (i = 0; i < s_dst[type].n; i++)
			m += bytes_of((const gs_texture*)s_dst[type].t[i]->m_texture);
	return m;
}
static u64 model_source_memory(void)
{
	u64 m = 0;
	int i;
	for (i = 0; i < s_nsrc; i++)
		if (s_src[i].kind == 0)
			m += bytes_of(s_src[i].tex);
	if (s_has_tmp && s_tmp.kind == 0)
		m += bytes_of(s_tmp.tex);
	return m;
}

static void model_remove_target(gs_tc_target* t)
{
	int type, i;
	for (type = 0; type < 2; type++)
		for (i = 0; i < s_dst[type].n; i++)
			if (s_dst[type].t[i] == t)
			{
				memmove(&s_dst[type].t[i], &s_dst[type].t[i + 1], (size_t)(s_dst[type].n - i - 1) * sizeof(gs_tc_target*));
				s_dst[type].n--;
				return;
			}
}
static void model_drop_source(msrc* m)
{
	if (m->kind == 2)
		s_hash_refs[m->hash]--;
}
static void model_drop_sources_of(const gs_tc_target* t)
{
	int i;
	if (s_has_tmp && s_tmp.from == t)
	{
		model_drop_source(&s_tmp);
		s_has_tmp = 0;
	}
	for (i = s_nsrc; i-- > 0;)
		if (s_src[i].from == t)
		{
			model_drop_source(&s_src[i]);
			s_src[i] = s_src[--s_nsrc];
		}
}
static void model_drop_all_sources(void)
{
	int i;
	for (i = 0; i < s_nsrc; i++)
		model_drop_source(&s_src[i]);
	s_nsrc = 0;
	if (s_has_tmp)
		model_drop_source(&s_tmp);
	s_has_tmp = 0;
}

static int live_textures(void)
{
	int i, n = 0;
	for (i = 0; i < s_ntex; i++)
		n += s_live[i];
	return n;
}
static int model_live_textures(void)
{
	int i, n = s_dst[0].n + s_dst[1].n + s_nshared;
	for (i = 0; i < s_nsrc; i++)
		n += s_src[i].kind == 0;
	if (s_has_tmp)
		n += s_tmp.kind == 0;
	return n;
}

static void check_all(void)
{
	int type, i, k;
	for (type = 0; type < 2; type++)
	{
		gs_fast_list* const l = &s_tc.dst[type];
		u16 it = gs_fast_list_first(l);
		for (i = 0; i < s_dst[type].n && it; i++, it = gs_fast_list_next(l, it))
			CHECK(*(gs_tc_target**)gs_fast_list_data(l, it) == s_dst[type].t[i], "the targets, in order");
		CHECK(i == s_dst[type].n && !it, "as many targets");
	}
	CHECK(s_tc.src.count == (u32)s_nsrc, "as many sources");
	for (i = 0; i < s_nsrc; i++)
	{
		for (k = 0; k < (int)s_tc.src.count && s_tc.src.surfaces[k] != s_src[i].s; k++)
			;
		CHECK(k < (int)s_tc.src.count, "the source is in the map");
		if (k < (int)s_tc.src.count)
			CHECK(s_tc.src.surfaces[k]->m_texture == (GS_TC_TEX*)s_src[i].tex, "the source's texture");
	}
	CHECK((s_tc.temporary != NULL) == (s_has_tmp != 0), "the temporary");
	if (s_has_tmp && s_tc.temporary)
		CHECK(s_tc.temporary == s_tmp.s && s_tc.temporary->m_texture == (GS_TC_TEX*)s_tmp.tex, "the temporary's texture");
	CHECK(s_tc.source_memory == model_source_memory(), "the source memory");
	CHECK(s_tc.target_memory == model_target_memory(), "the target memory");
	for (i = 0; i < MH; i++)
		CHECK(s_hash[i].refcount == (u32)s_hash_refs[i], "a hash entry's references");
	CHECK(live_textures() == model_live_textures(), "the textures alive");
	CHECK(!s_bad_recycle, "no texture given back twice");
}

/* --- the operations --- */

static gs_tc_target* random_target(int type)
{
	if (type < 0)
		type = (int)rnd(2);
	return s_dst[type].n ? s_dst[type].t[rnd((unsigned)s_dst[type].n)] : NULL;
}

static void add_target(void)
{
	GIFRegTEX0 TEX0;
	const int type = (int)rnd(2);
	gs_tc_target* t;
	u32 len;
	if (s_dst[0].n + s_dst[1].n >= MT - 1)
		return;
	memset(&TEX0, 0, sizeof(TEX0));
	TEX0.TBP0 = rnd(64) * 32u;
	TEX0.TBW = 1u + rnd(4);
	TEX0.PSM = 0;
	t = gs_tc_target_create(gs_tc_life_env_of(&s_tc), TEX0, 64 * (int)(1 + rnd(4)), 32 * (int)(1 + rnd(4)), 1.0f, type, false);
	CHECK(t != NULL, "a target made");
	if (!t)
		return;
	len = rnd(5) ? 32u * (1u + rnd(40)) : 0u;
	/* (now and then one that wraps, or ends at its start) */
	t->m_end_block = rnd(8) ? TEX0.TBP0 + len : (TEX0.TBP0 + GS_TC_MAX_BP - len) % GS_TC_MAX_BP;
	if (!rnd(3) && s_dst[type].n)
	{
		/* (one of the same width as another, now and then its end too) */
		const gs_tc_target* const o = s_dst[type].t[rnd((unsigned)s_dst[type].n)];
		t->m_TEX0.TBW = o->m_TEX0.TBW;
		if (rnd(2))
			t->m_end_block = o->m_end_block;
	}
	memmove(&s_dst[type].t[1], &s_dst[type].t[0], (size_t)s_dst[type].n * sizeof(gs_tc_target*));
	s_dst[type].t[0] = t;
	s_dst[type].n++;
}

static void source_texture(msrc* m, int kind)
{
	m->kind = kind;
	m->hash = 0;
	if (kind == 2)
	{
		m->hash = (int)rnd(MH);
		m->tex = make_tex(16, 16, GS_TEX_COLOR);
		s_shared[s_nshared++] = m->tex; /* (the entry's) */
	}
	else
	{
		m->tex = make_tex(8 * (int)(1 + rnd(8)), 8 * (int)(1 + rnd(8)), rnd(4) ? GS_TEX_COLOR : GS_TEX_UNORM8);
		if (kind == 1)
			s_shared[s_nshared++] = m->tex;
	}
}

static void add_source(void)
{
	GIFRegTEX0 TEX0;
	GIFRegTEXA TEXA;
	msrc m;
	if (s_nsrc >= MS - 1 || s_nshared >= MS * 4 - 4)
		return;
	memset(&TEX0, 0, sizeof(TEX0));
	memset(&TEXA, 0, sizeof(TEXA));
	TEX0.TBP0 = rnd(64) * 32u;
	TEX0.TW = 3;
	TEX0.TH = 3;
	m.s = gs_tc_source_new(&TEX0, &TEXA);
	CHECK(m.s != NULL, "a source made");
	if (!m.s)
		return;
	source_texture(&m, (int)rnd(3));
	m.from = rnd(3) ? random_target(-1) : NULL;
	m.s->m_texture = (GS_TC_TEX*)m.tex;
	m.s->m_from_target = m.from;
	m.s->m_shared_texture = m.kind == 1;
	if (m.kind == 2)
	{
		m.s->m_from_hash_cache = &s_hash[m.hash];
		s_hash[m.hash].refcount++;
		s_hash_refs[m.hash]++;
	}
	else if (m.kind == 0)
		s_tc.source_memory += bytes_of(m.tex);
	if (!s_has_tmp && !rnd(4))
	{
		s_tc.temporary = m.s;
		s_tmp = m;
		s_has_tmp = 1;
	}
	else
	{
		gs_tc_source_map_add(&s_tc.src, m.s);
		s_src[s_nsrc++] = m;
	}
}

static void drop_sub_targets(void)
{
	gs_tc_target* const rt = rnd(8) ? random_target(GS_TC_RENDER_TARGET) : NULL;
	int i;
	if (rt)
	{
		/* (the old loop's test, on the model) */
		for (i = 0; i < s_dst[GS_TC_RENDER_TARGET].n;)
		{
			gs_tc_target* const t = s_dst[GS_TC_RENDER_TARGET].t[i];
			if (t->m_TEX0.TBP0 > rt->m_TEX0.TBP0 && t->m_end_block < rt->m_end_block && t->m_TEX0.TBW == rt->m_TEX0.TBW &&
				t->m_TEX0.TBP0 < t->m_end_block)
			{
				model_drop_sources_of(t);
				model_remove_target(t);
			}
			else
				i++;
		}
	}
	gs_tc_drop_sub_targets(&s_tc, rt);
}

static void drop_sources_of(void)
{
	const gs_tc_target* t = random_target(-1);
	if (s_has_tmp && s_tmp.from && rnd(2))
		t = s_tmp.from;
	model_drop_sources_of(t);
	gs_tc_drop_sources_of(&s_tc, t);
}

static void replace_texture(void)
{
	msrc* m;
	msrc n;
	float scale;
	if (s_nshared >= MS * 4 - 4)
		return;
	if (s_has_tmp && !rnd(4))
		m = &s_tmp;
	else if (s_nsrc)
		m = &s_src[rnd((unsigned)s_nsrc)];
	else
		return;
	model_drop_source(m);
	n = *m;
	source_texture(&n, (int)rnd(3));
	if (n.kind == 2)
		s_hash_refs[n.hash]++;
	scale = 1.0f + (float)rnd(3);
	gs_tc_replace_source_texture(&s_tc, m->s, (GS_TC_TEX*)n.tex, scale, n.tex->m_size.x, n.tex->m_size.y,
		n.kind == 2 ? &s_hash[n.hash] : NULL, n.kind == 1);
	CHECK(m->s->m_scale == scale && m->s->m_unscaled_size.x == n.tex->m_size.x && m->s->m_unscaled_size.y == n.tex->m_size.y,
		"the replaced texture's size and scale");
	CHECK(m->s->m_from_hash_cache == (n.kind == 2 ? &s_hash[n.hash] : NULL) && m->s->m_shared_texture == (n.kind == 1),
		"the replaced texture's owner");
	*m = n;
}

static void remove_all(void)
{
	const bool sources = rnd(2) != 0, targets = rnd(2) != 0, hash = rnd(2) != 0;
	gs_tc_target_height h;
	int kept = -1;
	u32 slot;
	/* (memory the counts hold beyond the model's - a palette's, say - and
	 * a remembered size: what goes is cleared, whatever it held) */
	memset(&h, 0, sizeof(h));
	h.key = rnd(1000);
	gs_fast_list_insert_front(&s_tc.heights, &h);
	if (sources || targets)
		s_tc.source_memory += 7;
	if (targets)
		s_tc.target_memory += 7;
	if (targets && !rnd(3))
	{
		/* (a snapshot kept: it stays, its clones with it) */
		const int before = live_textures();
		gs_tc_snapshot_take(gs_tc_life_env_of(&s_tc), rnd(100));
		s_tc.snap.keep = true;
		kept = live_textures() - before;
	}
	if (sources || targets)
		model_drop_all_sources();
	if (targets)
		s_dst[0].n = s_dst[1].n = 0;
	gs_tc_remove_all(&s_tc, sources, targets, hash);
	if (kept >= 0)
	{
		CHECK(live_textures() == model_live_textures() + kept, "a kept snapshot kept");
		s_tc.snap.keep = false;
		for (slot = 0; slot < GS_TC_TARGET_SNAPSHOTS; slot++)
			gs_tc_snapshot_discard(gs_tc_life_env_of(&s_tc), slot);
	}
	if (sources || targets)
		CHECK(s_tc.source_memory == 0, "the source memory cleared");
	if (targets)
		CHECK(s_tc.target_memory == 0 && s_tc.heights.count == 0 && s_tc.park.count == 0, "the targets' state cleared");
	else
		CHECK(s_tc.heights.count != 0, "the sizes kept with the targets");
}

static void release_device(void)
{
	const bool keep = rnd(2) != 0;
	/* (a snapshot of the targets, which goes even one kept) */
	if (rnd(2))
		gs_tc_snapshot_take(gs_tc_life_env_of(&s_tc), rnd(100));
	s_tc.snap.keep = keep;
	model_drop_all_sources();
	s_dst[0].n = s_dst[1].n = 0;
	gs_tc_release_device(&s_tc);
	CHECK(s_tc.snap.keep == keep, "the snapshots' keep as it was");
}

static void init_cache(void)
{
	gs_tc_host h;
	memset(&h, 0, sizeof(h));
	h.gpu_clut = h_gpu_clut;
	h.upscale = h_upscale;
	h.frame_or_z = h_frame_or_z;
	h.frame_block = h_block;
	h.zbuf_block = h_block;
	h.frame_fbmsk = h_block;
	h.frame_shares_texture = h_shares;
	h.channel_shuffle = h_shuffle;
	h.draw_query = h_query;
	h.offset_draw = h_offset;
	h.shuffle_draw = h_shuffle_draw;
	gs_tc_init(&s_tc, &h);
	CHECK(g_tc == &s_tc, "the cache is the global one");
	CHECK(s_tc.lists[0] == &s_tc.dst[0] && s_tc.lists[1] == &s_tc.dst[1], "both lists, for the walks");
	CHECK(s_tc.scratch != NULL, "the scratch");
	CHECK(s_tc.move_state.expected_src_bp == -1 && s_tc.move_state.remembered_dst_bp == -1, "no move expected");
}

/* Sources age out and the cache's targets go after a second unused */
static void aging(void)
{
	GIFRegTEX0 TEX0;
	GIFRegTEXA TEXA;
	gs_tc_source* s;
	gs_tc_target* t;
	int i;
	s_case = 1000000ul;
	init_cache();
	memset(&TEX0, 0, sizeof(TEX0));
	memset(&TEXA, 0, sizeof(TEXA));
	TEX0.TW = 3;
	TEX0.TH = 3;
	s = gs_tc_source_new(&TEX0, &TEXA);
	s->m_texture = (GS_TC_TEX*)make_tex(8, 8, GS_TEX_COLOR);
	s_tc.source_memory += 256;
	gs_tc_source_map_add(&s_tc.src, s);
	TEX0.TBW = 1;
	t = gs_tc_target_create(gs_tc_life_env_of(&s_tc), TEX0, 64, 32, 1.0f, GS_TC_RENDER_TARGET, false);
	t->m_end_block = 32;
	gs_tc_inc_age(&s_tc);
	CHECK(s_tc.src.count == 1 && s->m_age == 1, "a new source aged once");
	CHECK(s_tc.dst[0].count == 1 && t->m_age == 1, "a new target aged once");
	for (i = 0; i < 200; i++)
		gs_tc_inc_age(&s_tc);
	CHECK(s_tc.src.count == 0 && s_tc.source_memory == 0, "an unused source aged out");
	CHECK(s_tc.dst[0].count == 0 && s_tc.target_memory == 0, "an unused target aged out");
	gs_tc_free(&s_tc);
	CHECK(g_tc == NULL, "the cache gone");
	CHECK(live_textures() == 0 && !s_bad_recycle, "every texture given back");
}

static void early_restore_binding(void)
{
	static gs_local_memory mem;
	static u32 changed[32];
	gs_tc_host h = s_tc.host;
	unsigned i;
	memset(&mem, 0, sizeof(mem));
	mem.m_vm_bytes = 2u * VM_SIZE;
	h.mem = &mem;
	gs_tc_init(&s_tc, &h);
	CHECK(s_tc.rb.mem == &mem, "readback backing bound before a view is requested");
	for (i = 0; i < 32; i++) changed[i] = 0xffffffffu;
	gs_tc_pages_restored(&s_tc.rb, changed);
	for (i = 0; i < 16; i++)
	{
		CHECK(s_tc.rb.restored[i] == 0xffffffffu, "early restore keeps lower pages");
		CHECK(s_tc.rb.upper_restored[i] == 0xffffffffu, "early restore keeps upper pages");
	}
	gs_tc_free(&s_tc);
}

int main(int argc, char** argv)
{
	const unsigned long n = argc > 1 ? strtoul(argv[1], NULL, 10) : 4000ul;
	unsigned long step;
	int i;

	s_ops.copy_rect = dev_copy;
	s_dev.m_ops = &s_ops;
	GSConfig.UpscaleMultiplier = 1.0f;
	GSConfig.HWDownloadMode = GS_DOWNLOAD_DISABLED;
	init_cache();
	for (step = 0; step < n; step++)
	{
		s_case = step;
		switch (rnd(16))
		{
			case 0: case 1: case 2: case 3: add_target(); break;
			case 4: case 5: case 6: case 7: case 8: add_source(); break;
			case 9: case 10: drop_sub_targets(); break;
			case 11: case 12: drop_sources_of(); break;
			case 13: case 14: replace_texture(); break;
			default: if (rnd(4)) remove_all(); else release_device(); break;
		}
		check_all();
		if (s_fails > 20)
			break;
	}
	/* (what the cache holds goes with it; the test's own shared ones
	 * are the test's) */
	gs_tc_free(&s_tc);
	CHECK(g_tc == NULL, "the cache gone");
	CHECK(s_tc.temporary == NULL, "no temporary left");
	for (i = 0; i < s_nshared; i++)
		gs_device_recycle(g_gs_device_c, s_shared[i]);
	CHECK(live_textures() == 0, "every texture given back");
	CHECK(!s_bad_recycle, "no texture given back twice");
	s_ntex = 0;
	memset(s_hash, 0, sizeof(s_hash));
	aging();
	early_restore_binding();
	if (s_fails)
	{
		printf("gstccache: %d failures\n", s_fails);
		return 1;
	}
	printf("gstccache: %lu operations, all as the C++ cache did\n", n);
	return 0;
}
