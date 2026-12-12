/* GSTCSources.c held to the C++ it replaced (reference.cpp): random
 * depth-source lookups over random sources and targets - a source found
 * in the map (by format, CLUT, GPU CLUT, TEXA, region and level), a depth
 * target's texture shared (the one at the base pointer, one holding it,
 * a page-translated region of one), a colour target holding the alpha
 * brought up to date or given the depth's RGB, a colour target read as
 * depth, the source kept for the draw or put in the map, its palette
 * attached, or the texture looked up as colour - in two worlds, the C in
 * one and the C++ in the other. Everything each did, what it returned
 * field by field, the targets and the source map are compared. Then
 * sources are made and destroyed in each: what the new one holds, and
 * what destroying gives back (its texture, its palette, its tile map),
 * and that one destroyed already or not a source gives back nothing. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstddef>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCSources.h"
#include "GS/Renderers/HW/GSObjectPool.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include <libretro.h>

bool g_ref_no_depth;
const u32* g_ref_clut;
const void* g_ref_gpu_clut;
u64 g_ref_source_memory;
static int g_ref_preloading;

static int s_fails;
static unsigned long long s_rng = 77;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 10
#define NS 16
#define NP 4
#define NX 8
#define NPOOL 6
struct World
{
	std::vector<long long> log;
	RefTarget t[NT];
	RefSource s[NS];
	gs_tc_palette* pal; /* NP */
	gs_texture tex[NX];
	GSPage2TileMap p2t;
	gs_tc_source_map& map = *new gs_tc_source_map;
};
static World s_w[2];
static int s_cur;
static RefTC s_ref;
static FastList<RefTarget*> s_clists[2];
static gs_tc_sources_env s_env;
static gs_tc_hash_read s_rd;
static gs_tc_source* s_ctemp;
static u64 s_cmem, s_tmem;
static unsigned s_fz_seed;
static u32 s_clut[256] __attribute__((aligned(64)));
static int s_gpu_clut;
/* the reference's pool */
static RefSource* s_rpool;
static bool s_rused[NPOOL];
static std::vector<gs_tc_source*> s_new[2];

void RefLog(long long a, long long b, long long c, long long d, long long e)
{
	const long long v[5] = {a, b, c, d, e};
	s_w[s_cur].log.insert(s_w[s_cur].log.end(), v, v + 5);
}
static void logw(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0) { RefLog(a, b, c, d, e); }

long long RefTargetId(const gs_tc_target* t)
{
	for (int wi = 0; wi < 2; wi++)
		for (int k = 0; k < NT; k++)
			if (t == static_cast<const gs_tc_target*>(&s_w[wi].t[k]))
				return k;
	return -1;
}
long long RefSourceId(const gs_tc_source* s)
{
	for (int wi = 0; wi < 2; wi++)
	{
		if (s >= s_w[wi].s && s < s_w[wi].s + NS)
			return static_cast<const RefSource*>(s) - s_w[wi].s;
		for (size_t k = 0; k < s_new[wi].size(); k++)
			if (s_new[wi][k] == s)
				return 100 + (long long)k;
	}
	return -1;
}
static long long tex_id(const void* t)
{
	for (int wi = 0; wi < 2; wi++)
		if (t >= (const void*)s_w[wi].tex && t < (const void*)(s_w[wi].tex + NX))
			return static_cast<const gs_texture*>(t) - s_w[wi].tex;
	return t ? -2 : -1;
}
static long long pal_id(const gs_tc_palette* p)
{
	for (int wi = 0; wi < 2; wi++)
		if (p >= s_w[wi].pal && p < s_w[wi].pal + NP)
			return p - s_w[wi].pal;
	return p ? -2 : -1;
}

