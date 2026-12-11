/* GSTCDisplay.c held to the C++ it replaced (reference.cpp): random
 * targets at page rows of one another seeded from what encloses them and
 * folded back for display, grown to what a display reads, frames looked
 * for in random transfer queues, and the targets inside a write or at a
 * draw of the other kind losing channels or going - in two worlds with a
 * device each, the C in one and the C++ in the other. Everything each
 * did to its device and cache (copies and stretches, textures made and
 * given back, targets brought up to date, their sources dropped, targets
 * destroyed or made), the targets left field by field, the lists, the
 * heights, the transfers left and the memory count are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include <libretro.h>

GSDevice* g_ref_device;
RefHW* g_ref_hw;

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

static int s_fails;
static unsigned long long s_rng = 57;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 10
#define NX 256
struct World;
struct Tex
{
	gs_texture base;
	World* w;
	int id;
};
struct World
{
	alignas(32) unsigned char dev[sizeof(GSDevice)];
	gs_device_ops ops;
	Tex tex[NX];
	int made;
	std::vector<long long> log;
	RefTarget t[NT];
	bool alive[NT];
	gs_array_t transfers;
};
static World s_w[2];
static RefTC s_ref;
static FastList<RefTarget*> s_clists[2];
static FastList<gs_tc_target_height> s_cheights;
static u64 s_cmem;
static gs_tc_drop_env s_env;
static bool s_fail_create;

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static int id_of(const void* t) { return t ? reinterpret_cast<const Tex*>(t)->id : -1; }
static World* world_of_target(const gs_tc_target* t)
{
	return t >= &s_w[1].t[0] && t < &s_w[1].t[NT] ? &s_w[1] : &s_w[0];
}
static long long fbits(float f)
{
	u32 b;
	memcpy(&b, &f, 4);
	return b;
}
static void logw(World* w, long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0, long long f = 0)
{
	const long long v[6] = {a, b, c, d, e, f};
	w->log.insert(w->log.end(), v, v + 6);
}
static Tex* make_tex(World* w, int x, int y, unsigned format, int type)
{
	Tex* t = &w->tex[w->made % NX];
	memset(t, 0, sizeof(*t));
	t->w = w;
	t->id = w->made++;
	t->base.m_size.x = x;
	t->base.m_size.y = y;
	t->base.m_format = static_cast<decltype(t->base.m_format)>(format);
	t->base.m_type = static_cast<decltype(t->base.m_type)>(type);
	return t;
}
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	World* const wd = world_of(dev);
	logw(wd, 1, w, h, format, clear);
	return s_fail_create ? nullptr : &make_tex(wd, w, h, format, GS_TEXTYPE_RENDER_TARGET)->base;
}
gs_texture* gs_device_create_depth_stencil(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	World* const wd = world_of(dev);
	logw(wd, 9, w, h, format, clear);
	return s_fail_create ? nullptr : &make_tex(wd, w, h, format, GS_TEXTYPE_DEPTH_STENCIL)->base;
}
void gs_device_recycle(gs_device* dev, gs_texture* t) { logw(world_of(dev), 2, id_of(t)); }
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t) { logw(&s_w[0], 5, static_cast<const RefTarget*>(t)->id); }
void gs_tc_target_apply_dirty(gs_tc_target* t)
{
 if (t->m_block_shift == 15 && t->m_dirty.count)
 { logw(&s_w[0], 94); t->m_dirty.count = 0; }
}
}
static void op_copy(gs_device* d, gs_texture* s, gs_texture* t, const gs_recti* r, u32 x, u32 y)
{
	logw(world_of(d), 3, id_of(s), id_of(t), r->x * 100000ll + r->y, r->z * 100000ll + r->w, x * 100000ll + y);
}
static void op_stretch(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, int shader, bool linear)
{
	logw(world_of(d), 4, id_of(s) * 1000 + id_of(t), fbits(sr->x) << 32 | fbits(sr->y), fbits(sr->z) << 32 | fbits(sr->w),
		fbits(dr->x) << 32 | fbits(dr->y), (fbits(dr->z) << 32 | fbits(dr->w)) ^ (shader * 7 + linear));
}

static void c_update(void*, gs_tc_target* t) { logw(&s_w[0], 6, static_cast<RefTarget*>(t)->id); }
static void c_destroy(void*, gs_tc_target* t)
{
	RefTarget* const r = static_cast<RefTarget*>(t);
	logw(&s_w[0], 7, r->id);
	s_w[0].alive[r->id] = false;
}
void RefTarget::Update() { logw(&s_w[1], 6, id); }
void RefInvalidateSources(const RefTarget* t) { logw(&s_w[1], 5, t->id); }
void RefDestroy(RefTarget* t)
{
	logw(&s_w[1], 7, t->id);
	s_w[1].alive[t->id] = false;
}
static RefTarget s_made;
RefTarget* RefTC::CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid, float scale, int type, bool used, u32 fbmask, bool is_frame)
{
	logw(&s_w[1], 8, (long long)TEX0.U64, size.x * 100000ll + size.y, valid.x * 100000ll + valid.y, fbits(scale), type * 1000 + used * 100 + fbmask + is_frame * 10);
	return &s_made;
}

/* --- the worlds, alike --- */
static const u32 s_psms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ24, PSMZ16};
static const float s_scales[] = {1.0f, 2.0f, 1.0f, 1.5f};
static const u32 s_wpsms[] = {PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ24, PSMT8, PSMT8H, PSMT4HH};

