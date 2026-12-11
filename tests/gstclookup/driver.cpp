/* GSTCLookup.c held to the C++ it replaced (reference.cpp): draws'
 * targets looked up at random over random targets of both kinds - found
 * and relaid out, rescaled, read as 24-bit depth, their RGB pulled from
 * depth or preloaded, their dirty rects dropped under a draw over them;
 * frames found at or inside targets; targets made from one of the other
 * kind, converted, cleared or relaid out; old ones dropped - with the
 * pool and device now and then out of room, in two worlds with a device
 * each, the C in one and the C++ in the other. Every answer, everything
 * each did to its device and cache, the targets listed and parked field
 * by field, the heights and the memory count are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCLookup.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include <libretro.h>

GSDevice* g_ref_device;
bool g_ref_no_depth;
bool g_ref_preload;
bool g_ref_native_palette;
int g_ref_hpo;
float g_ref_upscale;
bool g_ref_clip;
RefTC* g_ref_tc;

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

static int s_fails;
static unsigned long long s_rng = 83;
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
	gs_texture_ops tops;
	Tex tex[NX];
	int made;
	std::vector<long long> log;
	RefTarget t[NT];
	gs_array_t transfers;
	u64 mem;
	FastList<gs_tc_target_height> heights;
	int next_id;
};
static World s_w[2];
static RefTC s_ref;
static FastList<RefTarget*> s_clists[2];
/* each world's cache around the lookup: [0] the C's, [1] the C++'s */
static gs_flat_map_t s_offsets[2];
static gs_tc_readback s_rb[2];
static gs_tc_park s_park[2];
static gs_tc_drop s_drop[2];
static gs_tc_drop_env s_env[2];
static gs_tc_life_env s_life[2];
static gs_tc_snapshots s_snap[2];
static gs_tc_create_env s_create[2];
static gs_tc_lookup_env s_lookup;
static bool s_fail_create, s_restored;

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
	t->base.m_ops = &w->tops;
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
bool gs_tc_take_restored_pages(gs_tc_readback* rb, u32 bp, u32 bw, u32 psm, const int r[4])
{
	(void)rb;
	logw(cur(), 10, bp, bw, psm, r[0] * 100000ll + r[1], r[2] * 100000ll + r[3]);
	return s_restored;
}
}
static void tex_free(gs_texture* t) { logw(reinterpret_cast<Tex*>(t)->w, 15, id_of(t)); }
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
static void c_update_target(gs_tc_target* t) { logw(&s_w[0], 7, tid(t)); }
void RefTarget::Update() { logw(&s_w[1], 7, tid(this)); }
void RefTC::UpdateTarget(gs_tc_target* t) { logw(&s_w[1], 7, tid(t)); }
static void destroy(void*, gs_tc_target* t)
{
	World* const w = cur();
	logw(w, 8, tid(t));
	gs_tc_target_release(t, &w->mem);
	if (pooled(t))
		gs_tc_target_pool_give(t);
}
void RefInvalidateSources(const RefTarget* t) { logw(&s_w[1], 5, tid(t)); }
void RefDestroy(RefTarget* t) { destroy(nullptr, t); }
static void r_read_init(void*, void*) { logw(cur(), 11); }
static void r_read_queue(void*, void*, gs_tc_target* t, const int r[4], u32 ch) { logw(cur(), 12, tid(t), r[0] * 100000ll + r[1], r[2] * 100000ll + r[3], ch); }
static void r_read_store(void*, void*) { logw(cur(), 13); }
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
	gs_tc_park* const park = &s_park[wi];
	const gs_tc_drop_env* const env = &s_env[wi];
	for (int type = 0; type < 2; type++)
	{
		for (RefTarget* t : lists[type])
			destroy(nullptr, t);
		lists[type].clear();
	}
	gs_tc_park_delete(park, env);
}

static const u32 s_psms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ24, PSMZ16, PSMZ32, PSMCT16S, PSMZ16S};
/* (some whose products are not whole) */
static const float s_scales[] = {1.0f, 2.0f, 1.3f, 1.5f};