bool RefFrameOrZ(u32 tbp)
{
	const bool r = ((s_fz_seed >> (tbp % 29)) & 3) == 0;
	logw(28, tbp, r);
	return r;
}
RefSource* RefTC::LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA&, const GIFRegCLAMP&,
	const GSVector4i& r, const GSVector2i* lod, const bool, const bool linear, const u32, bool, bool)
{
	logw(29, is_color, (long long)TEX0.U64, r.x * 100000ll + r.y, (r.z * 100000ll + r.w) * 4 + (lod ? 2 : 0) + linear);
	return nullptr;
}
RefSource* RefTC::NewSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA)
{
	for (int k = 0; k < NPOOL; k++)
		if (!s_rused[k])
		{
			s_rused[k] = true;
			s_rpool[k].Init(TEX0, TEXA);
			return &s_rpool[k];
		}
	return nullptr;
}
void RefRecycle(GS_TC_TEX* t) { logw(30, tex_id(t)); }

static void log_any(enum retro_log_level level, const char* fmt, ...)
{
	logw(32, level, (long long)strlen(fmt));
}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

/* --- the C's calls out, as the reference's are --- */
extern "C" {
gs_device* g_gs_device_c;
void gs_device_recycle(gs_device*, gs_texture* t) { logw(30, tex_id(t)); }
void gs_tc_palette_release(gs_tc_palette* p) { logw(31, pal_id(p)); }
void gs_tc_source_update(gs_tc_source* s, const int r[4], int level, const gs_tc_hash_read* rd)
{
	CHECK(rd == &s_rd, "the hash read passed", 0);
	logw(23, RefSourceId(s), r[0] * 100000ll + r[1], r[2] * 100000ll + r[3], level);
}
void gs_tc_source_set_pages(gs_tc_source* s, gs_local_memory* mem, int preloading)
{
	CHECK(mem == s_rd.mem && preloading == g_ref_preloading, "pages set from local memory", 0);
	logw(24, RefSourceId(s));
}
void gs_tc_source_attach_palette(gs_tc_source* s, gs_tc_palette_map* map, const u32* clut, u16 pal, bool need, bool minmax)
{
	CHECK(map == s_env.palettes && clut == s_clut, "the palette from the map and CLUT", 0);
	logw(27, RefSourceId(s), pal, need, minmax);
}
bool gs_tc_copy_rgb_from_depth(gs_tc_target* dst, gs_tc_target* depth_src, void (*update)(gs_tc_target* t), u64* mem, gs_fast_list* heights)
{
	CHECK(update == s_env.update_target && mem == &s_tmem && heights == s_env.heights, "the copy's cache", 0);
	logw(26, RefTargetId(dst), RefTargetId(depth_src));
	return true;
}
void gs_tc_target_rt_alpha(gs_tc_target* t, bool scale) { logw(22, RefTargetId(t) + (scale ? 1000 : 0)); }
bool gs_tc_target_resize_texture_ex(gs_tc_target* t, int w, int h, bool recycle_old)
{
	logw(21, RefTargetId(t), w, h, recycle_old);
	return true;
}
void gs_tc_invalidate_sources_from_target(const gs_tc_target*) {}
void gs_tc_target_apply_dirty(gs_tc_target*) {}
void gs_tc_hash_release(gs_tc_hash_entry*) {}
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory*, const gs_offset*, const int*, u8*, int, const GIFRegTEXA*) {}
}
static void c_update(gs_tc_target* t) { logw(20, RefTargetId(t)); }
static bool c_frame_or_z(void* ctx, u32 tbp)
{
	CHECK(ctx == &s_ref, "the frame or Z context", 0);
	return RefFrameOrZ(tbp);
}

static const u32 s_tpsms[] = {PSMZ32, PSMZ24, PSMZ16, PSMZ16S, PSMCT32, PSMCT24, PSMCT16};
static const u32 s_spsms[] = {PSMZ32, PSMZ24, PSMZ16, PSMCT32, PSMCT24, PSMCT16, PSMT8, PSMT4, PSMT8H};

static GIFRegTEX0 tex0(u32 bp, u32 bw, u32 psm, u32 tw, u32 th)
{
	GIFRegTEX0 t;
	t.U64 = 0;
	t.TBP0 = bp;
	t.TBW = bw;
	t.PSM = psm;
	t.TW = tw;
	t.TH = th;
	return t;
}

