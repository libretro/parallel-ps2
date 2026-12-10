/* The merged source (gs_tc_create_merged_source, GSTCSourceCreate.c) held
 * to the C++ it replaced (reference.cpp): random textures over random
 * render targets - each page copied from the target holding it (many at
 * once where the widths match, the part a target has valid, by surface
 * offset inside one), the pages none holds and the parts not valid
 * preloaded from local memory (through a mapped texture or the scratch
 * and an update), the copies batched by texture into one target (by the
 * device's batch call or a stretch each), the source made with its
 * pages - in two worlds, the C in one and the C++ in the other.
 * Everything each did (local memory's reads, the device's calls with
 * their rectangles to the bit), what it made, the memory counted and the
 * source map are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include <libretro.h>

bool g_ref_preload;
u8* g_ref_scratch;
RefDevice g_ref_device;

static int s_fails;
static unsigned long long s_rng = 29;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 8
#define NC 4
#define MAPSZ (4u << 20)
struct World
{
	std::vector<long long> log;
	RefTarget t[NT];
	gs_texture ttex[NT];
	gs_texture made[NC];
	int nmade;
	u8* mapbuf;
	gs_tc_source_map& map = *new gs_tc_source_map;
	int make_calls, map_calls;
};
static World s_w[2];
static int s_cur;
static FastList<RefTarget*> s_clists[2];
static gs_tc_sources_env s_env;
static gs_tc_hash_read s_rd;
static u64 s_cmem;
static unsigned s_seed;
static u8* s_scratch;

static void logw(long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0)
{
	const long long v[5] = {a, b, c, d, e};
	s_w[s_cur].log.insert(s_w[s_cur].log.end(), v, v + 5);
}
void RefLog(long long a, long long b, long long c, long long d, long long e) { logw(a, b, c, d, e); }
static long long f4(const float* f)
{
	unsigned long long h = 1469598103934665603ull;
	for (int k = 0; k < 4; k++)
	{
		u32 b;
		memcpy(&b, &f[k], 4);
		h = (h ^ b) * 1099511628211ull;
	}
	return (long long)h;
}
static long long rect4(const int* r) { return (((r[0] * 4096ll + r[1]) * 4096ll + r[2]) * 4096ll) + r[3]; }
static long long tex_id(const void* t)
{
	if (!t)
		return -1;
	for (int wi = 0; wi < 2; wi++)
	{
		for (int k = 0; k < NT; k++)
			if (t == &s_w[wi].ttex[k])
				return k;
		for (int k = 0; k < NC; k++)
			if (t == &s_w[wi].made[k])
				return 100 + k;
	}
	return -2;
}
/* where a read lands: the mapped texture or the scratch, and how far in */
static long long where(const u8* p)
{
	World* const w = &s_w[s_cur];
	if (p >= w->mapbuf && p < w->mapbuf + MAPSZ)
		return p - w->mapbuf;
	if (p == s_scratch)
		return -7;
	return -9;
}

/* --- local memory's reads, alike from both --- */
static void rtx_log(u32 bp, u32 bw, u32 psm, const int* r, const u8* dst, int pitch, const GIFRegTEXA* TEXA)
{
	logw(70, bp * 10000ll + bw * 100 + psm, rect4(r), where(dst), pitch * 4ll + (long long)TEXA->U64 % 4);
}
void RefRtx(const GSOffset& off, const GSVector4i& r, u8* dst, int pitch, const GIFRegTEXA& TEXA)
{
	rtx_log(off.bp(), off.bw(), off.psm(), r.v, dst, pitch, &TEXA);
}
static void c_rtx(gs_local_memory* mem, const gs_offset* off, const int r[4], u8* dst, int pitch, const GIFRegTEXA* TEXA)
{
	CHECK(mem == s_rd.mem, "local memory", 0);
	rtx_log(off->bp, gs_offset_bw(off), off->psm, r, dst, pitch, TEXA);
}

/* --- textures and the device --- */
static int tex_map(gs_texture* t, gs_texture_map* m, const gs_texture_rect* r, int layer)
{
	const bool ok = ((s_seed >> (s_w[s_cur].map_calls++ % 4)) & 3) != 0;
	logw(71, tex_id(t), r != nullptr, layer, ok);
	if (ok)
	{
		m->bits = s_w[s_cur].mapbuf;
		m->pitch = t->m_size.x * 4;
	}
	return ok;
}
static int tex_update(gs_texture* t, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	logw(72, tex_id(t), rect4(reinterpret_cast<const int*>(r)), where(static_cast<const u8*>(data)), pitch * 8ll + layer);
	return 1;
}
static void tex_unmap(gs_texture* t) { logw(73, tex_id(t)); }
static gs_texture_ops s_tops;