static void make_world()
{
	unsigned seed[NT][16];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 16; j++)
			seed[k][j] = rnd(1u << 30);
	/* (now and then at the top of memory: targets that wrap) */
	const u32 base = rnd(6) ? rnd(64) << 5 : 0x3f00 + (rnd(8) << 5), bw = 1 + rnd(10);
	const float scale = s_scales[rnd(4)];
	unsigned tq[24][8];
	const int nq = (int)rnd(8);
	for (int k = 0; k < nq; k++)
		for (int j = 0; j < 8; j++)
			tq[k][j] = rnd(1u << 30);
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
			/* (many at one base pointer: the lookups find them) */
			const u32 p = s_psms[s[0] % 10];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.id = k;
			t.m_type = gs_psm[p].depth ? 1 : 0;
			t.m_TEX0.PSM = p;
			t.m_TEX0.TBW = s[1] % 3 ? bw : s[1] % 5 == 0 ? bw * 2 : 1 + s[1] % 10;
			t.m_TEX0.TBP0 = (base + (s[2] % 4) * 32 * (s[2] % 3 ? 1 : bw)) & 0x3fff;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_scale = s[3] % 4 ? scale : s_scales[s[3] % 4];
			t.m_unscaled_size.x = 64 * (1 + (int)(s[4] % 10));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[5] % 16));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = s[6] % 3 ? GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y)
			                     : GSVector4i((int)(s[7] % 64), (int)(s[7] >> 8) % 64, (int)(s[8] % 600), (int)(s[8] >> 10) % 500);
			t.m_drawn_since_read = t.m_valid;
			t.m_last_draw = (int)(s[9] % 20);
			t.m_age = (int)(s[9] >> 8) % 3;
			t.m_valid_alpha_low = s[10] & 1;
			t.m_valid_alpha_high = s[10] & 2;
			t.m_valid_rgb = (s[10] & 12) != 0;
			t.m_was_dst_matched = s[10] & 16;
			t.m_downscaled = s[10] & 32;
			t.m_32_bits_fmt = s[10] & 64;
			t.m_half_pixel_shift = s[10] & 128;
			t.m_alpha_max = (int)(s[13] % 256);
			t.m_rt_alpha_scale = s[13] % 5 == 0;
			t.readbacks_since_draw = (int)(s[13] >> 12) % 3;
			t.m_alpha_min = (int)(s[13] >> 8) % 128;
			for (int j = (int)(s[11] % 4); j > 0; j--)
			{
				GSDirtyRect d;
				memset(&d, 0, sizeof(d));
				const int x = (int)((s[14] >> j) % 3) * 64, y = (int)((s[14] >> (j + 3)) % 3) * 32;
				d.r = GSVector4i(x, y, x + 64 * (1 + (int)((s[15] >> j) % 6)), y + 32 * (1 + (int)((s[15] >> (j + 4)) % 8)));
				d.psm = s[14] % 5 ? p : s_psms[s[14] % 10];
				d.bw = s[15] % 3 ? t.m_TEX0.TBW : 1 + s[15] % 10;
				d.rgba._u32 = 1 + (s[15] >> (j * 2)) % 15;
				gs_dirty_rect_list_push(&t.m_dirty, &d);
			}
			Tex* const tx = make_tex(w, (int)(t.m_unscaled_size.x * t.m_scale), (int)(t.m_unscaled_size.y * t.m_scale),
				t.m_type ? GS_TEX_DEPTH_STENCIL : GS_TEX_COLOR, t.m_type ? GS_TEXTYPE_DEPTH_STENCIL : GS_TEXTYPE_RENDER_TARGET);
			tx->base.m_state = static_cast<decltype(tx->base.m_state)>(s[12] % 3);
			if (t.m_type)
				tx->base.m_clear_value.depth = (float)(s[12] % 1000) / 1000.0f;
			else
				tx->base.m_clear_value.color = s[12] * 2654435761u;
			t.m_texture = reinterpret_cast<GS_TC_TEX*>(&tx->base);
			lists[t.m_type].InsertFront(&t);
		}
		w->transfers.count = 0;
		for (int k = 0; k < nq; k++)
		{
			gs_upload_queue q;
			memset(&q, 0, sizeof(q));
			const RefTarget& t = w->t[tq[k][1] % NT];
			q.blit.DBP = t.m_TEX0.TBP0;
			q.blit.DBW = t.m_TEX0.TBW;
			q.blit.DPSM = t.m_TEX0.PSM;
			const int r[4] = {0, 0, t.m_unscaled_size.x, tq[k][5] % 2 ? t.m_unscaled_size.y : 32};
			memcpy(&q.rect, r, sizeof(r));
			q.draw = (int)k;
			q.zero_clear = tq[k][7] % 3 == 0;
			memcpy(gs_array_push(&w->transfers), &q, sizeof(q));
		}
		w->log.clear();
	}
	gs_flat_map_clear(&s_offsets[0]);
	gs_flat_map_clear(&s_offsets[1]);
}