static void make_world(u32 base, u32 bw)
{
	unsigned seed[NT][10], sseed[NS][10];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 10; j++)
			seed[k][j] = rnd(1u << 30);
	for (int k = 0; k < NS; k++)
		for (int j = 0; j < 10; j++)
			sseed[k][j] = rnd(1u << 30);
	u32 palsel = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
		lists[0].clear();
		lists[1].clear();
		for (int k = 0; k < NX; k++)
		{
			memset(&w->tex[k], 0, sizeof(w->tex[k]));
			w->tex[k].m_size = GSVector2i(64 * (1 + k), 32 * (1 + (k * 3) % 5));
			w->tex[k].m_format = (k % 3 == 2) ? GSTextureFormatKind::UNorm8 : GSTextureFormatKind::Color;
		}
		for (int k = 0; k < NP; k++)
		{
			for (int j = 0; j < 256; j++)
				w->pal[k].m_clut[j] = (palsel >> (k % 4)) & 1 ? s_clut[j] : s_clut[j] ^ (j == 7);
			w->pal[k].m_pal = k & 1 ? 16 : 256;
		}
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const u32 p = s_tpsms[s[0] % 7];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.m_type = gs_psm[p].depth ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
			t.m_TEX0 = tex0((base + (s[1] % 5) * 32 + (s[1] % 7 == 0 ? s[2] % 32 : 0)) & 0x3fff, s[2] % 3 ? bw : 1 + s[2] % 8, p, 0, 0);
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_unscaled_size.x = 64 * (1 + (int)(s[3] % 6));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[4] % 10));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y - (s[5] % 4 == 0 ? 32 : 0));
			t.m_age = s[5] % 4 == 1 ? 2 : (int)(s[5] >> 4) % 2;
			t.m_used = s[6] % 5 != 0;
			t.m_valid_alpha_low = s[6] & 2;
			t.m_valid_alpha_high = s[6] & 4;
			t.m_valid_rgb = s[6] & 8;
			t.m_32_bits_fmt = s[6] & 16;
			t.m_scale = 1.0f + (s[6] >> 8) % 3;
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&w->tex[s[7] % NX]);
			if (s[8] % 3 == 0)
				gs_tc_target_add_dirty(&t, GSVector4i(0, 0, t.m_unscaled_size.x, s[8] % 2 ? t.m_unscaled_size.y : 32).v,
					p, t.m_TEX0.TBW, RGBAMask{GSUtil::GetChannelMask(p)});
			RefTarget* const tp = &t;
			lists[t.m_type].InsertFront(tp);
		}
		gs_tc_source_map_remove_all(&w->map, [](gs_tc_source*) {});
		for (int k = 0; k < NS; k++)
		{
			const unsigned* s = sseed[k];
			RefSource& src = w->s[k];
			const u32 p = s_spsms[s[0] % 9];
			memset(static_cast<gs_tc_source*>(&src), 0, sizeof(gs_tc_source));
			src.m_alive = GS_TC_SOURCE_ALIVE;
			src.m_TEX0 = tex0((base + (s[1] % 5) * 32) & 0x3fff, s[2] % 3 ? bw : 1 + s[2] % 8, p, 6 + s[3] % 3, 6 + (s[3] >> 4) % 3);
			src.m_base_block = src.m_TEX0.TBP0;
			src.m_block_shift = 14;
			src.m_TEXA.U64 = s[4] % 3;
			src.m_target = s[5] % 4 == 0;
			src.m_palette = s[5] % 3 == 0 ? reinterpret_cast<GS_TC_TEX*>(&w->tex[0]) : nullptr;
			src.m_palette_obj = s[6] % 3 ? &w->pal[s[6] % NP] : nullptr;
			if (s[7] % 3 == 0)
				src.m_region.SetX(0, 64 + (int)(s[7] >> 4) % 1200);
			if (s[7] % 5 == 0)
				src.m_region.SetY(0, 64);
			src.m_lod = s[8] % 4 ? GSVector2i(0, 0) : GSVector2i((int)(s[8] >> 6) % 2, (int)(s[8] >> 4) % 2);
			src.m_end_block = gs_psm_end_block(src.m_TEX0.TBP0, src.m_TEX0.TBW, p, 64, 64);
			const gs_offset off = gs_offset_make(&gs_psm[p].info, src.m_TEX0.TBP0, src.m_TEX0.TBW, p);
			gs_offset_page_looper(&src.m_pages, &off, 0, 0, 64, 64);
			gs_tc_source_map_add(&w->map, &src);
		}
		w->log.clear();
	}
}