static void make_world()
{
	unsigned seed[NT][16];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 16; j++)
			seed[k][j] = rnd(1u << 30);
	const u32 base = rnd(64) << 5, bw = 1 + rnd(10), psm = s_psms[rnd(2)];
	unsigned tq[24][8];
	const int nq = (int)rnd(12);
	for (int k = 0; k < nq; k++)
		for (int j = 0; j < 8; j++)
			tq[k][j] = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
		lists[0].clear();
		lists[1].clear();
		w->made = 0;
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			/* (most one layout, at page rows of one another) */
			const bool family = s[0] % 4 != 0;
			const u32 p = family ? psm : s_psms[s[0] % 7];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.id = k;
			t.m_type = p >= PSMZ32 ? 1 : 0;
			t.m_TEX0.PSM = p;
			t.m_TEX0.TBW = family ? bw : s[1] % 4 == 0 ? 0 : 1 + s[1] % 10;
			t.m_TEX0.TBP0 = (base + (family ? (s[2] % 8) * bw * 32 + (s[2] % 9 == 0 ? 32 : 0) : (s[2] % 40) * 32)) & 0x3fff;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_scale = s[3] % 5 ? s_scales[0] : s_scales[s[3] % 4];
			t.m_unscaled_size.x = 64 * (1 + (int)(s[4] % 10));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[5] % 16));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW ? t.m_TEX0.TBW : 1, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = s[6] % 3 ? GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y)
			                     : GSVector4i((int)(s[7] % 64), (int)(s[7] >> 8) % 64, (int)(s[8] % 600), (int)(s[8] >> 10) % 500);
			t.m_last_draw = (int)(s[9] % 20);
			t.m_valid_alpha_low = s[10] & 1;
			t.m_valid_alpha_high = s[10] & 2;
			t.m_valid_rgb = s[10] & 4;
			t.m_was_dst_matched = s[10] & 8;
			if (s[11] % 3 == 0)
			{
				GSDirtyRect d;
				memset(&d, 0, sizeof(d));
				d.r = GSVector4i(0, 0, 64, 32);
				d.psm = p;
				d.bw = 1;
				d.rgba._u32 = 0xf;
				gs_dirty_rect_list_push(&t.m_dirty, &d);
			}
			Tex* const tx = make_tex(w, (int)(t.m_unscaled_size.x * t.m_scale) + (s[12] % 7 == 0 ? 3 : 0), (int)(t.m_unscaled_size.y * t.m_scale),
				t.m_type ? GS_TEX_DEPTH_STENCIL : (s[12] % 11 == 0 ? GS_TEX_UNORM8 : GS_TEX_COLOR), t.m_type ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET);
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&tx->base);
			w->alive[k] = true;
			lists[t.m_type].InsertFront(&t);
		}
		/* the transfers: many near the targets */
		w->transfers.count = 0;
		for (int k = 0; k < nq; k++)
		{
			gs_upload_queue q;
			memset(&q, 0, sizeof(q));
			q.blit.DBP = (base + (tq[k][0] % 20) * 32 + (tq[k][0] % 5 == 0 ? tq[k][1] % 32 : 0)) & 0x3fff;
			q.blit.DBW = tq[k][2] % 4 ? bw : 1 + tq[k][2] % 10;
			q.blit.DPSM = tq[k][3] % 3 ? psm : s_wpsms[tq[k][3] % 8];
			const int x = (int)(tq[k][4] % 64), y = (int)(tq[k][4] >> 8) % 64;
			const int r[4] = {x, y, x + 8 + (int)(tq[k][5] % 640), y + 8 + (int)(tq[k][5] >> 12) % 512};
			memcpy(&q.rect, r, sizeof(r));
			q.draw = (int)(tq[k][6] % 4 == 0 ? k * 300 : k);
			q.zero_clear = tq[k][7] % 6 == 0;
			memcpy(gs_array_push(&w->transfers), &q, sizeof(q));
		}
		w->log.clear();
	}
	s_cheights.clear();
	s_ref.m_target_heights.clear();
	s_cmem = s_ref.m_target_memory_usage = 1ull << 40;
}

