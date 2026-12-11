/* GSTCTargetLife.c held to the C++ it replaced (reference.cpp): targets
 * made (now and then with the pool or the device out of room), changed,
 * destroyed and parked, the cache snapshotted, its snapshots discarded
 * and restored, in two worlds with a device and a pool each, the C in
 * one and the C++ in the other. Everything each did to its device
 * (textures made with their sizes, formats and clears, copies, textures
 * given back) and to the cache (targets destroyed, readbacks), the
 * targets in its lists, snapshots and parked list field by field, the
 * snapshots' keys and the memory count are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCTargetLife.h"
#include "GS/GSUtil.h"
#include <libretro.h>

GSDevice* g_ref_device;
gs_object_pool_t g_ref_pool;
float g_ref_upscale;
RefTC* g_ref_tc;
static RefTC s_ref;

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

static int s_fails;
static unsigned long long s_rng = 31;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define POOL 24
#define NX 4096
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
	gs_texture_ops tops;
	Tex tex[NX];
	int made;
	bool fail_create;
	std::vector<long long> log;
};
static World s_w[2];

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static int id_of(const void* t) { return t ? reinterpret_cast<const Tex*>(t)->id : -1; }
static void logw(World* w, long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0, long long f = 0)
{
	const long long v[6] = {a, b, c, d, e, f};
	w->log.insert(w->log.end(), v, v + 6);
}
static gs_texture* create(gs_device* dev, int w, int h, unsigned format, bool clear, bool depth)
{
	World* const wd = world_of(dev);
	Tex* t;
	logw(wd, 1, w, h, format, depth, clear);
	if (wd->fail_create)
		return nullptr;
	t = &wd->tex[wd->made % NX];
	memset(t, 0, sizeof(*t));
	t->w = wd;
	t->id = wd->made++;
	t->base.m_ops = &wd->tops;
	t->base.m_size.x = w;
	t->base.m_size.y = h;
	t->base.m_format = static_cast<decltype(t->base.m_format)>(format);
	t->base.m_type = static_cast<decltype(t->base.m_type)>(depth ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET);
	return &t->base;
}
extern "C" {
gs_device* g_gs_device_c;
gs_texture* gs_device_create_render_target(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return create(dev, w, h, format, clear, false);
}
gs_texture* gs_device_create_depth_stencil(gs_device* dev, int w, int h, unsigned format, bool clear)
{
	return create(dev, w, h, format, clear, true);
}
void gs_device_recycle(gs_device* dev, gs_texture* t) { logw(world_of(dev), 2, id_of(t)); }
/* GSTCSurface.c's and the cache's, which these do not reach */
void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t) { (void)t; }
}
static void op_copy(gs_device* d, gs_texture* s, gs_texture* t, const gs_recti* r, u32 x, u32 y)
{
	logw(world_of(d), 3, id_of(s), id_of(t), r->x * 100000ll + r->y, r->z * 100000ll + r->w, x * 100000ll + y);
}

/* --- the cache around them, in each world --- */
static FastList<RefTarget*> s_clists[2];
static int s_read_draw[2][4][GS_MAX_PAGES];
static u64 s_cmem;
static gs_tc_park s_cpark;
static gs_tc_drop s_cdrop;
static gs_tc_snapshots s_csnap;
static gs_tc_drop_env s_cenv;
static gs_tc_life_env s_life;

static void r_read_init(void*, void*) { logw(&s_w[1], 5); }
static void r_read_queue(void*, void*, gs_tc_target* t, const int r[4], u32 ch) { logw(&s_w[1], 6, id_of(t->m_texture), r[0] * 100000ll + r[1], r[2] * 100000ll + r[3], ch); }
static void r_read_store(void*, void*) { logw(&s_w[1], 7); }
static void r_destroy(void*, gs_tc_target* t)
{
	/* (seen as its texture given back: the C++ deleted some itself) */
	delete static_cast<RefTarget*>(t);
}
static void c_read_init(void*, void*) { logw(&s_w[0], 5); }
static void c_read_queue(void*, void*, gs_tc_target* t, const int r[4], u32 ch) { logw(&s_w[0], 6, id_of(t->m_texture), r[0] * 100000ll + r[1], r[2] * 100000ll + r[3], ch); }
static void c_read_store(void*, void*) { logw(&s_w[0], 7); }
static void c_destroy(void*, gs_tc_target* t)
{
	gs_tc_target_release(t, &s_cmem);
	gs_tc_target_pool_give(t);
}