static void sig(std::vector<long long>& v, const gs_tc_target* t)
{
	const gs_texture* const x = reinterpret_cast<const gs_texture*>(t->m_texture);
	const long long a[] = {tid(t), id_of(t->m_texture), x ? x->m_size.x * 100000ll + x->m_size.y : -1, (long long)t->m_TEX0.TBP0 << 32 | (long long)t->m_TEX0.TBW << 8 | t->m_TEX0.PSM, /* (the C++ left the rest unset) */
		t->m_unscaled_size.x, t->m_unscaled_size.y, fbits(t->m_scale), t->m_last_draw, t->m_valid_alpha_low, t->m_valid_alpha_high,
		t->m_valid_rgb, t->m_was_dst_matched, t->m_is_frame, t->m_used, t->readbacks_since_draw, t->m_type, t->m_alpha_max, t->m_alpha_min,
		t->m_rt_alpha_scale, t->readbacks_since_draw, t->m_end_block, t->m_downscaled, t->m_32_bits_fmt, t->m_half_pixel_shift, x ? (long long)x->m_state : -1,
		x ? (long long)x->m_clear_value.color : -1, t->m_valid.x, t->m_valid.y, t->m_valid.z, t->m_valid.w, (long long)t->m_dirty.count};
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
	const gs_tc_park* const park = &s_park[wi];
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
	v.push_back(w->transfers.count ? 1 : 0);
	v.push_back((long long)w->mem);
	for (u16 i = gs_fast_list_first(w->heights.C()); i; i = gs_fast_list_next(w->heights.C(), i))
	{
		long long b[(sizeof(gs_tc_target_height) + 7) / 8];
		memset(b, 0, sizeof(b));
		memcpy(b, gs_fast_list_data(w->heights.C(), i), sizeof(gs_tc_target_height));
		v.insert(v.end(), b, b + sizeof(b) / 8);
	}
}

