/* GSTCCreate.c held to the C++ it replaced (reference.cpp): targets made
 * at random over random targets and random EE uploads - preloaded from
 * them or from all of local memory, taking the pages of the targets they
 * overlap (copied, stretched, halved, parked), with a source following a
 * target in, the pool or device now and then out of room - and the
 * display's target found or made, in two worlds with a device each, the
 * C in one and the C++ in the other. Every answer, everything each did
 * to its device and cache (textures made and given back, copies and
 * stretches, targets brought up to date, restored pages taken, targets
 * parked and destroyed), the targets listed and parked field by field,
 * the source, the uploads left and the memory count are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCCreate.h"
#include <libretro.h>

GSDevice* g_ref_device;
bool g_ref_no_depth;
bool g_ref_preload;
RefHW* g_ref_hw;
RefTC* g_ref_tc;

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

static int s_fails;
static unsigned long long s_rng = 77;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 10
#define NX 1024
#define POOL 256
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
	RefSource src;
	gs_array_t transfers;
	u64 mem;
	FastList<gs_tc_target_height> heights;
	int next_id;
};
static World s_w[2];
static RefTC s_ref;
static FastList<RefTarget*> s_clists[2];
static gs_flat_map_t s_coffsets;
static gs_tc_readback s_crb;
static gs_tc_park s_cpark;
static gs_tc_drop s_cdrop;
static gs_tc_drop_env s_cenv;
static gs_tc_life_env s_clife;
static gs_tc_snapshots s_csnap, s_rsnap;
static gs_tc_create_env s_create;
static bool s_fail_create, s_restored;
static int s_found;

static World* world_of(gs_device* d) { return reinterpret_cast<unsigned char*>(d) == s_w[0].dev ? &s_w[0] : &s_w[1]; }
static World* cur() { return world_of(g_gs_device_c); }
static int id_of(const void* t) { return t ? reinterpret_cast<const Tex*>(t)->id : -1; }
/* (a target's id; one the pool just made has none yet) */
static int tid(const gs_tc_target* t)
{
	for (int wi = 0; wi < 2; wi++)
		if (t >= &s_w[wi].t[0] && t < s_w[wi].t + NT)
			return static_cast<const RefTarget*>(t)->id;
	return t ? static_cast<const RefTarget*>(t)->id : -1;
}
static bool pooled(const gs_tc_target* t)
{
	for (int wi = 0; wi < 2; wi++)
		if (t >= &s_w[wi].t[0] && t < s_w[wi].t + NT)
			return false;
	return true;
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
/* (the GS state's draw and transfer counters) */
int gs_state_n;
int gs_state_transfer_n;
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
/* the cache's and the readback's, which these reach only so far */
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t) { logw(cur(), 5, tid(t)); }
void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }
static u32 s_restore_bp;
static unsigned s_restore_queries;
bool gs_tc_take_restored_pages(gs_tc_readback* rb, u32 bp, u32 bw, u32 psm, const int r[4])
{
	(void)rb;
	s_restore_bp=bp;s_restore_queries++;
	logw(cur(), 10, bp, bw, psm, r[0] * 100000ll + r[1], r[2] * 100000ll + r[3]);
	return s_restored;
}
}
static void op_copy(gs_device* d, gs_texture* s, gs_texture* t, const gs_recti* r, u32 x, u32 y)
{
	logw(world_of(d), 3, id_of(s) * 10000 + id_of(t), r->x * 100000ll + r->y, r->z * 100000ll + r->w, x * 100000ll + y);
}
static void op_stretch(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, int shader, bool linear)
{
	logw(world_of(d), 4, id_of(s) * 10000 + id_of(t), fbits(sr->x) << 32 | fbits(sr->y), fbits(sr->z) << 32 | fbits(sr->w),
		fbits(dr->x) << 32 | fbits(dr->y), (fbits(dr->z) << 32 | fbits(dr->w)) ^ (shader * 7 + linear));
}
static void op_stretch_mask(gs_device* d, gs_texture* s, const gs_rectf* sr, gs_texture* t, const gs_rectf* dr, bool r, bool g, bool b, bool a, int shader)
{
	logw(world_of(d), 6, id_of(s) * 10000 + id_of(t), fbits(sr->x) << 32 | fbits(sr->y), fbits(sr->z) << 32 | fbits(sr->w),
		fbits(dr->x) << 32 | fbits(dr->y), (fbits(dr->z) << 32 | fbits(dr->w)) ^ (shader * 64 + (r | g << 1 | b << 2 | a << 3)));
}