static void sig(std::vector<long long>& v, const RefTarget& t)
{
	const long long a[] = {t.id, id_of(t.m_texture), (long long)t.m_TEX0.U64, t.m_unscaled_size.x, t.m_unscaled_size.y, fbits(t.m_scale),
		t.m_last_draw, t.m_valid_alpha_low, t.m_valid_alpha_high, t.m_valid_rgb, t.m_was_dst_matched, (long long)t.m_dirty.count};
	v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
	for (size_t n = 0; n < t.m_dirty.count; n++)
	{
		const gs_dirty_rect& d = t.m_dirty.items[n];
		const long long b[] = {d.r.x, d.r.y, d.r.z, d.r.w, d.psm, d.bw, d.rgba._u32};
		v.insert(v.end(), b, b + 7);
	}
}
static void state(std::vector<long long>& v, int wi)
{
	World* const w = &s_w[wi];
	FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
	gs_fast_list* const heights = wi ? s_ref.m_target_heights.C() : s_cheights.C();
	v.clear();
	for (int k = 0; k < NT; k++)
		if (w->alive[k])
			sig(v, w->t[k]);
	for (int type = 0; type < 2; type++)
	{
		v.push_back(-1);
		for (RefTarget* t : lists[type])
			v.push_back(t->id);
	}
	for (u16 i = gs_fast_list_first(heights); i; i = gs_fast_list_next(heights, i))
	{
		long long b[(sizeof(gs_tc_target_height) + 7) / 8];
		memset(b, 0, sizeof(b));
		memcpy(b, gs_fast_list_data(heights, i), sizeof(gs_tc_target_height));
		v.insert(v.end(), b, b + sizeof(b) / 8);
	}
	v.push_back((long long)w->transfers.count);
	for (size_t n = 0; n < w->transfers.count; n++)
	{
		const gs_upload_queue& q = GS_ARRAY_ITEMS(&w->transfers, gs_upload_queue)[n];
		v.push_back((long long)q.blit.U64);
		v.push_back(q.draw);
	}
	v.push_back((long long)(wi ? s_ref.m_target_memory_usage : s_cmem));
}

static RefTarget* pick(int wi, int k) { return s_w[wi].alive[k] ? &s_w[wi].t[k] : nullptr; }

/* A typed invalidation cannot discard the unaffected pixels of an
 * expanded target. Download callbacks must finish before source/destruction. */
