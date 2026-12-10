/* GSTCSourceUpdate.c held to the C++ it replaced (reference.cpp): the
 * same random sources over random local memory, in two worlds with a
 * texture each, the C run in one and the C++ in the other. What each
 * wrote into its texture (every map and update, with a hash of what it
 * put there) and the sources left (valid blocks, rects held back, levels
 * complete, hashes, alpha) are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCSourceUpdate.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/Common/GSDeviceBase.h"
#include "GS/GSDrawQuery.h"

gs_tc_hash_read g_ref_rd;
u8* g_ref_scratch;

static void quiet(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = quiet;

static int s_fails;
static unsigned long long s_rng = 9;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

/* --- two worlds --- */
struct World;
struct Tex
{
	gs_texture base;
	World* w;
	int id;
};
struct Op
{
	int kind, id, layer, pitch;
	int r[4];
	unsigned long long hash;
	bool operator==(const Op& o) const { return !memcmp(this, &o, sizeof(*this)); }
};
#define MAP_BYTES (2048 * 2048 * 4)
struct World
{
	gs_texture_ops tops;
	Tex tex, pal;
	gs_tc_target from;
	bool map_ok;
	u8* map_buf;
	gs_texture_rect map_r;
	int map_pitch;
	std::vector<Op> log;
	RefSource s;
};
static World s_w[2];

static unsigned long long hash_rows(const u8* p, int rows, size_t row_bytes, int pitch)
{
	unsigned long long h = 1469598103934665603ull, v;
	for (int y = 0; y < rows; y++)
	{
		const u8* q = p + (size_t)y * pitch;
		size_t i;
		for (i = 0; i + 8 <= row_bytes; i += 8)
		{
			memcpy(&v, q + i, 8);
			h = (h ^ v) * 1099511628211ull;
			h ^= h >> 29;
		}
		for (; i < row_bytes; i++)
			h = (h ^ q[i]) * 1099511628211ull;
	}
	return h;
}
static void log_to(World* w, int kind, int layer, int pitch, const gs_texture_rect* r, unsigned long long hash)
{
	Op o;
	memset(&o, 0, sizeof(o));
	o.kind = kind;
	o.id = w->tex.id;
	o.layer = layer;
	o.pitch = pitch;
	if (r)
	{
		o.r[0] = r->left;
		o.r[1] = r->top;
		o.r[2] = r->right;
		o.r[3] = r->bottom;
	}
	o.hash = hash;
	w->log.push_back(o);
}
static size_t bytes_of(const gs_texture* t) { return static_cast<int>(t->m_format) == GS_TEX_UNORM8 ? 1 : 4; }
static int tex_map(gs_texture* t, gs_texture_map* m, const gs_texture_rect* r, int layer)
{
	World* const w = reinterpret_cast<Tex*>(t)->w;
	log_to(w, 1, layer, 0, r, w->map_ok);
	if (!w->map_ok || !r || (size_t)(r->right - r->left) * (r->bottom - r->top) * 4 > MAP_BYTES)
		return 0;
	w->map_r = *r;
	w->map_pitch = (int)(((size_t)(r->right - r->left) * bytes_of(t) + 63) & ~size_t(63));
	memset(w->map_buf, 0xa5, (size_t)w->map_pitch * (r->bottom - r->top));
	m->bits = w->map_buf;
	m->pitch = w->map_pitch;
	return 1;
}
static void tex_unmap(gs_texture* t)
{
	World* const w = reinterpret_cast<Tex*>(t)->w;
	log_to(w, 2, 0, w->map_pitch, &w->map_r,
		hash_rows(w->map_buf, w->map_r.bottom - w->map_r.top, (size_t)(w->map_r.right - w->map_r.left) * bytes_of(t), w->map_pitch));
}
static int tex_update(gs_texture* t, const gs_texture_rect* r, const void* data, int pitch, int layer)
{
	log_to(reinterpret_cast<Tex*>(t)->w, 3, layer, pitch, r,
		hash_rows(static_cast<const u8*>(data), r->bottom - r->top, (size_t)(r->right - r->left) * bytes_of(t), pitch));
	return 1;
}
/* (the hash cache's lookup, which this does not reach) */
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_texture(gs_device*, int, int, int, unsigned, bool) { return nullptr; }
void gs_device_recycle(gs_device*, gs_texture*) {}
void gs_tc_target_apply_dirty(gs_tc_target*) {}
int gs_device_mipmap_levels_for_size(int, int) { return 1; }
GIFRegTEX0 gs_draw_tex0_layer(const gs_draw_query*, u32) { GIFRegTEX0 t; t.U64 = 0; return t; }
}