/* --- the cache around them, in each world --- */
static void c_update(void*, gs_tc_target* t) { logw(&s_w[0], 7, tid(t)); }
void RefTarget::Update() { logw(&s_w[1], 7, tid(this)); }
static void destroy(void*, gs_tc_target* t)
{
	World* const w = cur();
	logw(w, 8, tid(t));
	gs_tc_target_release(t, &w->mem);
	if (pooled(t))
		gs_tc_target_pool_give(t);
}
static void r_read_init(void*, void*) { logw(cur(), 11); }
static void r_read_queue(void*, void*, gs_tc_target* t, const int r[4], u32 ch) { logw(cur(), 12, tid(t), r[0] * 100000ll + r[1], r[2] * 100000ll + r[3], ch); }
static void r_read_store(void*, void*) { logw(cur(), 13); }
static gs_tc_target* c_lookup_display(void*, GIFRegTEX0 TEX0, const int size[2], float scale)
{
	logw(&s_w[0], 14, (long long)TEX0.U64, size[0] * 100000ll + size[1], fbits(scale));
	return s_found >= 0 ? &s_w[0].t[s_found] : nullptr;
}
RefTarget* RefTC::LookupTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used, u32 fbmask, bool is_frame)
{
	logw(&s_w[1], 14, (long long)TEX0.U64, size.x * 100000ll + size.y, fbits(scale));
	CHECK(type == RenderTarget && used && fbmask == 0 && is_frame, "the display's lookup", 0);
	return s_found >= 0 ? &s_w[1].t[s_found] : nullptr;
}
struct RefWorldScope
{
	RefWorldScope()
	{
		g_gs_device_c = reinterpret_cast<gs_device*>(s_w[1].dev);
		gs_tc_relayout_bind(&s_w[1].mem, s_w[1].heights.C());
	}
	~RefWorldScope()
	{
		g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
		gs_tc_relayout_bind(&s_w[0].mem, s_w[0].heights.C());
	}
};

static void env_init(gs_tc_drop_env* e, int wi, FastList<RefTarget*>* lists)
{
	memset(e, 0, sizeof(*e));
	e->lists[0] = lists[0].C();
	e->lists[1] = lists[1].C();
	static int s_read_draw[2][4][GS_MAX_PAGES];
	for (int c = 0; c < 4; c++)
		for (u32 p = 0; p < GS_MAX_PAGES; p++)
			s_read_draw[wi][c][p] = -1;
	e->page_read_draw = s_read_draw[wi];
	e->read_init = r_read_init;
	e->read_queue = r_read_queue;
	e->read_store = r_read_store;
	e->destroy = destroy;
	e->memory = &s_w[wi].mem;
}
static void life_init(gs_tc_life_env* l, const gs_tc_drop_env* e, gs_tc_drop* d, gs_tc_park* p, gs_tc_snapshots* s)
{
	memset(l, 0, sizeof(*l));
	l->drop_env = e;
	l->drop = d;
	l->park = p;
	l->snap = s;
	l->upscale = 1.0f;
}

/* Everything listed and parked gone, in a world */
static void empty_world(int wi)
{
	FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
	gs_tc_park* const park = wi ? &s_ref.m_park : &s_cpark;
	const gs_tc_drop_env* const env = wi ? &s_ref.m_env : &s_cenv;
	for (int type = 0; type < 2; type++)
	{
		for (RefTarget* t : lists[type])
			destroy(nullptr, t);
		lists[type].clear();
	}
	gs_tc_park_delete(park, env);
}