static void sig_source(std::vector<long long>& v, const gs_tc_source* s)
{
	if (!s)
	{
		v.push_back(-1);
		return;
	}
	const long long a[] = {RefSourceId(s), (long long)s->m_TEX0.U64, (long long)s->m_TEXA.U64, tex_id(s->m_texture),
		(long long)(s->m_scale * 16), s->m_unscaled_size.x, s->m_unscaled_size.y, s->m_shared_texture, s->m_target,
		s->m_target_direct, s->m_from_target ? RefTargetId(reinterpret_cast<const gs_tc_target*>(s->m_from_target)) : -1, (long long)s->m_from_target_TEX0.U64,
		s->m_32_bits_fmt, s->m_valid_rect.x, s->m_valid_rect.y, s->m_valid_rect.z, s->m_valid_rect.w, s->m_end_block,
		(long long)s->m_region.bits, s->m_alive, s->m_alpha_minmax.max, s->m_alpha_minmax.min, s->m_lod.x, s->m_lod.y};
	v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
}

static void sig_world(std::vector<long long>& v, int wi)
{
	World* const w = &s_w[wi];
	FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
	for (int k = 0; k < NT; k++)
	{
		const RefTarget& t = w->t[k];
		const long long a[] = {t.m_valid.x, t.m_valid.y, t.m_valid.z, t.m_valid.w, (long long)t.m_dirty.count, t.m_age,
			(long long)t.m_TEX0.U64, t.m_unscaled_size.x, t.m_unscaled_size.y};
		v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
	}
	for (int type = 0; type < 2; type++)
		for (RefTarget* t : lists[type])
			v.push_back(RefTargetId(t));
	v.push_back(w->map.count);
	for (u32 p = 0; p < GS_MAX_PAGES; p++)
		for (u16 i = gs_fast_list_first(&w->map.map[p]); i; i = gs_fast_list_next(&w->map.map[p], i))
			v.push_back(p * 1000 + RefSourceId(*static_cast<gs_tc_source* const*>(gs_fast_list_data(&w->map.map[p], i))));
}

/* What a new source holds of what it was made in */
static void sig_init(std::vector<long long>& v, const gs_tc_source* s)
{
	const u8* const b = reinterpret_cast<const u8*>(s);
	v.insert(v.end(), b, b + offsetof(gs_tc_source, m_valid));
	v.insert(v.end(), b + offsetof(gs_tc_source, m_valid_init), b + offsetof(gs_tc_source, m_erase_it));
	v.push_back(s->m_surface_index);
}

/* s, a new one, made to own what destroying gives back, then destroyed
 * (twice, sometimes) */