/* --- the sources, the same in both worlds --- */
static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32, PSMZ16};

static void make_source(int case_no)
{
	unsigned s[24];
	for (int j = 0; j < 24; j++)
		s[j] = rnd(1u << 30);
	(void)case_no;
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		RefSource& x = w->s;
		const u32 psm = s_psms[s[0] % 11];
		const bool pal = gs_psm[psm].pal > 0 && s[1] % 3 != 0;
		w->tops.map = tex_map;
		w->tops.unmap = tex_unmap;
		w->tops.update = tex_update;
		w->map_ok = s[2] % 3 != 0;
		memset(&w->tex, 0, sizeof(w->tex));
		w->tex.w = w;
		w->tex.id = 1;
		w->tex.base.m_ops = &w->tops;
		w->tex.base.m_format = static_cast<decltype(w->tex.base.m_format)>(pal ? GS_TEX_UNORM8 : GS_TEX_COLOR);
		memset(&w->from, 0, sizeof(w->from));
		w->from.m_age = 5;
		memset(static_cast<gs_tc_source*>(&x), 0, sizeof(gs_tc_source));
		x.m_texture = reinterpret_cast<GS_TC_TEX*>(&w->tex.base);
		x.m_palette = pal ? reinterpret_cast<GS_TC_TEX*>(&w->pal.base) : nullptr;
		x.m_from_target = s[3] % 3 == 0 ? reinterpret_cast<GSTCTarget*>(&w->from) : nullptr;
		x.m_age = 9;
		x.m_TEX0.U64 = 0;
		x.m_base_block = x.m_TEX0.TBP0;
		x.m_block_shift = 14;
		x.m_TEX0.PSM = psm;
		x.m_TEX0.TBP0 = s[4] % 16384;
		x.m_base_block = x.m_TEX0.TBP0;
		x.m_block_shift = 14;
		x.m_TEX0.TBW = 1 + s[5] % 16;
		/* (mostly small enough to go block by block; some preloaded; some past 11) */
		x.m_TEX0.TW = s[6] % 7 == 0 ? 9 + s[6] % 4 : 2 + s[6] % 8;
		x.m_TEX0.TH = s[7] % 7 == 0 ? 9 + s[7] % 4 : 2 + s[7] % 8;
		x.m_TEXA.U64 = 0;
		x.m_TEXA.TA0 = s[8] & 0xff;
		x.m_TEXA.TA1 = (s[8] >> 8) & 0xff;
		x.m_TEXA.AEM = (s[8] >> 16) & 1;
		x.m_region.bits = 0;
		if (s[9] % 3 == 0)
		{
			const int mx = (int)(s[10] % 200), my = (int)(s[11] % 200);
			gs_tc_region_set_x(&x.m_region, mx, mx + 1 + (int)(s[10] >> 8) % 300);
			if (s[9] % 2)
				gs_tc_region_set_y(&x.m_region, my, my + 1 + (int)(s[11] >> 8) % 300);
		}
		x.m_repeating = s[12] % 4 == 0;
		/* (bits set either way: not yet cleared, they are stale) */
		x.m_valid_init = s[13] % 2;
		for (int j = 0; j < GS_MAX_PAGES; j += 1 + (int)(s[14] % 7))
			x.m_valid[j] = s[15] * (u32)(j + 1);
		x.m_complete_layers = s[16] % 3 == 0 ? (u8)(s[16] >> 4) : 0;
		x.m_target = s[17] % 30 == 0;
		x.m_from_hash_cache = s[17] % 29 == 1 ? reinterpret_cast<gs_tc_hash_entry*>(&w->pal) : nullptr;
		x.m_valid_alpha_minmax = s[18] % 2;
		x.m_alpha_minmax.min = (u8)(s[18] >> 4);
		x.m_alpha_minmax.max = (u8)(s[18] >> 12);
		x.m_valid_hashes = s[19] % 3 == 0 ? (u8)(s[19] >> 4) : 0;
		for (int j = 0; j < 7; j++)
		{
			x.m_layer_hash[j] = s[20] * (j + 3ull);
			x.m_layer_TEX0[j].U64 = s[21] % 4 == 0 ? x.m_TEX0.U64 : 0;
		}
		w->log.clear();
	}
}