static const u32 s_psms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ24, PSMZ16};
static const u32 s_wpsms[] = {PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMT8, PSMT4HH, PSMT4HL, PSMCT32};
static const float s_scales[] = {1.0f, 2.0f, 1.0f, 1.5f};

static void make_world()
{
	unsigned seed[NT][16];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 16; j++)
			seed[k][j] = rnd(1u << 30);
	const u32 base = rnd(64) << 5, bw = 1 + rnd(10), psm = s_psms[rnd(2)];
	const float scale = s_scales[rnd(4)];
	unsigned tq[24][8];
	const int nq = (int)rnd(14);
	for (int k = 0; k < nq; k++)
		for (int j = 0; j < 8; j++)
			tq[k][j] = rnd(1u << 30);
	unsigned sq[6];
	for (int j = 0; j < 6; j++)
		sq[j] = rnd(1u << 30);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
		if (wi)
		{
			RefWorldScope sc;
			empty_world(1);
		}
		else
			empty_world(0);
		w->made = 0;
		w->mem = 1ull << 40;
		w->next_id = 1000;
		w->heights.clear();
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const bool family = s[0] % 4 != 0;
			const u32 p = family ? psm : s_psms[s[0] % 7];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.id = k;
			t.m_type = p >= PSMZ32 ? 1 : 0;
			t.m_TEX0.PSM = p;
			t.m_TEX0.TBW = family ? (s[1] % 5 ? bw : 1 + s[1] % 10) : 1 + s[1] % 10;
			t.m_TEX0.TBP0 = (base + (family ? (s[2] % 12) * 32 * (s[2] % 3 ? bw : 1) + (s[2] % 7 == 0 ? 32 : 0) : (s[2] % 40) * 32)) & 0x3fff;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_scale = s[3] % 5 ? scale : s_scales[s[3] % 4];
			t.m_unscaled_size.x = 64 * (1 + (int)(s[4] % 10));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[5] % 16));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = s[6] % 3 ? GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y)
			                     : GSVector4i((int)(s[7] % 64), (int)(s[7] >> 8) % 64, (int)(s[8] % 600), (int)(s[8] >> 10) % 500);
			t.m_drawn_since_read = t.m_valid;
			t.m_last_draw = (int)(s[9] % 20);
			t.m_valid_alpha_low = s[10] & 1;
			t.m_valid_alpha_high = s[10] & 2;
			t.m_valid_rgb = s[10] & 4;
			t.m_was_dst_matched = s[10] & 8;
			t.m_alpha_max = (int)(s[13] % 256);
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
				t.m_type ? GS_TEX_DEPTH_STENCIL : GS_TEX_COLOR, t.m_type ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET);
			tx->base.m_state = static_cast<decltype(tx->base.m_state)>(s[12] % 3);
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&tx->base);
			lists[t.m_type].InsertFront(&t);
		}
		w->transfers.count = 0;
		for (int k = 0; k < nq; k++)
		{
			gs_upload_queue q;
			memset(&q, 0, sizeof(q));
			q.blit.DBP = (base + (tq[k][0] % 20) * 32 + (tq[k][0] % 5 == 0 ? tq[k][1] % 32 : 0)) & 0x3fff;
			q.blit.DBW = tq[k][2] % 4 ? bw : 1 + tq[k][2] % 10;
			q.blit.DPSM = tq[k][3] % 3 ? psm : s_wpsms[tq[k][3] % 8];
			int x = tq[k][4] % 3 ? 0 : (int)(tq[k][4] % 64), y = tq[k][4] % 3 ? 0 : (int)(tq[k][4] >> 8) % 64;
			int r[4] = {x, y, x + 8 + (int)(tq[k][5] % 640), y + 8 + (int)(tq[k][5] >> 12) % 512};
			if (tq[k][0] % 3 == 0)
			{
				/* (over a target as it is laid out: all of it, or whole
				 * pages of it, in its format or one sharing its bits) */
				const RefTarget& t = w->t[tq[k][1] % NT];
				const u32 shared[] = {t.m_TEX0.PSM, PSMT4HH, PSMT4HL, PSMT8H, PSMCT24, PSMZ32};
				q.blit.DBP = t.m_TEX0.TBP0;
				q.blit.DBW = t.m_TEX0.TBW;
				q.blit.DPSM = tq[k][2] % 2 ? t.m_TEX0.PSM : shared[tq[k][2] % 6];
				const gs_int2 pg = gs_psm[q.blit.DPSM].pgs;
				x = tq[k][4] % 2 ? 0 : pg.x * (int)(tq[k][4] % 3);
				y = tq[k][4] % 2 ? 0 : pg.y * (int)((tq[k][4] >> 4) % 3);
				r[0] = x;
				r[1] = y;
				r[2] = tq[k][5] % 2 ? t.m_unscaled_size.x : x + pg.x * (1 + (int)(tq[k][5] % 4));
				r[3] = tq[k][5] % 3 ? t.m_unscaled_size.y : y + pg.y * (1 + (int)((tq[k][5] >> 4) % 4));
			}
			memcpy(&q.rect, r, sizeof(r));
			q.draw = (int)(tq[k][6] % 4 == 0 ? k * 300 : k);
			q.zero_clear = tq[k][7] % 3 == 0;
			memcpy(gs_array_push(&w->transfers), &q, sizeof(q));
		}
		/* the source a draw reads */
		RefSource& src = w->src;
		memset(static_cast<gs_tc_source*>(&src), 0, sizeof(gs_tc_source));
		src.m_TEX0.TBP0 = w->t[sq[0] % NT].m_TEX0.TBP0;
		src.m_base_block = src.m_TEX0.TBP0;
		src.m_block_shift = 14;
		src.m_target = sq[1] % 3 != 0;
		src.m_from_target = reinterpret_cast<decltype(src.m_from_target)>(&w->t[sq[2] % NT]);
		src.m_texture = w->t[sq[2] % NT].m_texture;
		gs_tc_region_set_x(reinterpret_cast<gs_tc_region*>(&src.m_region), (int)(sq[3] % 64), 64 + (int)(sq[3] % 300));
		gs_tc_region_set_y(reinterpret_cast<gs_tc_region*>(&src.m_region), (int)(sq[4] % 64), 64 + (int)(sq[4] % 300));
		w->log.clear();
	}
	gs_flat_map_clear(&s_coffsets);
	gs_flat_map_clear(&s_ref.m_surface_offset_cache);
}