/* Two existing targets can share raw TEX0 while occupying different banks. */
static void check_physical_lookup(void)
{
 static gs_tc_target target[2];
 static gs_texture texture[2];
 gs_tc_lookup_env lookup;
 gs_tc_create_env create;
 gs_tc_life_env life;
 gs_tc_drop_env drop;
 gs_tc_lookup_args a;
 gs_fast_list lists[2];
 unsigned page, bank;
 memset(target,0,sizeof(target));memset(texture,0,sizeof(texture));
 memset(&lookup,0,sizeof(lookup));memset(&create,0,sizeof(create));
 memset(&life,0,sizeof(life));memset(&drop,0,sizeof(drop));memset(&a,0,sizeof(a));
 for(bank=0;bank<2;bank++)gs_fast_list_init(&lists[bank],sizeof(gs_tc_target*));
 drop.lists[0]=&lists[0];drop.lists[1]=&lists[1];life.drop_env=&drop;create.life=&life;lookup.create=&create;
 for(bank=0;bank<2;bank++)
 {
  gs_tc_target* t=&target[bank];
  t->m_TEX0.TBW=1;t->m_TEX0.PSM=PSMZ24;t->m_type=GS_TC_DEPTH_STENCIL;t->m_block_shift=15;
  t->m_scale=1.0f;t->m_unscaled_size.x=64;t->m_unscaled_size.y=32;
  t->m_valid.x=0;t->m_valid.y=0;t->m_valid.z=64;t->m_valid.w=32;t->m_valid_rgb=true;
  t->m_texture=(GSTexture*)(void*)&texture[bank];
  CHECK(gs_fast_list_insert_front(&lists[1],&t),"physical lookup list",bank);
 }
 a.type=GS_TC_DEPTH_STENCIL;a.TEX0.TBW=1;a.TEX0.PSM=PSMZ24;a.size[0]=64;a.size[1]=32;
 a.scale=1.0f;a.used=true;a.preserve_rgb=true;a.preserve_alpha=true;a.vm_bytes=2u*VM_SIZE;
 for(page=0;page<512;page++)
 {
  for(bank=0;bank<2;bank++)
  {
   target[bank].m_TEX0.TBP0=page*32u;target[bank].m_base_block=(page+bank*512u)*32u;
   target[bank].m_end_block=target[bank].m_base_block+31u;
  }
  a.TEX0.TBP0=page*32u;
  for(bank=0;bank<2;bank++)
  {
   a.base_block=(page+bank*512u)*32u;
   CHECK(gs_tc_find_target(&lookup,&a)==&target[bank],"physical lookup keeps bank identity",page*2u+bank);
  }
 }
 a.TEX0.TBP0=0;a.base_block=16384u;a.vm_bytes=VM_SIZE;
 CHECK(gs_tc_find_target(&lookup,&a)==NULL,"four-MiB lookup rejects upper base",0);
 a.vm_bytes=2u*VM_SIZE;a.base_block=16385u;
 CHECK(gs_tc_find_target(&lookup,&a)==NULL,"lookup rejects mismatched raw base",0);
 a.base_block=32768u;
 CHECK(gs_tc_find_target(&lookup,&a)==NULL,"lookup rejects past physical backing",0);
 for(bank=0;bank<2;bank++)gs_fast_list_clear(&lists[bank]);
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 30000;
	int i, hits[12] = {0};
	std::vector<long long> a, b;

	gs_util_init();
	gs_tc_target_ops_init();
	gs_tc_target_pool_init(sizeof(RefTarget), POOL);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		w->ops.copy_rect = op_copy;
		w->ops.stretch_rect = op_stretch;
		w->ops.stretch_rect_mask = op_stretch_mask;
		w->tops.free = tex_free;
		reinterpret_cast<gs_device*>(w->dev)->m_ops = &w->ops;
		gs_array_init(&w->transfers, sizeof(gs_upload_queue));
		gs_array_reserve(&w->transfers, 32);
		gs_tc_surface_offset_cache_init(&s_offsets[wi]);
		env_init(&s_env[wi], wi, wi ? s_ref.m_dst : s_clists);
		gs_tc_snapshots_init(&s_snap[wi], nullptr);
		life_init(&s_life[wi], &s_env[wi], &s_drop[wi], &s_park[wi], &s_snap[wi]);
		s_create[wi].life = &s_life[wi];
		s_create[wi].transfers = &w->transfers;
		s_create[wi].rb = &s_rb[wi];
		s_create[wi].offsets = &s_offsets[wi];
		s_create[wi].update = wi ? nullptr : c_update;
	}
	g_gs_device_c = reinterpret_cast<gs_device*>(s_w[0].dev);
	g_ref_device = reinterpret_cast<GSDevice*>(s_w[1].dev);
	gs_tc_relayout_bind(&s_w[0].mem, s_w[0].heights.C());
	g_ref_tc = &s_ref;
	s_ref.heights = &s_w[1].heights;
	s_ref.memory = &s_w[1].mem;
	s_ref.m_create = s_create[1];
	s_ref.m_create.update = [](void*, gs_tc_target* t) { logw(&s_w[1], 7, tid(t)); };
	s_lookup.create = &s_create[0];
	s_lookup.heights = s_w[0].heights.C();
	s_lookup.update_target = c_update_target;

	for (i = 0; i < n; i++)
	{
		if (i % 10 == 0)
			make_world();
		s_w[0].log.clear();
		s_w[1].log.clear();
		s_fail_create = rnd(25) == 0;
		s_restored = rnd(8) == 0;
		g_ref_no_depth = s_create[0].no_depth = s_create[1].no_depth = s_ref.m_create.no_depth = rnd(8) == 0;
		g_ref_preload = rnd(3) == 0;
		g_ref_native_palette = s_lookup.native_palette_draw = rnd(2) != 0;
		g_ref_hpo = rnd(3) == 0 ? GS_HPO_NATIVE : 0;
		s_lookup.hpo_native = g_ref_hpo == GS_HPO_NATIVE;
		g_ref_clip = s_lookup.clip_control = rnd(2) != 0;
		g_ref_upscale = s_life[0].upscale = s_life[1].upscale = rnd(2) ? 1.0f : 2.0f;
		s_env[0].download = s_env[1].download = rnd(2) != 0;
		gs_state_n = 100 + (int)rnd(50);

		const RefTarget& T = s_w[0].t[rnd(NT)];
		gs_tc_lookup_args la;
		memset(&la, 0, sizeof(la));
		la.TEX0.TBP0 = rnd(6) ? T.m_TEX0.TBP0 : (T.m_TEX0.TBP0 + 32 * rnd(3)) & 0x3fff;
		la.TEX0.TBW = rnd(3) ? T.m_TEX0.TBW : rnd(2) ? T.m_TEX0.TBW * 2 : 1 + rnd(10);
		la.TEX0.PSM = rnd(3) ? T.m_TEX0.PSM : s_psms[rnd(10)];
		la.type = rnd(4) ? (gs_psm[la.TEX0.PSM].depth ? 1 : 0) : (int)rnd(2);
		la.size[0] = rnd(4) ? T.m_unscaled_size.x : 64 * (1 + (int)rnd(12));
		la.size[1] = rnd(4) ? T.m_unscaled_size.y : 32 * (1 + (int)rnd(18));
		if (rnd(40) == 0)
			la.size[0] = la.size[1] = 0;
		la.scale = rnd(3) ? T.m_scale : s_scales[rnd(4)];
		la.used = rnd(4) != 0;
		{
			const u32 masks[] = {0, 0xFF000000u, 0x00FFFFFFu, 0x0F000000u, 0xFFFFFFFFu};
			la.fbmask = masks[rnd(5)];
		}
		la.is_frame = rnd(6) == 0;
		la.preload = rnd(3) == 0;
		la.preserve_rgb = rnd(2) != 0;
		la.preserve_alpha = rnd(2) != 0;
		la.draw_rect[0] = rnd(4) ? 0 : (int)rnd(64);
		la.draw_rect[1] = rnd(4) ? 0 : (int)rnd(64);
		la.draw_rect[2] = rnd(3) ? la.size[0] : (int)rnd(700);
		la.draw_rect[3] = rnd(3) ? la.size[1] : (int)rnd(600);
		la.is_shuffle = rnd(5) == 0;
		la.possible_clear = rnd(3) == 0;
		la.preserve_scale = rnd(2) != 0;
		const int kk = (int)rnd(NT), ik = (int)rnd(NT);
		const bool with_keep = rnd(4) == 0, with_in_use = rnd(4) == 0;
		la.keep = with_keep ? &s_w[0].t[kk] : nullptr;
		la.in_use = with_in_use ? &s_w[0].t[ik] : nullptr;

		la.base_block = la.TEX0.TBP0;
		la.vm_bytes = VM_SIZE;
		const gs_tc_target* const cdst = gs_tc_find_target(&s_lookup, &la);
		const RefTarget* rdst;
		{
			RefWorldScope sc;
			rdst = s_ref.LookupTarget(la.TEX0, GSVector2i(la.size[0], la.size[1]), la.scale, la.type, la.used, la.fbmask, la.is_frame,
				la.preload, la.preserve_rgb, la.preserve_alpha, GSVector4i(la.draw_rect[0], la.draw_rect[1], la.draw_rect[2], la.draw_rect[3]),
				la.is_shuffle, la.possible_clear, la.preserve_scale, with_keep ? &s_w[1].t[kk] : nullptr, with_in_use ? &s_w[1].t[ik] : nullptr);
		}
		/* (the new one named alike in both) */
		if (cdst && pooled(cdst) && rdst && pooled(rdst) && tid(cdst) < 1000)
		{
			const_cast<RefTarget*>(static_cast<const RefTarget*>(cdst))->id = s_w[0].next_id++;
			const_cast<RefTarget*>(rdst)->id = s_w[1].next_id++;
		}
		CHECK((cdst != nullptr) == (rdst != nullptr) && (!cdst || tid(cdst) == tid(rdst)), "the target found or made", i);
		hits[cdst ? (pooled(cdst) ? 0 : la.is_frame ? 2 : 1) : 3]++;
		CHECK(s_w[0].log == s_w[1].log, "what each did to its device and cache", i);
		if (getenv("DUMP") && s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++, printf("\n"))
				for (size_t j = 0; j < s_w[wi].log.size(); j++)
					printf("%lld%s", s_w[wi].log[j], j % 6 == 5 ? " | " : ",");
		state(a, 0);
		state(b, 1);
		CHECK(a == b, "the targets, park, heights and memory", i);
		if (getenv("DUMP") && a != b && s_fails < 4)
		{
			size_t j = 0;
			while (j < a.size() && j < b.size() && a[j] == b[j])
				j++;
			printf("at %zu of %zu/%zu:", j, a.size(), b.size());
			for (size_t k = j > 4 ? j - 4 : 0; k < j + 6 && k < a.size() && k < b.size(); k++)
				printf(" %lld/%lld", a[k], b[k]);
			printf("\n");
		}
		for (const long long* p = s_w[0].log.data(); p < s_w[0].log.data() + s_w[0].log.size(); p += 6)
		{
			if (*p == 4)
				hits[4]++;
			else if (*p == 6)
				hits[5]++;
			else if (*p == 8)
				hits[6]++;
			else if (*p == 15)
				hits[7]++;
			else if (*p == 1 || *p == 9)
				hits[8]++;
		}
	}
	/* (every target back to the pool) */
	empty_world(0);
	{
		RefWorldScope sc;
		empty_world(1);
	}
	CHECK(hits[0] > n / 100 && hits[1] > n / 10 && hits[2] > n / 100 && hits[3] > n / 100 && hits[4] > n / 100 && hits[6] > n / 100
		&& hits[7] > n / 200, "(the cases reach every path)", 0);
	printf("  %d cases: %d made from the other kind, %d found, %d frames, %d none; %d stretches, %d masked, %d targets gone, "
		"%d textures freed, %d made\n", n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6], hits[7], hits[8]);
	check_physical_lookup();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