/* What the cache's emptying does to targets (the rest of it is not
 * theirs), in each world */
void RefTC::RemoveAll(bool, bool, bool)
{
	for (int type = 0; type < 2; type++)
	{
		for (RefTarget* t : m_dst[type])
			r_destroy(nullptr, t);
		m_dst[type].clear();
	}
	gs_tc_park_delete(&m_park, &m_env);
	m_target_memory_usage = 0;
	if (!m_snap_keep)
		for (u32 slot = 0; slot < TARGET_SNAPSHOTS; slot++)
			DiscardSnapshot(slot);
}
static void c_remove_all(void*)
{
	for (int type = 0; type < 2; type++)
	{
		for (RefTarget* t : s_clists[type])
			c_destroy(nullptr, t);
		s_clists[type].clear();
	}
	gs_tc_park_delete(&s_cpark, &s_cenv);
	s_cmem = 0;
	if (!s_csnap.keep)
		for (u32 slot = 0; slot < GS_TC_SNAPSHOTS; slot++)
			gs_tc_snapshot_discard(&s_life, slot);
}

static void env_init(gs_tc_drop_env* e, int w, FastList<RefTarget*>* lists, u64* mem)
{
	memset(e, 0, sizeof(*e));
	e->lists[0] = lists[0].C();
	e->lists[1] = lists[1].C();
	e->page_read_draw = s_read_draw[w];
	e->read_init = w ? r_read_init : c_read_init;
	e->read_queue = w ? r_read_queue : c_read_queue;
	e->read_store = w ? r_read_store : c_read_store;
	e->destroy = w ? r_destroy : c_destroy;
	e->memory = mem;
}

/* --- what is compared --- */
static void sig(std::vector<long long>& v, const gs_tc_target* t)
{
	float f = t->m_scale;
	u32 fb;
	memcpy(&fb, &f, 4);
	const long long a[] = {id_of(t->m_texture), (long long)t->m_TEX0.U64, (long long)t->m_TEXA.U64, t->m_unscaled_size.x, t->m_unscaled_size.y, fb,
		t->m_age, t->m_end_block, t->m_32_bits_fmt, t->m_was_dst_matched, t->m_shared_texture, t->m_type, t->m_alpha_max, t->m_alpha_min,
		t->m_alpha_range, t->m_valid_alpha_low, t->m_valid_alpha_high, t->m_valid_rgb, t->m_rt_alpha_scale, t->m_downscaled, t->m_last_draw,
		t->m_is_frame, t->m_used, t->m_drawn_at_width, t->m_half_pixel_shift, t->m_valid.x, t->m_valid.y, t->m_valid.z, t->m_valid.w,
		t->m_drawn_since_read.x, t->m_drawn_since_read.y, t->m_drawn_since_read.z, t->m_drawn_since_read.w, t->readbacks_since_draw,
		(long long)t->m_dirty.count};
	v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
	for (size_t n = 0; n < t->m_dirty.count; n++)
	{
		const gs_dirty_rect& d = t->m_dirty.items[n];
		const long long b[] = {d.r.x, d.r.y, d.r.z, d.r.w, d.psm, d.bw, d.rgba._u32};
		v.insert(v.end(), b, b + 7);
	}
}
static void sig_list(std::vector<long long>& v, const gs_fast_list* l)
{
	v.push_back(-7);
	for (u16 i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i))
		sig(v, *(const gs_tc_target* const*)gs_fast_list_data(l, i));
}
static void state(std::vector<long long>& v, int w)
{
	v.clear();
	if (w == 0)
	{
		for (int type = 0; type < 2; type++)
			sig_list(v, s_clists[type].C());
		for (u32 s = 0; s < GS_TC_SNAPSHOTS; s++)
		{
			v.push_back(s_csnap.used[s]);
			v.push_back(s_csnap.used[s] ? (long long)s_csnap.key[s] : 0);
			for (int type = 0; type < 2; type++)
				sig_list(v, &s_csnap.lists[s][type]);
		}
		v.push_back(s_csnap.next);
		v.push_back(s_csnap.keep);
		v.push_back((long long)s_cmem);
		v.push_back(s_cpark.count);
		for (u32 i = 0; i < s_cpark.count; i++)
			sig(v, s_cpark.target[i]);
	}
	else
	{
		for (int type = 0; type < 2; type++)
			sig_list(v, s_ref.m_dst[type].C());
		for (u32 s = 0; s < RefTC::TARGET_SNAPSHOTS; s++)
		{
			v.push_back(s_ref.m_snap_used[s]);
			v.push_back(s_ref.m_snap_used[s] ? (long long)s_ref.m_snap_key[s] : 0);
			for (int type = 0; type < 2; type++)
				sig_list(v, s_ref.m_snap[s][type].C());
		}
		v.push_back(s_ref.m_snap_next);
		v.push_back(s_ref.m_snap_keep);
		v.push_back((long long)s_ref.m_target_memory_usage);
		v.push_back(s_ref.m_park.count);
		for (u32 i = 0; i < s_ref.m_park.count; i++)
			sig(v, s_ref.m_park.target[i]);
	}
}