static void sig(std::vector<long long>& v, const gs_tc_target* t)
{
	const gs_texture* const x = reinterpret_cast<const gs_texture*>(t->m_texture);
	const long long a[] = {tid(t), id_of(t->m_texture), x ? x->m_size.x * 100000ll + x->m_size.y : -1, (long long)t->m_TEX0.U64,
		t->m_unscaled_size.x, t->m_unscaled_size.y, fbits(t->m_scale), t->m_last_draw, t->m_valid_alpha_low, t->m_valid_alpha_high,
		t->m_valid_rgb, t->m_was_dst_matched, t->m_is_frame, t->m_used, t->readbacks_since_draw, t->m_type, t->m_alpha_max, t->m_alpha_min,
		t->m_rt_alpha_scale, t->m_end_block, t->m_valid.x, t->m_valid.y, t->m_valid.z, t->m_valid.w, (long long)t->m_dirty.count};
	v.insert(v.end(), a, a + sizeof(a) / sizeof(a[0]));
	for (size_t n = 0; n < t->m_dirty.count; n++)
	{
		const gs_dirty_rect& d = t->m_dirty.items[n];
		const long long b[] = {d.r.x, d.r.y, d.r.z, d.r.w, d.psm, d.bw, d.rgba._u32};
		v.insert(v.end(), b, b + 7);
	}
}
static void state(std::vector<long long>& v, int wi)
{
	World* const w = &s_w[wi];
	FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
	const gs_tc_park* const park = wi ? &s_ref.m_park : &s_cpark;
	v.clear();
	for (int type = 0; type < 2; type++)
	{
		v.push_back(-1);
		for (RefTarget* t : lists[type])
			sig(v, t);
	}
	v.push_back(park->count);
	for (u32 i = 0; i < park->count; i++)
		v.push_back(tid(park->target[i]));
	v.push_back((long long)w->transfers.count);
	for (size_t n = 0; n < w->transfers.count; n++)
	{
		const gs_upload_queue& q = GS_ARRAY_ITEMS(&w->transfers, gs_upload_queue)[n];
		v.push_back((long long)q.blit.U64);
		v.push_back(q.draw);
	}
	const RefSource& s = w->src;
	v.push_back(tid(reinterpret_cast<const gs_tc_target*>(s.m_from_target)));
	v.push_back(id_of(s.m_texture));
	v.push_back((long long)reinterpret_cast<const gs_tc_region*>(&s.m_region)->bits);
	v.push_back((long long)w->mem);
	for (u16 i = gs_fast_list_first(w->heights.C()); i; i = gs_fast_list_next(w->heights.C(), i))
	{
		long long b[(sizeof(gs_tc_target_height) + 7) / 8];
		memset(b, 0, sizeof(b));
		memcpy(b, gs_fast_list_data(w->heights.C(), i), sizeof(gs_tc_target_height));
		v.insert(v.end(), b, b + sizeof(b) / 8);
	}
}