static void destroy(int wi, gs_tc_source* s, unsigned seed)
{
	World* const w = &s_w[wi];
	s_cur = wi;
	if (s->m_surface_index < w->map.count && w->map.surfaces[s->m_surface_index] == s)
		gs_tc_source_map_remove_at(&w->map, s, [](gs_tc_source*) {});
	s->m_shared_texture = seed % 3 == 0;
	s->m_from_hash_cache = seed % 5 == 0 ? reinterpret_cast<gs_tc_hash_entry*>(&w->p2t) : nullptr;
	s->m_texture = seed % 7 == 0 ? nullptr : reinterpret_cast<GS_TC_TEX*>(&w->tex[(seed >> 3) % NX]);
	s->m_palette_obj = seed % 4 == 1 ? &w->pal[(seed >> 6) % NP] : nullptr;
	s->m_p2t = seed % 2 ? &w->p2t : nullptr;
	w->p2t.refs = 2;
	/* (one destroyed already, or not a source: nothing given back) */
	if (seed % 9 == 0)
	{
		s->m_alive = seed % 2 ? 0 : 0x1234u;
		if (wi == 0)
			gs_tc_source_delete(s, &s_cmem);
		else
			static_cast<RefSource*>(s)->Destroy();
		logw(41, w->p2t.refs, (long long)(wi ? g_ref_source_memory : s_cmem), s->m_alive);
		s->m_alive = GS_TC_SOURCE_ALIVE;
	}
	if (wi == 0)
	{
		gs_tc_source_delete(s, &s_cmem);
#if !GS_OBJECT_POOL_SANITIZED
		/* (a stale pointer to it reads a cleared marker) */
		CHECK(s->m_alive == 0, "the marker cleared", 0);
#endif
	}
	else
	{
		static_cast<RefSource*>(s)->Destroy();
		s_rused[static_cast<RefSource*>(s) - s_rpool] = false;
	}
	logw(40, w->p2t.refs, (long long)(wi ? g_ref_source_memory : s_cmem));
}