static void preserve_init(void*, void*) { logw(&s_w[0], 91); }
static void preserve_queue(void*, void*, gs_tc_target* t, const int r[4], u32 channels)
{
 CHECK(t->m_dirty.count == 0, "CPU uploads merged before read", 0);
 logw(&s_w[0], 92, t->m_base_block, channels, r[0] * 1000 + r[1], r[2] * 1000 + r[3]);
}
static void preserve_store(void*, void*) { logw(&s_w[0], 93); }
static void expanded_type_drop()
{
 gs_tc_drop_env env = {};
 env.lists[0] = s_clists[0].C();
 env.lists[1] = s_clists[1].C();
 env.destroy = c_destroy;
 env.read_init = preserve_init;
 env.read_queue = preserve_queue;
 env.read_store = preserve_store;
 for (u32 shift = 14; shift <= 15; shift++)
  for (u32 bank = 0; bank < 2; bank++)
   for (int type = 0; type < 2; type++)
    for (u32 dirty = 0; dirty < 2; dirty++)
    for (u32 channels = 0; channels < 16; channels++)
    {
     RefTarget& target = s_w[0].t[0];
     s_clists[0].clear(); s_clists[1].clear();
     memset(static_cast<gs_tc_target*>(&target), 0, sizeof(gs_tc_target));
     target.id = 0;
     target.m_base_block = bank << 14;
     target.m_block_shift = (u8)shift;
     target.m_TEX0.PSM = type ? PSMZ32 : PSMCT32;
     target.m_valid_rgb = (channels & 7) != 0;
     target.m_valid_alpha_low = (channels & 8) != 0;
     target.m_valid.x = target.m_valid.y = 8;
     target.m_valid.z = 16; target.m_valid.w = 12;
     target.m_dirty.count = dirty;
     s_w[0].alive[0] = true;
     s_clists[type].push_front(&target);
     s_w[0].log.clear();
     gs_tc_invalidate_type(&env, type, target.m_base_block, PSMCT32, 0, false, nullptr);
     const bool reads = shift == 15 && channels != 0;
     const size_t first = reads && dirty ? 6u : 0u;
     CHECK(s_w[0].log.size() == (reads ? 30u + first : 12u), "typed drop callback count", channels);
     CHECK(!s_w[0].alive[0] && s_clists[type].empty(), "typed drop releases target", channels);
     if (reads && s_w[0].log.size() == 30 + first)
     {
      CHECK(!dirty || s_w[0].log[0] == 94, "dirty upload applied first", channels);
      CHECK(s_w[0].log[first + 0] == 91 && s_w[0].log[first + 6] == 92 && s_w[0].log[first + 12] == 93 &&
       s_w[0].log[first + 18] == 5 && s_w[0].log[first + 24] == 7, "read finishes before destruction", channels);
      CHECK(s_w[0].log[first + 7] == target.m_base_block && s_w[0].log[first + 8] ==
       ((channels & 7 ? 7u : 0u) | (channels & 8 ? 8u : 0u)), "physical base and valid channels queued", channels);
      CHECK(s_w[0].log[first + 9] == 8008 && s_w[0].log[first + 10] == 16012, "valid rectangle preserved", channels);
     }
    }
 printf("  expanded typed drops: bank identity, valid channels and read-before-destroy order\n");
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 60000;
	int i, hits[12] = {0};
	std::vector<long long> a, b;

	gs_util_init();
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.copy_rect = op_copy;
		w->ops.stretch_rect = op_stretch;
		reinterpret_cast<gs_device*>(w->dev)->m_ops = &w->ops;
		gs_array_init(&w->transfers, sizeof(gs_upload_queue));
		gs_array_reserve(&w->transfers, 32);
	}
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
	static RefHW hw;
	hw.q = &s_w[1].transfers;
	g_ref_hw = &hw;
	memset(&s_env, 0, sizeof(s_env));
	s_env.lists[0] = s_clists[0].C();
	s_env.lists[1] = s_clists[1].C();
	s_env.destroy = c_destroy;
	s_env.memory = &s_cmem;

	for (i = 0; i < n; i++)
	{
		if (i % 10 == 0)
			make_world();
		s_w[0].log.clear();
		s_w[1].log.clear();
		s_fail_create = rnd(12) == 0;
		const int k = (int)rnd(NT);
		RefTarget* const c = pick(0, k);
		RefTarget* const r = pick(1, k);
		const unsigned op = rnd(6);
		if (op == 0)
		{
			/* (now and then none) */
			const bool none = rnd(20) == 0;
			gs_tc_seed_sub_target(s_clists[0].C(), none ? nullptr : c, c_update, nullptr);
			s_ref.SeedSubTargetFromEnclosing(none ? nullptr : r);
			hits[0]++;
		}
		else if (op == 1)
		{
			gs_tc_sync_sub_targets(s_clists[0].C(), c, c_update, nullptr);
			s_ref.SyncSubTargetsForDisplay(r);
			hits[1]++;
		}
		else if (op == 2)
		{
			GIFRegTEX0 TEX0;
			TEX0.U64 = 0;
			const RefTarget& t = s_w[0].t[k];
			TEX0.TBP0 = rnd(3) ? t.m_TEX0.TBP0 : (t.m_TEX0.TBP0 + 32 * rnd(4)) & 0x3fff;
			TEX0.TBW = rnd(3) ? t.m_TEX0.TBW : 1 + rnd(10);
			TEX0.PSM = rnd(3) ? t.m_TEX0.PSM : s_wpsms[rnd(8)];
			const GSVector2i size(64 * (1 + (int)rnd(10)), 32 * (1 + (int)rnd(16)));
			const bool fb = rnd(8) == 0;
			const bool cc = fb || gs_tc_display_uploaded(&s_w[0].transfers, TEX0, size.x, size.y);
			if (cc)
				logw(&s_w[0], 8, (long long)TEX0.U64, size.x * 100000ll + size.y, size.x * 100000ll + size.y, fbits(1.5f), 0 * 1000 + 100 + 0 + 10);
			RefTarget* const got = s_ref.LookupDisplayTarget(TEX0, size, 1.5f, fb);
			CHECK(cc == (got != nullptr), "a display target made", i);
			hits[cc ? 2 : 3]++;
		}
		else if (op == 3)
		{
			if (!c)
				continue;
			GIFRegTEX0 disp;
			disp.U64 = 0;
			disp.TBP0 = (c->m_TEX0.TBP0 + (rnd(3) ? 0 : 32 * rnd(40))) & 0x3fff;
			disp.TBW = rnd(3) ? c->m_TEX0.TBW : 1 + rnd(12);
			const int rw = 64 + (int)rnd(800), rh = 32 + (int)rnd(rnd(5) ? 600 : 1500);
			gs_tc_scale_target_for_display(c, disp.TBP0, disp.TBW, rw, rh, &s_cmem, s_cheights.C());
			s_ref.ScaleTargetForDisplay(r, disp, rw, rh);
			hits[4]++;
		}
		else if (op == 4)
		{
			const RefTarget& t = s_w[0].t[k];
			const u32 start = rnd(3) ? t.m_TEX0.TBP0 : (t.m_TEX0.TBP0 + 32 * rnd(4) - 64) & 0x3fff;
			const u32 end = start + rnd(rnd(3) ? 2048 : 16384);
			const u32 wpsm = s_wpsms[rnd(8)];
			gs_tc_invalidate_contained_targets(&s_env, start, end, wpsm);
			s_ref.InvalidateContainedTargets(start, end, wpsm);
			hits[5]++;
		}
		else
		{
			const RefTarget& t = s_w[0].t[k];
			const int type = (int)rnd(2);
			const u32 bp = rnd(4) ? t.m_TEX0.TBP0 : rnd(0x4000);
			const u32 wpsm = s_wpsms[rnd(8)];
			const u32 masks[] = {0, 0xFF000000u, 0x0F000000u, 0xF0000000u, 0x00FFFFFFu, 0xFFFFFFFFu, 0x80000000u};
			const u32 fbmsk = masks[rnd(7)];
			const bool dirty_only = rnd(3) == 0;
			const int kk = (int)rnd(NT);
			const RefTarget* const ck = rnd(4) ? nullptr : pick(0, kk);
			const RefTarget* const rk = ck ? pick(1, kk) : nullptr;
			gs_tc_invalidate_type(&s_env, type, bp, wpsm, fbmsk, dirty_only, ck);
			s_ref.InvalidateVideoMemType(type, bp, wpsm, fbmsk, dirty_only, rk);
			hits[6]++;
		}
		CHECK(s_w[0].log == s_w[1].log, "what each did to its device and cache", i);
		if (getenv("DUMP") && s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++, printf("\n"))
				for (size_t j = 0; j < s_w[wi].log.size(); j++)
					printf("%lld%s", s_w[wi].log[j], j % 6 == 5 ? " | " : ",");
		state(a, 0);
		state(b, 1);
		CHECK(a == b, "the targets, lists, heights, transfers and memory", i);
		for (const long long* p = s_w[0].log.data(); p < s_w[0].log.data() + s_w[0].log.size(); p += 6)
		{
			if (*p == 3)
				hits[7]++;
			else if (*p == 4)
				hits[8]++;
			else if (*p == 7)
				hits[9]++;
			else if (*p == 1)
				hits[10]++;
		}
	}
	CHECK(hits[2] > n / 200 && hits[3] > n / 200 && hits[7] > n / 100 && hits[8] > n / 100 && hits[9] > n / 100 && hits[10] > n / 100,
		"(the cases reach every path)", 0);
	printf("  %d cases: %d seeds, %d syncs, %d display frames uploaded, %d not, %d grown for display, %d contained, %d by type; "
		"%d copies, %d stretches, %d targets gone, %d textures made\n",
		n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6], hits[7], hits[8], hits[9], hits[10]);
	expanded_type_drop();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