/* The n-th of a list, or NULL */
static gs_tc_target* nth(const gs_fast_list* l, unsigned n)
{
	for (u16 i = gs_fast_list_first(l); i; i = gs_fast_list_next(l, i), n--)
		if (!n)
			return *(gs_tc_target* const*)gs_fast_list_data(l, i);
	return nullptr;
}
static void unlist(FastList<RefTarget*>& l, gs_tc_target* t)
{
	for (auto it = l.begin(); it != l.end(); ++it)
		if (*it == t)
		{
			l.erase(it);
			return;
		}
}

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16, PSMZ16S};
/* (some whose products a float rounds onto a whole number a double is past) */
static const float s_scales[] = {1.0f, 2.0f, 1.5f, 1.3f, 3.0f, 0.75f, 1.1f, 2.2f};

static void check_physical_creation(void)
{
 GIFRegTEX0 tex0;
 gs_tc_target* t;
 int made=s_w[0].made;
 tex0.U64=0;tex0.TBW=1;tex0.PSM=PSMZ24;
 CHECK(gs_tc_target_create_at(NULL,tex0,64,32,1.0f,GS_TC_DEPTH_STENCIL,true,16384u,VM_SIZE)==NULL,"creation rejects upper address in four MiB",0);
 CHECK(gs_tc_target_create_at(NULL,tex0,64,32,1.0f,GS_TC_DEPTH_STENCIL,true,16385u,2u*VM_SIZE)==NULL,"creation rejects mismatched raw address",0);
 CHECK(gs_tc_target_create_at(NULL,tex0,64,32,1.0f,GS_TC_DEPTH_STENCIL,true,32768u,2u*VM_SIZE)==NULL,"creation rejects past backing",0);
 CHECK(s_w[0].made==made,"invalid physical creation makes no device object",0);
 s_w[0].fail_create=false;
 t=gs_tc_target_create_at(&s_life,tex0,64,32,1.0f,GS_TC_DEPTH_STENCIL,true,16384u,2u*VM_SIZE);
 CHECK(t!=NULL,"physical target created",0);
 if(t)
 {
  CHECK(t->m_base_block==16384u && t->m_end_block==16384u && t->m_block_shift==15,"physical target metadata initialized",0);
  CHECK(t->m_TEX0.U64==tex0.U64,"physical creation preserves raw TEX0",0);
  unlist(s_clists[GS_TC_DEPTH_STENCIL],t);c_destroy(NULL,t);
 }
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 40000;
	int i, hits[12] = {0};
	std::vector<long long> a, b;

	gs_util_init();
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.copy_rect = op_copy;
		reinterpret_cast<gs_device*>(w->dev)->m_ops = &w->ops;
		for (int c = 0; c < 4; c++)
			for (u32 p = 0; p < GS_MAX_PAGES; p++)
				s_read_draw[wi][c][p] = -1;
	}
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
	g_ref_tc = &s_ref;
	gs_tc_target_pool_init(sizeof(gs_tc_target), POOL);
	gs_object_pool_init(&g_ref_pool, sizeof(RefTarget), POOL);
	gs_tc_snapshots_init(&s_csnap, nullptr);
	env_init(&s_cenv, 0, s_clists, &s_cmem);
	env_init(&s_ref.m_env, 1, s_ref.m_dst, &s_ref.m_target_memory_usage);
	memset(&s_cpark, 0, sizeof(s_cpark));
	memset(&s_ref.m_park, 0, sizeof(s_ref.m_park));
	memset(&s_cdrop, 0, sizeof(s_cdrop));
	memset(&s_ref.m_drop, 0, sizeof(s_ref.m_drop));
	s_life.drop_env = &s_cenv;
	s_life.drop = &s_cdrop;
	s_life.park = &s_cpark;
	s_life.snap = &s_csnap;
	s_life.remove_all = c_remove_all;

	for (i = 0; i < n; i++)
	{
		if (i % 100 == 0)
		{
			/* all gone: the pools whole again */
			c_remove_all(nullptr);
			s_ref.RemoveAll(true, true, true);
			s_w[0].made = s_w[1].made = 0;
		}
		s_w[0].log.clear();
		s_w[1].log.clear();
		s_life.upscale = g_ref_upscale = rnd(3) ? 1.0f : 2.0f;
		s_cenv.download = s_ref.m_env.download = rnd(3) != 0;
		const unsigned op = rnd(20);
		if (op < 7)
		{
			/* a target made */
			GIFRegTEX0 TEX0;
			TEX0.U64 = ((u64)rnd(1u << 30) << 34) | rnd(1u << 30);
			/* (now and then any format: what counts as 32 bits) */
			TEX0.PSM = rnd(8) ? s_psms[rnd(8)] : rnd(64);
			const int type = TEX0.PSM >= PSMZ32 ? GS_TC_DEPTH_STENCIL : GS_TC_RENDER_TARGET;
			const int w = 1 + (int)rnd(1024), h = 1 + (int)rnd(1024);
			const float scale = s_scales[rnd(8)];
			const bool clear = rnd(2) != 0;
			const u32 parked = s_cpark.count;
			const bool used0 = s_csnap.used[0] || s_csnap.used[1];
			s_w[0].fail_create = s_w[1].fail_create = rnd(12) == 0;
			gs_tc_target* const c = gs_tc_target_create(&s_life, TEX0, w, h, scale, type, clear);
			RefTarget* const r = RefTarget::Create(TEX0, w, h, scale, type, clear);
			s_w[0].fail_create = s_w[1].fail_create = false;
			CHECK(!c == !r, "a target made", i);
			hits[c ? 0 : 1]++;
			if (parked && s_cpark.count < parked)
				hits[2]++;
			if (used0 && !s_csnap.used[0] && !s_csnap.used[1])
				hits[3]++;
		}
		else if (op < 9)
		{
			/* a listed one changed, the same in both */
			const int type = (int)rnd(2);
			const unsigned k = rnd(8);
			gs_tc_target* const t[2] = {nth(s_clists[type].C(), k), nth(s_ref.m_dst[type].C(), k)};
			unsigned s[12];
			for (int j = 0; j < 12; j++)
				s[j] = rnd(1u << 30);
			for (int wi = 0; wi < 2 && t[0] && t[1]; wi++)
			{
				gs_tc_target* const x = t[wi];
				x->m_TEXA.U64 = s[0];
				x->m_age = (int)(s[1] % 5);
				x->m_valid = GSVector4i((int)(s[2] % 64), (int)(s[3] % 64), (int)(s[4] % 1024), (int)(s[5] % 1024));
				x->m_drawn_since_read = x->m_valid;
				x->m_valid_alpha_low = s[6] & 1;
				x->m_valid_alpha_high = s[6] & 2;
				x->m_valid_rgb = s[6] & 4;
				x->m_is_frame = s[6] & 8;
				x->m_last_draw = (int)(s[7] % 100);
				x->m_alpha_max = (int)(s[8] % 256);
				x->readbacks_since_draw = (int)(s[9] % 3);
				/* (its texture now and then one of a byte a pixel: what
				 * the memory counts) */
				if (s[9] % 7 == 0)
					reinterpret_cast<gs_texture*>(x->m_texture)->m_format = static_cast<decltype(gs_texture::m_format)>(GS_TEX_UNORM8);
				if (x->m_dirty.count < 4)
				{
					GSDirtyRect dr;
					memset(&dr, 0, sizeof(dr));
					dr.r = GSVector4i((int)(s[10] % 300), (int)(s[11] % 300), (int)(s[10] % 300) + 8, (int)(s[11] % 300) + 8);
					dr.psm = x->m_TEX0.PSM;
					dr.bw = 1 + s[10] % 10;
					dr.rgba._u32 = 1u + s[11] % 15;
					gs_dirty_rect_list_push(&x->m_dirty, &dr);
				}
				else
					x->m_dirty.clear();
			}
			hits[4]++;
		}
		else if (op < 11)
		{
			/* a listed one destroyed or parked */
			const int type = (int)rnd(2);
			const unsigned k = rnd(6);
			gs_tc_target* const c = nth(s_clists[type].C(), k);
			gs_tc_target* const r = nth(s_ref.m_dst[type].C(), k);
			if (c && r)
			{
				unlist(s_clists[type], c);
				unlist(s_ref.m_dst[type], r);
				if (rnd(4))
				{
					gs_tc_park_target(&s_cpark, &s_cdrop, c, &s_cenv);
					gs_tc_park_target(&s_ref.m_park, &s_ref.m_drop, r, &s_ref.m_env);
				}
				else
				{
					c_destroy(nullptr, c);
					r_destroy(nullptr, r);
				}
				hits[5]++;
			}
		}
		else if (op < 15)
		{
			/* the cache snapshotted */
			const u64 key = rnd(3);
			s_w[0].fail_create = s_w[1].fail_create = rnd(16) == 0;
			gs_tc_snapshot_take(&s_life, key);
			s_ref.SnapshotTargets(key);
			s_w[0].fail_create = s_w[1].fail_create = false;
			hits[s_csnap.used[(s_csnap.next + 1) % GS_TC_SNAPSHOTS] ? 6 : 7]++;
		}
		else if (op < 18)
		{
			/* a snapshot restored */
			const u64 key = rnd(4);
			const bool c = gs_tc_snapshot_restore(&s_life, key);
			const bool r = s_ref.RestoreTargets(key);
			CHECK(c == r, "a snapshot restored", i);
			hits[c ? 8 : 9]++;
		}
		else if (op < 19)
		{
			const u32 slot = rnd(2);
			gs_tc_snapshot_discard(&s_life, slot);
			s_ref.DiscardSnapshot(slot);
			hits[10]++;
		}
		else
		{
			/* the parked over a range written back */
			const u32 bp = rnd(0x4000), end = rnd(4) ? bp + rnd(2000) : 0xFFFFFFFFu;
			gs_tc_park_flush(&s_cpark, &s_cdrop, bp, end, &s_cenv);
			s_ref.FlushParked(bp, end);
			hits[11]++;
		}
		CHECK(s_w[0].log == s_w[1].log, "what each did to its device and cache", i);
		state(a, 0);
		state(b, 1);
		CHECK(a == b, "the targets listed, snapshotted and parked, and the memory", i);
	}
	c_remove_all(nullptr);
	s_ref.RemoveAll(true, true, true);
	CHECK(s_w[0].log == s_w[1].log, "the last emptying", n);
	/* (every slot back: a whole pool's worth can be had again) */
	{
		void* c[POOL];
		void* r[POOL];
		int got = 0;
		for (int k = 0; k < POOL; k++)
		{
			c[k] = gs_tc_target_pool_take();
			r[k] = gs_object_pool_take(&g_ref_pool, sizeof(RefTarget));
			got += (c[k] != nullptr) + (r[k] != nullptr);
		}
		CHECK(got == 2 * POOL && !gs_tc_target_pool_take(), "the pool whole again", n);
		for (int k = 0; k < POOL; k++)
		{
			gs_tc_target_pool_give(c[k]);
			gs_object_pool_give(&g_ref_pool, r[k]);
		}
	}
	check_physical_creation();
	gs_tc_snapshots_free(&s_csnap);
	CHECK(hits[0] > n / 10 && hits[1] > n / 200 && hits[2] > 10 && hits[3] > 10 && hits[5] > n / 40 && hits[6] > n / 40 && hits[7] > n / 400
		&& hits[8] > n / 100 && hits[9] > n / 100 && hits[10] > n / 100 && hits[11] > n / 100,
		"(the cases reach every path)", 0);
	printf("  %d cases: %d made, %d not, %d slots from the parked, %d from the snapshots, %d changed, %d destroyed or parked, "
		"%d snapshots, %d failed, %d restored, %d not, %d discarded, %d flushes\n",
		n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6], hits[7], hits[8], hits[9], hits[10], hits[11]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