static void physical_cache_find(void)
{
	gs_tc_source *low, *high, *item;
	gs_fast_list list;
	gs_tc_source_args args;
	int lod[2] = {0, 0};
	gs_tc_region region;
	unsigned page;
	region.bits = 0;
	low = (gs_tc_source*)calloc(1, sizeof(*low));
	high = (gs_tc_source*)calloc(1, sizeof(*high));
	CHECK(low && high, "physical cache fixtures", 0);
	if (!low || !high)
	{
		free(low);
		free(high);
		return;
	}
	gs_fast_list_init(&list, sizeof(gs_tc_source*));
	low->m_target = high->m_target = true;
	item = low;
	gs_fast_list_insert_front(&list, &item);
	item = high;
	gs_fast_list_insert_front(&list, &item);
	for (page = 0; page < 512; page++)
	{
		memset(&args, 0, sizeof(args));
		args.TEX0.TBP0 = page * 32u;
		args.TEX0.TBW = 1;
		args.TEX0.TW = 6;
		args.TEX0.TH = 5;
		low->m_TEX0 = high->m_TEX0 = args.TEX0;
		low->m_base_block = page * 32u;
		high->m_base_block = page * 32u + 16384u;
		CHECK(gs_tc_source_args_base(&args) == low->m_base_block, "native query base", page);
		args.physical_base_plus_one = high->m_base_block + 1u;
		CHECK(gs_tc_source_args_base(&args) == high->m_base_block, "physical query base", page);
		CHECK(gs_tc_find_source_at(&list, &args.TEX0, &args.TEXA, NULL, NULL, lod, region, false,
				  high->m_base_block) == high,
			"same raw TEX0 high-bank identity", page);
		CHECK(gs_tc_find_source_at(&list, &args.TEX0, &args.TEXA, NULL, NULL, lod, region, false,
				  low->m_base_block) == low,
			"same raw TEX0 low-bank identity", page);
		CHECK(gs_tc_find_source(&list, &args.TEX0, &args.TEXA, NULL, NULL, lod, region, false) == low,
			"legacy lookup ignores high-bank alias", page);
		CHECK(gs_tc_find_source_at(&list, &args.TEX0, &args.TEXA, NULL, NULL, lod, region, false,
				  high->m_base_block + 1u) == NULL,
			"different physical base misses", page);
	}
	gs_fast_list_clear(&list);
	free(low);
	free(high);
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 30000;
	int i, hits[8] = {0};

	gs_util_init();
	physical_cache_find();
	for (int j = 0; j < 256; j++)
		s_clut[j] = j * 0x01010101u;
	for (int wi = 0; wi < 2; wi++)
	{
		s_w[wi].pal = new gs_tc_palette[NP];
		memset(s_w[wi].pal, 0, sizeof(gs_tc_palette) * NP);
		gs_tc_source_map_init(&s_w[wi].map);
	}
	/* the pools (the reference's full of junk) */
	gs_tc_source_pool_init(sizeof(gs_tc_source), NPOOL);
	s_rpool = new RefSource[NPOOL];
	memset(static_cast<void*>(s_rpool), 0xa5, sizeof(RefSource) * NPOOL);
	s_cmem = g_ref_source_memory = 1ull << 40;

	s_ref.m_src.m = &s_w[1].map;
	s_env.src = &s_w[0].map;
	s_env.lists[0] = s_clists[0].C();
	s_env.lists[1] = s_clists[1].C();
	s_env.palettes = reinterpret_cast<gs_tc_palette_map*>(&s_rd);
	s_env.clut = s_clut;
	s_env.rd = &s_rd;
	s_rd.mem = reinterpret_cast<gs_local_memory*>(&s_rd);
	s_env.temporary = &s_ctemp;
	s_env.target_memory = &s_tmem;
	s_env.heights = s_clists[0].C();
	s_env.update_target = c_update;
	s_env.frame_or_z = c_frame_or_z;
	s_env.ctx = &s_ref;
	g_ref_clut = s_clut;

	for (i = 0; i < n; i++)
	{
		const u32 base = rnd(40) << 5, wbw = 1 + rnd(8);
		make_world(base, wbw);
		s_fz_seed = rnd(1u << 30);
		g_ref_no_depth = s_env.no_depth = rnd(10) == 0;
		g_ref_preloading = s_rd.preloading = (int)rnd(3);
		g_ref_gpu_clut = s_env.gpu_clut = rnd(3) ? nullptr : &s_gpu_clut;

		/* the texture: a source's, a target's, or near one */
		GIFRegTEX0 TEX0;
		GIFRegTEXA TEXA;
		GIFRegCLAMP CLAMP;
		const int pick = (int)rnd(3);
		if (pick == 0)
		{
			TEX0 = s_w[0].s[rnd(NS)].m_TEX0;
			if (rnd(4) == 0)
				TEX0.PSM = s_spsms[rnd(9)];
			/* (its height's top bits, or what the lookup does not compare) */
			const int flip = (int)rnd(8);
			if (flip == 0)
				TEX0.TH ^= 4u << rnd(2);
			else if (flip == 1)
				TEX0.TCC ^= 1;
			else if (flip == 2)
				TEX0.CBP = rnd(0x4000);
		}
		else
		{
			const RefTarget& T = s_w[0].t[rnd(NT)];
			TEX0 = tex0(rnd(10) == 0 ? T.m_end_block : (T.m_TEX0.TBP0 + (rnd(3) ? 0 : 32 * rnd(4) + (rnd(3) ? 0 : rnd(32)))) & 0x3fff,
				rnd(4) ? T.m_TEX0.TBW : 1 + rnd(10), rnd(2) ? T.m_TEX0.PSM : s_spsms[rnd(9)], 5 + rnd(5), 5 + rnd(5));
		}
		TEXA.U64 = rnd(3);
		CLAMP.U64 = 0;
		CLAMP.WMS = rnd(2) ? 0 : rnd(4);
		CLAMP.WMT = rnd(2) ? 0 : rnd(4);
		CLAMP.MINU = rnd(3) ? 0 : rnd(64);
		CLAMP.MAXU = rnd(1300);
		CLAMP.MINV = rnd(3) ? 0 : rnd(64);
		CLAMP.MAXV = rnd(2) ? 63 : rnd(1300);
		const int x = rnd(3) ? 0 : (int)rnd(200), y = rnd(3) ? 0 : (int)rnd(200);
		const int shape = (int)rnd(3);
		const GSVector4i r = shape == 0 ? GSVector4i(0, 0, 64 << rnd(3), 32 << rnd(4))
		                                : GSVector4i(x, y, x + 1 + (int)rnd(400), y + 1 + (int)rnd(400));
		const bool is_depth = rnd(2), linear = rnd(2), palette = rnd(3) == 0;

		/* C */
		s_cur = 0;
		s_ctemp = nullptr;
		s_new[0].clear();
		s_new[1].clear();
		gs_tc_source_args a = {};
		a.TEX0 = TEX0;
		a.TEXA = TEXA;
		a.CLAMP = CLAMP;
		memcpy(a.r, r.v, sizeof(a.r));
		a.linear = linear;
		bool as_colour = true;
		gs_tc_source* const cs = gs_tc_lookup_depth_source(&s_env, &a, is_depth, palette, &as_colour);
		if (as_colour)
			s_ref.LookupSource(false, TEX0, TEXA, CLAMP, r, nullptr, false, linear, 0, true, true);
		CHECK(!as_colour || !cs, "a source or a colour lookup, not both", i);
		/* C++ */
		s_cur = 1;
		s_ref.m_temporary_source = nullptr;
		RefSource* const rs = s_ref.LookupDepthSource(is_depth, TEX0, TEXA, CLAMP, r, false, linear, 0, true, true, palette);

		if (cs && RefSourceId(cs) < 0)
			s_new[0].push_back(cs);
		if (rs && RefSourceId(rs) < 0)
			s_new[1].push_back(rs);
		hits[!cs ? 0 : RefSourceId(cs) < 100 ? 1 : 2]++;
		hits[3] += s_ctemp != nullptr;
		hits[4] += as_colour;

		CHECK(s_w[0].log == s_w[1].log, "what each did", i);
		if (s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++)
			{
				printf("   %s:", wi ? "C++" : "C");
				for (long long q : s_w[wi].log)
					printf(" %lld", q);
				printf("\n");
			}
		std::vector<long long> va, vb;
		sig_source(va, cs);
		sig_source(vb, rs);
		CHECK(va == vb, "the source", i);
		CHECK((s_ctemp == nullptr) == (s_ref.m_temporary_source == nullptr) && (!s_ctemp || s_ctemp == cs) &&
			(!s_ref.m_temporary_source || s_ref.m_temporary_source == rs), "the draw's source", i);
		va.clear();
		vb.clear();
		sig_world(va, 0);
		sig_world(vb, 1);
		CHECK(va == vb, "the targets and the source map", i);
		if (s_fails && i < 3)
			break;

		/* a source made and destroyed */
		{
			const GIFRegTEX0 t0 = tex0(rnd(0x4000), rnd(64), s_spsms[rnd(9)], rnd(11), rnd(11));
			GIFRegTEXA ta;
			ta.U64 = ((u64)rnd(1u << 30) << 32) | rnd(1u << 30);
			gs_tc_source* const c = gs_tc_source_new(&t0, &ta);
			RefSource* const rr = s_ref.NewSource(t0, ta);
			CHECK(c && rr, "a slot for each", i);
			if (!c || !rr)
				break;
			va.clear();
			vb.clear();
			sig_init(va, c);
			sig_init(vb, rr);
			CHECK(va == vb, "a new source", i);
			s_new[0].push_back(c);
			s_new[1].push_back(rr);
		}
		const unsigned dseed = rnd(1u << 30);
		s_w[0].log.clear();
		s_w[1].log.clear();
		for (int wi = 0; wi < 2; wi++)
			for (size_t k = 0; k < s_new[wi].size(); k++)
				destroy(wi, s_new[wi][k], dseed + (unsigned)k * 7);
		hits[5] += (int)s_new[0].size();
		CHECK(s_w[0].log == s_w[1].log, "what destroying gave back", i);
		CHECK(s_cmem == g_ref_source_memory, "the sources' memory", i);
	}
	CHECK(hits[0] > n / 20 && hits[1] > n / 50 && hits[2] > n / 20 && hits[3] > n / 100 && hits[4] > n / 50,
		"(the cases reach every path)", 0);
	printf("  %d cases: %d none, %d found, %d made (%d for the draw only), %d looked up as colour; %d sources destroyed\n",
		n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5]);
	for (int wi = 0; wi < 2; wi++)
	{
		gs_tc_source_map_free(&s_w[wi].map);
		delete &s_w[wi].map;
		delete[] s_w[wi].pal;
	}
	delete[] s_rpool;
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