static gs_texture* make_tex(int w, int h, unsigned fmt)
{
	World* const wd = &s_w[s_cur];
	if (((s_seed >> (8 + wd->make_calls++ % 6)) & 7) == 0 || wd->nmade == NC)
		return nullptr;
	gs_texture* const t = &wd->made[wd->nmade++];
	memset(t, 0, sizeof(*t));
	t->m_ops = &s_tops;
	t->m_size.x = w;
	t->m_size.y = h;
	t->m_format = static_cast<GSTextureFormatKind>(fmt);
	return t;
}
static void dev_draw_multi(gs_device*, const gs_multi_stretch_rect* rects, u32 n, gs_texture* d, int shader)
{
	logw(74, n, tex_id(d), shader);
	for (u32 k = 0; k < n; k++)
		logw(75, tex_id(rects[k].src), f4(&rects[k].src_rect.x), f4(&rects[k].dst_rect.x), rects[k].linear * 16 + rects[k].wmask.key);
}
static void dev_stretch(gs_device*, gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr, int shader, bool linear)
{
	logw(76, tex_id(s) * 1000 + tex_id(d), f4(&sr->x), f4(&dr->x), shader * 2 + linear);
}
static void dev_stretch_mask(gs_device*, gs_texture* s, const gs_rectf* sr, gs_texture* d, const gs_rectf* dr, bool r, bool g, bool b,
	bool a, int shader)
{
	logw(77, tex_id(s) * 1000 + tex_id(d), f4(&sr->x), f4(&dr->x), shader * 16 + r * 8 + g * 4 + b * 2 + a);
}
static gs_device_ops s_ops;
static gs_device s_dev;

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

extern "C" {
GSLocalMemoryPsm gs_lm_psm_table[64];
gs_device* g_gs_device_c = &s_dev;
gs_texture* gs_device_create_render_target(gs_device*, int w, int h, unsigned format, bool clear)
{
	logw(56, w, h, format * 2 + clear);
	return make_tex(w, h, format);
}
gs_texture* gs_device_create_texture(gs_device*, int w, int h, int levels, unsigned format, bool prefer_reuse)
{
	logw(57, w * 10000ll + h, levels, format * 2 + prefer_reuse);
	return make_tex(w, h, format);
}
int gs_device_mipmap_levels_for_size(int, int) { return 1; }
void gs_device_recycle(gs_device*, gs_texture* t) { logw(58, tex_id(t)); }
void gs_tc_palette_release(gs_tc_palette*) {}
void gs_tc_target_rt_alpha(gs_tc_target*, bool) {}
void gs_tc_invalidate_type(const gs_tc_drop_env*, int, u32, u32, u32, bool, const gs_tc_target*) {}
void gs_tc_park_flush(gs_tc_park*, gs_tc_drop*, u32, u32, const gs_tc_drop_env*) {}
gs_tc_hash_entry* gs_tc_hash_lookup(gs_tc_hash_cache*, const gs_tc_hash_read*, const GIFRegTEX0*, const GIFRegTEXA*, bool*, const u32*,
	const int*, gs_tc_region) { return nullptr; }
void gs_tc_source_attach_palette(gs_tc_source*, gs_tc_palette_map*, const u32*, u16, bool, bool) {}
void gs_tc_source_attach_gpu_clut(gs_tc_source*, GS_TC_TEX*) {}
void gs_tc_source_set_pages(gs_tc_source*, gs_local_memory*, int) {}
void gs_tc_source_update(gs_tc_source*, const int*, int, const gs_tc_hash_read*) {}
void gs_tc_hash_release(gs_tc_hash_entry*) {}
void gs_tc_target_apply_dirty(gs_tc_target*) {}
void gs_tc_invalidate_sources_from_target(const gs_tc_target*) {}
bool gs_tc_full_rect_dirty_mask(gs_tc_target*, u32) { return false; }
bool gs_tc_target_resize_texture_ex(gs_tc_target*, int, int, bool) { return true; }
bool gs_tc_copy_rgb_from_depth(gs_tc_target*, gs_tc_target*, void (*)(gs_tc_target*), u64*, gs_fast_list*) { return true; }
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory*, const gs_offset*, const int*, u8*, int, const GIFRegTEXA*) {}
}

static const u32 s_psms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMZ32};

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