static void check_upper_depth_preload(void)
{
 static gs_tc_target target;
 static gs_tc_readback rb;
 static gs_local_memory mem;
 gs_tc_create_env e;
 gs_tc_life_env life;
 gs_tc_drop_env drop;
 GIFRegTEX0 tex0;
 int size[2]={640,480}, rect[4]={0,0,640,480};
 unsigned queries=s_restore_queries;
 memset(&e,0,sizeof(e));memset(&life,0,sizeof(life));memset(&drop,0,sizeof(drop));
 memset(&mem,0,sizeof(mem));memset(&rb,0,sizeof(rb));mem.m_vm_bytes=2u*VM_SIZE;rb.mem=&mem;
 life.drop_env=&drop;e.life=&life;e.rb=&rb;
 tex0.U64=0;tex0.TBW=10;tex0.PSM=PSMZ24;
 gs_tc_target_construct(&target,tex0,GS_TC_DEPTH_STENCIL,640,480,1.0f,NULL,false);
 CHECK(gs_tc_surface_set_backing((gs_tc_surface*)&target,16384u,2u*VM_SIZE),"upper preload physical address",0);
 CHECK(!gs_tc_preload_target(&e,tex0,size,size,false,false,true,rect,&target,NULL),"upper preload does not borrow a lower uploaded-clear marker",0);
 CHECK(target.m_end_block==21183u,"upper preload retains physical extent",0);
 CHECK(target.m_dirty.count==1 && target.m_dirty.items[0].rgba._u32==7,"upper preload queues real depth bytes",0);
 CHECK(s_restore_queries==queries+1 && s_restore_bp==16384u,"upper preload queries the physical restored pages",0);
 tex0.PSM=PSMCT24;
 CHECK(gs_tc_new_target_at(NULL,tex0,size,size,1.0f,GS_TC_RENDER_TARGET,true,0,false,false,true,rect,NULL,16384u,2u*VM_SIZE)==NULL,"unsupported upper colour preload is rejected",0);
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 30000;
	int i, hits[12] = {0};
	std::vector<long long> a, b;

	gs_util_init();
	gs_tc_target_ops_init();
	gs_tc_target_pool_init(sizeof(RefTarget), POOL);
	gs_tc_surface_offset_cache_init(&s_coffsets);
	gs_tc_surface_offset_cache_init(&s_ref.m_surface_offset_cache);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.copy_rect = op_copy;
		w->ops.stretch_rect = op_stretch;
		w->ops.stretch_rect_mask = op_stretch_mask;
		reinterpret_cast<gs_device*>(w->dev)->m_ops = &w->ops;
		gs_array_init(&w->transfers, sizeof(gs_upload_queue));
		gs_array_reserve(&w->transfers, 32);
	}
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
	gs_tc_relayout_bind(&s_w[0].mem, s_w[0].heights.C());
	static RefHW hw;
	hw.q = &s_w[1].transfers;
	g_ref_hw = &hw;
	g_ref_tc = &s_ref;
	env_init(&s_cenv, 0, s_clists);
	env_init(&s_ref.m_env, 1, s_ref.m_dst);
	gs_tc_snapshots_init(&s_csnap, nullptr);
	gs_tc_snapshots_init(&s_rsnap, nullptr);
	life_init(&s_clife, &s_cenv, &s_cdrop, &s_cpark, &s_csnap);
	life_init(&s_ref.m_life, &s_ref.m_env, &s_ref.m_drop, &s_ref.m_park, &s_rsnap);
	s_create.life = &s_clife;
	s_create.transfers = &s_w[0].transfers;
	s_create.rb = &s_crb;
	s_create.offsets = &s_coffsets;
	s_create.update = c_update;
	s_create.lookup_display = c_lookup_display;

	for (i = 0; i < n; i++)
	{
		if (i % 12 == 0)
			make_world();
		s_w[0].log.clear();
		s_w[1].log.clear();
		s_fail_create = rnd(20) == 0;
		s_restored = rnd(8) == 0;
		g_ref_no_depth = s_create.no_depth = rnd(6) == 0;
		g_ref_preload = rnd(3) == 0;
		s_cenv.download = s_ref.m_env.download = rnd(2) != 0;
		gs_state_n = 100 + (int)rnd(50);
		gs_state_transfer_n = (int)rnd(400);
		s_found = rnd(3) ? -1 : (int)rnd(NT);

		const RefTarget& T = s_w[0].t[rnd(NT)];
		GIFRegTEX0 TEX0;
		TEX0.U64 = 0;
		TEX0.TBP0 = rnd(3) ? (T.m_TEX0.TBP0 + (rnd(3) ? 0 : 32 * rnd(6))) & 0x3fff : rnd(0x4000);
		TEX0.TBW = rnd(4) ? T.m_TEX0.TBW : rnd(5) ? 1 + rnd(10) : 0;
		TEX0.PSM = rnd(3) ? T.m_TEX0.PSM : s_psms[rnd(7)];
		const int type = TEX0.PSM >= PSMZ32 ? 1 : 0;
		int sz[2] = {rnd(30) ? 64 * (1 + (int)rnd(10)) : 0, rnd(30) ? 32 * (1 + (int)rnd(16)) : 0};
		if (rnd(3) == 0)
		{
			/* (the size of what is there) */
			sz[0] = T.m_unscaled_size.x;
			sz[1] = T.m_unscaled_size.y;
		}
		const int vs[2] = {rnd(3) ? sz[0] : (int)rnd(640), rnd(3) ? sz[1] : (int)rnd(512)};
		const float scale = rnd(4) ? T.m_scale : s_scales[rnd(4)];
		const bool used = rnd(2), is_frame = rnd(5) == 0, preload = rnd(3) == 0, preserve = rnd(2);
		const u32 masks[] = {0, 0xFF000000u, 0x0F000000u, 0xF0000000u, 0x00FFFFFFu, 0x80000000u};
		const u32 fbmask = masks[rnd(6)];
		const int dr[4] = {0, 0, rnd(3) ? sz[0] : (int)rnd(640), rnd(3) ? sz[1] : (int)rnd(512)};
		const bool with_src = rnd(2);
		const unsigned op = rnd(8);
		bool cr, rr;
		const gs_tc_target* cdst;
		const gs_tc_target* rdst;
		if (op < 6)
		{
			cdst = gs_tc_new_target(&s_create, TEX0, sz, vs, scale, type, used, fbmask, is_frame, preload, preserve, dr,
				with_src ? &s_w[0].src : nullptr);
			{
				RefWorldScope sc;
				rdst = s_ref.CreateTarget(TEX0, GSVector2i(sz[0], sz[1]), GSVector2i(vs[0], vs[1]), scale, type, used, fbmask, is_frame,
					preload, preserve, GSVector4i(dr[0], dr[1], dr[2], dr[3]), with_src ? &s_w[1].src : nullptr);
			}
			cr = cdst != nullptr;
			rr = rdst != nullptr;
			hits[cr ? 0 : 1]++;
		}
		else
		{
			const bool fb = rnd(4) == 0;
			const bool pre = g_ref_preload;
			cdst = gs_tc_lookup_display_target(&s_create, TEX0, sz, scale, fb, pre);
			{
				RefWorldScope sc;
				rdst = s_ref.LookupDisplayTarget(TEX0, GSVector2i(sz[0], sz[1]), scale, fb);
			}
			cr = cdst != nullptr;
			rr = rdst != nullptr;
			hits[cr ? 2 : 3]++;
		}
		CHECK(cr == rr, "a target made", i);
		/* (the new one named alike in both) */
		if (cdst && pooled(cdst) && rdst && pooled(rdst) && tid(cdst) < 1000)
		{
			const_cast<RefTarget*>(static_cast<const RefTarget*>(cdst))->id = s_w[0].next_id++;
			const_cast<RefTarget*>(static_cast<const RefTarget*>(rdst))->id = s_w[1].next_id++;
		}
		CHECK(s_w[0].log == s_w[1].log, "what each did to its device and cache", i);
		if (getenv("DUMP") && s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++, printf("\n"))
				for (size_t j = 0; j < s_w[wi].log.size(); j++)
					printf("%lld%s", s_w[wi].log[j], j % 6 == 5 ? " | " : ",");
		state(a, 0);
		state(b, 1);
		CHECK(a == b, "the targets, park, uploads, source and memory", i);
		if (getenv("DUMP") && a != b && s_fails < 4)
		{
			size_t j = 0;
			while (j < a.size() && j < b.size() && a[j] == b[j])
				j++;
			printf("op %u at %zu of %zu/%zu:", op, j, a.size(), b.size());
			for (size_t k = j > 4 ? j - 4 : 0; k < j + 6 && k < a.size() && k < b.size(); k++)
				printf(" %lld/%lld", a[k], b[k]);
			printf("\n");
		}
		for (const long long* p = s_w[0].log.data(); p < s_w[0].log.data() + s_w[0].log.size(); p += 6)
		{
			if (*p == 3)
				hits[4]++;
			else if (*p == 6)
				hits[5]++;
			else if (*p == 8)
				hits[6]++;
			else if (*p == 4)
				hits[7]++;
		}
		if (s_w[0].transfers.count != (size_t)0 && cr)
			hits[8]++;
	}
	/* (every target back to the pool) */
	empty_world(0);
	{
		RefWorldScope sc;
		empty_world(1);
	}
	CHECK(hits[0] > n / 10 && hits[1] > n / 200 && hits[2] > n / 100 && hits[3] > n / 100 && hits[4] > n / 200 && hits[5] > n / 200,
		"(the cases reach every path)", 0);
	printf("  %d cases: %d made, %d not, %d display found or made, %d not; %d copies, %d masked stretches, %d stretches, %d targets parked or gone\n",
		n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[7], hits[6]);
	check_upper_depth_preload();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