/* Both sources the same but where each points into its own world */
static bool same_sources()
{
	static gs_tc_source a, b;
	a = s_w[0].s;
	b = s_w[1].s;
	a.m_texture = b.m_texture = nullptr;
	a.m_palette = b.m_palette = nullptr;
	a.m_from_target = b.m_from_target = nullptr;
	a.m_from_hash_cache = b.m_from_hash_cache = nullptr;
	if (getenv("DUMP") && memcmp(&a, &b, sizeof(a)))
	{
		const unsigned char* p = reinterpret_cast<const unsigned char*>(&a);
		const unsigned char* q = reinterpret_cast<const unsigned char*>(&b);
		for (size_t k = 0; k < sizeof(a); k++)
			if (p[k] != q[k])
			{
				printf("differs at %zu (m_valid %zu, write %zu, hashes %zu, layer_hash %zu, minmax %zu, complete %zu)\n", k,
					offsetof(gs_tc_source, m_valid), offsetof(gs_tc_source, m_write), offsetof(gs_tc_source, m_valid_hashes),
					offsetof(gs_tc_source, m_layer_hash), offsetof(gs_tc_source, m_alpha_minmax), offsetof(gs_tc_source, m_complete_layers));
				break;
			}
	}
	return !memcmp(&a, &b, sizeof(a)) && s_w[0].from.m_age == s_w[1].from.m_age;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 6000;
	static gs_local_memory mem;
	static u32 clut[256];
	int i, hits[5] = {0, 0, 0, 0, 0};

	gs_util_init();
	if (!gs_local_memory_init(&mem))
	{
		printf("FAIL: no local memory\n");
		return 1;
	}
	for (i = 0; i < 256; i++)
		clut[i] = (u32)i * 0x01030507u;
	mem.m_clut32 = clut;
	static std::vector<u8> sc0(GS_TC_SCRATCH_SIZE + 64), sc1(GS_TC_SCRATCH_SIZE + 64), mb0(MAP_BYTES), mb1(MAP_BYTES);
	u8* const scratch_c = reinterpret_cast<u8*>((reinterpret_cast<uintptr_t>(sc0.data()) + 31) & ~uintptr_t(31));
	g_ref_scratch = reinterpret_cast<u8*>((reinterpret_cast<uintptr_t>(sc1.data()) + 31) & ~uintptr_t(31));
	s_w[0].map_buf = mb0.data();
	s_w[1].map_buf = mb1.data();

	for (i = 0; i < n; i++)
	{
		if (i % 256 == 0)
		{
			u32* const vm = reinterpret_cast<u32*>(mem.m_vm8);
			u32 x = rnd(1u << 30) | 1u;
			const u32 flat = rnd(4) == 0 ? rnd(1u << 31) : 0;
			for (u32 j = 0; j < 1024 * 1024; j++)
			{
				x = x * 1664525u + 1013904223u;
				vm[j] = flat ? flat : x;
			}
		}
		make_source(i);
		gs_tc_hash_read rd;
		rd.mem = &mem;
		rd.q = nullptr;
		rd.scratch = scratch_c;
		rd.preloading = rnd(3) ? GS_PRELOAD_FULL : rnd(2) ? GS_PRELOAD_PARTIAL : GS_PRELOAD_OFF;
		rd.mipmap_mode = 0;
		rd.partial = rnd(3) != 0;
		g_ref_rd = rd;
		g_ref_rd.scratch = g_ref_scratch;
		/* (now and then the level's real hash kept, valid or not) */
		if (rnd(3) == 0)
		{
			/* (through a scratch of its own: what the worlds' hold is read
			 * past what is written, for a palette's alpha) */
			static std::vector<u8> sc2(GS_TC_SCRATCH_SIZE + 64);
			u8* const own = reinterpret_cast<u8*>((reinterpret_cast<uintptr_t>(sc2.data()) + 31) & ~uintptr_t(31));
			const u64 h = gs_tc_hash_texture(&mem, &s_w[0].s.m_TEX0, &s_w[0].s.m_TEXA, s_w[0].s.m_region, own);
			const u8 valid = (u8)(rnd(2) ? 0x7f : 0x7e);
			for (int wi = 0; wi < 2; wi++)
			{
				s_w[wi].s.m_layer_hash[0] = h;
				s_w[wi].s.m_valid_hashes = valid;
			}
		}

		/* (a few calls on one source: blocks already valid, levels
		 * complete, the hash again) */
		const int calls = 1 + (int)rnd(3);
		for (int c = 0; c < calls; c++)
		{
			const int tw = 1 << s_w[0].s.m_TEX0.TW, th = 1 << s_w[0].s.m_TEX0.TH;
			const int x0 = (int)rnd((unsigned)std::min(tw + 40, 2200)), y0 = (int)rnd((unsigned)std::min(th + 40, 2200));
			const GSVector4i r = rnd(4) ? GSVector4i(x0, y0, x0 + 1 + (int)rnd(200), y0 + 1 + (int)rnd(160))
			                            : GSVector4i(0, 0, tw, th);
			const int level = rnd(3) ? 0 : (int)rnd(7);
			if (c > 0 && rnd(2))
			{
				s_w[0].s.m_complete_layers = s_w[1].s.m_complete_layers = 0;
				if (rnd(2))
					memset(s_w[0].s.m_valid, 0, sizeof(s_w[0].s.m_valid)), memset(s_w[1].s.m_valid, 0, sizeof(s_w[1].s.m_valid));
			}
			if (rnd(4))
			{
				gs_tc_source_update(&s_w[0].s, r.v, level, &rd);
				s_w[1].s.Update(r, level);
			}
			else
			{
				GIFRegTEX0 t = s_w[0].s.m_TEX0;
				if (rnd(2))
				{
					t.TBP0 = (t.TBP0 + 64 * (1 + rnd(40))) & 0x3fff;
					t.TW = t.TW > 2 ? t.TW - 1 : t.TW;
				}
				const int layer = (int)rnd(8);
				gs_tc_source_update_layer(&s_w[0].s, &t, r.v, layer, &rd);
				s_w[1].s.UpdateLayer(t, r, layer);
				hits[4]++;
			}
		}
		for (const Op& o : s_w[0].log)
		{
			hits[0] += o.kind == 3;
			hits[1] += o.kind == 2;
		}
		hits[2] += s_w[0].s.m_valid_hashes != 0;
		if (!(s_w[0].log == s_w[1].log) && getenv("DUMP") && s_fails < 2)
			for (int wi = 0; wi < 2; wi++)
				for (const Op& o : s_w[wi].log)
					printf("w%d k%d L%d p%d [%d %d %d %d] h%llx\n", wi, o.kind, o.layer, o.pitch, o.r[0], o.r[1], o.r[2], o.r[3], o.hash);
		CHECK(s_w[0].log == s_w[1].log, "what went into the texture", i);
		CHECK(same_sources(), "the sources left", i);
	}
	CHECK(hits[0] > n / 4 && hits[1] > n / 10 && hits[2] > n / 10 && hits[4] > n / 10, "(the cases reach every path)", 0);
	printf("  %d cases: %d updates, %d maps, %d hashed, %d by layer\n", n, hits[0], hits[1], hits[2], hits[4]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