static void make_world(u32 base, u32 bw, RefTC* ref)
{
	unsigned seed[NT][10];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 10; j++)
			seed[k][j] = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		FastList<RefTarget*>* const lists = wi ? ref->m_dst : s_clists;
		lists[0].clear();
		lists[1].clear();
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			static const float scales[] = {1.0f, 2.0f, 1.5f};
			const u32 p = s_psms[s[0] % 7];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.m_type = GS_TC_RENDER_TARGET;
			/* (at the texture's pages, its width or another) */
			t.m_TEX0 = tex0((base + (s[1] % 6) * 32 * (s[1] % 3 ? 1 : bw)) & 0x3fff, s[2] % 3 ? bw : 1 + s[2] % 8, p, 0, 0);
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_unscaled_size.x = 64 * (1 + (int)(s[3] % 8));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[4] % 12));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = GSVector4i(s[5] % 3 == 0 ? (int)(s[5] >> 4) % 64 : 0, s[5] % 4 == 0 ? (int)(s[5] >> 8) % 32 : 0,
				t.m_unscaled_size.x - (s[6] % 3 == 0 ? (int)(s[6] >> 4) % 48 : 0), t.m_unscaled_size.y - (s[6] % 4 == 0 ? 16 : 0));
			t.m_scale = scales[s[7] % 3];
			gs_texture& tx = w->ttex[k];
			memset(&tx, 0, sizeof(tx));
			tx.m_ops = &s_tops;
			tx.m_size.x = (int)(t.m_unscaled_size.x * t.m_scale) + (s[8] % 4 == 0 ? 64 : 0);
			tx.m_size.y = (int)(t.m_unscaled_size.y * t.m_scale);
			tx.m_format = GSTextureFormatKind::Color;
			t.m_texture = static_cast<GSTexture*>(&tx);
			RefTarget* const tp = &t;
			if (s[9] % 5)
				lists[0].InsertFront(tp);
		}
		w->nmade = 0;
		w->make_calls = w->map_calls = 0;
		gs_flat_map_clear(wi ? &ref->m_surface_offset_cache : s_env.offsets);
		w->log.clear();
	}
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 20000;
	int i, hits[8] = {0};
	static RefTC ref = {{}, {s_w[1].map}, {}, 0};
	static gs_flat_map_t coffsets;

	gs_util_init();
	gs_tc_source_pool_init(sizeof(gs_tc_source), 4);
	gs_tc_merged_init();
	RefMergedInit();
	s_scratch = static_cast<u8*>(malloc(1 << 20));
	g_ref_scratch = s_scratch;
	for (int wi = 0; wi < 2; wi++)
	{
		gs_tc_source_map_init(&s_w[wi].map);
		s_w[wi].mapbuf = static_cast<u8*>(malloc(MAPSZ));
	}
	gs_tc_surface_offset_cache_init(&coffsets);
	gs_tc_surface_offset_cache_init(&ref.m_surface_offset_cache);
	for (int p = 0; p < 64; p++)
		gs_lm_psm_table[p].rtx.fn = c_rtx;
	s_tops.map = tex_map;
	s_tops.update = tex_update;
	s_tops.unmap = tex_unmap;
	s_ops.stretch_rect = dev_stretch;
	s_ops.stretch_rect_mask = dev_stretch_mask;
	s_dev.m_ops = &s_ops;

	s_env.src = &s_w[0].map;
	s_env.lists[0] = s_clists[0].C();
	s_env.lists[1] = s_clists[1].C();
	s_env.rd = &s_rd;
	s_rd.mem = reinterpret_cast<gs_local_memory*>(&s_rd);
	s_rd.scratch = s_scratch;
	s_env.source_memory = &s_cmem;
	s_env.offsets = &coffsets;

	for (i = 0; i < n; i++)
	{
		const u32 base = rnd(40) << 5, bw = 1 + rnd(8);
		make_world(base, bw, &ref);
		s_seed = rnd(1u << 30);
		g_ref_preload = s_env.preload_frame = rnd(3) != 0;
		s_ops.draw_multi_stretch_rects = rnd(2) ? dev_draw_multi : nullptr;

		const GIFRegTEX0 TEX0 = tex0(base, bw, rnd(3) ? s_psms[rnd(5)] : s_psms[rnd(7)], 5 + rnd(4), 5 + rnd(5));
		GIFRegTEXA TEXA;
		TEXA.U64 = rnd(4);
		GIFRegCLAMP CLAMP;
		CLAMP.U64 = 0;
		CLAMP.WMS = rnd(2) ? 0 : rnd(4);
		CLAMP.WMT = rnd(2) ? 0 : rnd(4);
		CLAMP.MINU = rnd(2) ? 0 : rnd(64);
		CLAMP.MAXU = 64 + rnd(700);
		CLAMP.MINV = rnd(2) ? 0 : rnd(64);
		CLAMP.MAXV = 32 + rnd(400);
		const gs_tc_region region = gs_tc_region_create(TEX0, CLAMP);
		static const float scales[] = {1.0f, 2.0f, 1.5f};
		const float scale = scales[rnd(3)];

		/* (no source to be had now and then) */
		gs_tc_source* taken[4] = {};
		const bool full = rnd(16) == 0;
		if (full)
		{
			GIFRegTEXA z;
			z.U64 = 0;
			for (int k = 0; k < 4; k++)
				taken[k] = gs_tc_source_new(&TEX0, &z);
		}
		s_cur = 0;
		s_cmem = 1000000;
		gs_tc_source* const cs = gs_tc_create_merged_source(&s_env, TEX0, TEXA, region, scale);
		s_cur = 1;
		ref.m_source_memory_usage = 1000000;
		GSTCSourceRegion rr;
		rr.bits = region.bits;
		RefSource* const rs = ref.CreateMergedSource(TEX0, TEXA, rr, scale);

		for (int k = 0; k < 4; k++)
			if (taken[k])
			{
				u64 m = 0;
				gs_tc_source_delete(taken[k], &m);
			}
		hits[cs ? 1 : 0]++;
		hits[6] += full;
		for (size_t k = 0; k < s_w[0].log.size(); k += 5)
		{
			const long long c = s_w[0].log[k];
			hits[2] += c == 70 && s_w[0].log[k + 3] >= 0;
			hits[3] += c == 70 && s_w[0].log[k + 3] == -7;
			hits[4] += c == 75;
			hits[5] += c == 76;
		}
		CHECK(s_w[0].log == s_w[1].log, "what each did", i);
		if (s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++)
			{
				printf("   %s:", wi ? "C++" : "C");
				for (long long q : s_w[wi].log)
					printf(" %lld", q);
				printf("\n");
			}
		CHECK((cs == nullptr) == (rs == nullptr), "whether one was made", i);
		if (cs && rs)
		{
			u32 a, b;
			memcpy(&a, &cs->m_scale, 4);
			memcpy(&b, &rs->m_scale, 4);
			CHECK(cs->m_TEX0.U64 == rs->m_TEX0.U64 && cs->m_TEXA.U64 == rs->m_TEXA.U64 && tex_id(cs->m_texture) == tex_id(rs->m_texture) &&
				a == b && cs->m_unscaled_size.x == rs->m_unscaled_size.x && cs->m_unscaled_size.y == rs->m_unscaled_size.y &&
				cs->m_end_block == rs->m_end_block && cs->m_target == rs->m_target && cs->m_alive == rs->m_alive &&
				!memcmp(&cs->m_pages, &rs->m_pages, sizeof(cs->m_pages)), "the source", i);
		}
		CHECK(s_cmem == ref.m_source_memory_usage, "the memory counted", i);
		CHECK(s_w[0].map.count == s_w[1].map.count, "the source map", i);
		if (s_fails && i < 3)
			break;
		for (int wi = 0; wi < 2; wi++)
		{
			gs_tc_source* const s = wi ? static_cast<gs_tc_source*>(rs) : cs;
			gs_tc_source_map_remove_all(&s_w[wi].map, [](gs_tc_source*) {});
			if (s)
			{
				u64 m = 0;
				s->m_shared_texture = true;
				gs_tc_source_delete(s, &m);
			}
		}
	}
	CHECK(hits[0] > n / 50 && hits[1] > n / 5 && hits[2] > n / 20 && hits[3] > n / 20 && hits[4] > n / 5 && hits[5] > n / 5,
		"(the cases reach every path)", 0);
	printf("  %d cases: %d none, %d made; %d pages read into the mapped texture, %d through the scratch, %d batched copies, "
		"%d stretched one by one\n", n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5]);
	for (int wi = 0; wi < 2; wi++)
	{
		gs_tc_source_map_free(&s_w[wi].map);
		delete &s_w[wi].map;
		free(s_w[wi].mapbuf);
	}
	free(s_scratch);
	gs_flat_map_free(&coffsets);
	gs_flat_map_free(&ref.m_surface_offset_cache);
	gs_tc_merged_free();
	RefMergedFree();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
