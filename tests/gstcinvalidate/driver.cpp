/* GSTCInvalidate.c held to the C++ it replaced (reference.cpp): random
 * writes over random sources and targets - sources dropped or their
 * tiles made invalid (repeating ones through their tile maps), targets
 * marked dirty by rect or by page, dropped when dirty all over, their
 * alpha made invalid, parked ones retired - and random reads, the
 * targets drawn over them queued to be read back (and brought up to
 * date first), in two worlds, the C in one and the C++ in the other.
 * Everything each did (sources and targets destroyed, hash entries given
 * back, target updates, reads queued and stored, parked targets read and
 * destroyed), the targets field by field, the lists, the source map and
 * every source's valid tiles are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCInvalidate.h"
#include "GS/GSLocalMemory.h"
#include <libretro.h>

bool g_ref_partial_off;
bool g_ref_downloads;
bool g_ref_no_depth;
int g_ref_preloading;

static void log_any(enum retro_log_level, const char*, ...) {}
extern "C" retro_log_printf_t log_cb;
retro_log_printf_t log_cb = log_any;

static int s_fails;
static unsigned long long s_rng = 101;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 12
#define NS 24
#define NE 256
struct World
{
	std::vector<long long> log;
	RefTarget t[NT];
	bool alive[NT];
	RefSource* s;
	unsigned char hash[NS];
	/* (on the heap, its tile lists last: a page past the end is caught) */
	gs_tc_source_map& map = *new gs_tc_source_map;
	gs_tc_readback rb;
	GSPage2TileMap p2t;
	gs_int2 entries[NE];
	int calls;
};
static World s_w[2];
static RefTC s_ref;
static FastList<RefTarget*> s_clists[2];
static gs_tc_park s_cpark;
static gs_tc_drop s_drop[2];
static gs_tc_drop_env s_cenv;
static gs_flat_map_t s_coffsets;
static gs_tc_invalidate_env s_env;
static u64 s_mem[2];
static unsigned s_read_seed;

static int world_of_target(const gs_tc_target* t) { return t >= &s_w[1].t[0] && t < s_w[1].t + NT ? 1 : 0; }
static int tid(const gs_tc_target* t) { return static_cast<const RefTarget*>(t)->id; }
static void logw(int wi, long long a, long long b = 0, long long c = 0, long long d = 0, long long e = 0)
{
	const long long v[5] = {a, b, c, d, e};
	s_w[wi].log.insert(s_w[wi].log.end(), v, v + 5);
}

/* --- the cache around them, in each world --- */
static void src_destroy(gs_tc_source* s)
{
	const int wi = s >= s_w[1].s && s < s_w[1].s + NS ? 1 : 0;
	logw(wi, 1, static_cast<RefSource*>(s)->id);
	s->m_alive = 0;
}
static void tgt_destroy(void*, gs_tc_target* t)
{
	const int wi = world_of_target(t);
	logw(wi, 2, tid(t));
	s_w[wi].alive[tid(t)] = false;
}
void RefDestroy(RefTarget* t) { tgt_destroy(nullptr, t); }
void RefInvalidateSources(const RefTarget* t) { logw(1, 3, tid(t)); }
static void c_update(void*, gs_tc_target* t) { logw(0, 4, tid(t)); }
void RefTarget::Update() { logw(1, 4, tid(this)); }
static void read_init(void*, void* r) { logw(r == (void*)&s_w[1] ? 1 : 0, 5); }
static void read_queue(void*, void* r, gs_tc_target* t, const int rc[4], u32 ch)
{
	logw(world_of_target(t), 6, tid(t), rc[0] * 100000ll + rc[1], rc[2] * 100000ll + rc[3], ch);
	(void)r;
}
static void read_store(void*, void* r) { logw(r == (void*)&s_w[1] ? 1 : 0, 7); }
extern "C" {
void gs_tc_invalidate_sources_from_target(const gs_tc_target* t) { logw(0, 3, tid(t)); }
void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }
void gs_tc_hash_release(gs_tc_hash_entry* e)
{
	const unsigned char* p = reinterpret_cast<const unsigned char*>(e);
	const int wi = p >= s_w[1].hash && p < s_w[1].hash + NS ? 1 : 0;
	logw(wi, 8, (long long)(p - s_w[wi].hash));
}
/* (the read batches, the test's: whether a read was queued is drawn
 * alike in both worlds, call by call) */
bool gs_tc_read_batch_queue(gs_tc_readback* rb, gs_tc_read_batch* b, gs_tc_target* t, const int r[4], u32 channels)
{
	const int wi = rb == &s_w[1].rb ? 1 : 0;
	const bool did = ((s_read_seed >> (s_w[wi].calls++ % 16)) & 3) != 0;
	(void)b;
	logw(wi, 9, tid(t), r[0] * 100000ll + r[1], r[2] * 100000ll + r[3], channels * 2 + did);
	return did;
}
void gs_tc_read_batch_store(gs_tc_readback* rb, gs_tc_read_batch* b)
{
	(void)b;
	logw(rb == &s_w[1].rb ? 1 : 0, 10);
}
/* (local memory's transfers, which these do not reach) */
void gs_local_memory_populate_transfers(void) {}
void gs_local_memory_read_texture_blocks(gs_local_memory*, const gs_offset*, const int*, u8*, int, const GIFRegTEXA*) {}
}

static void env_init(gs_tc_drop_env* e, int wi, FastList<RefTarget*>* lists)
{
	static int s_read_draw[2][4][GS_MAX_PAGES];
	memset(e, 0, sizeof(*e));
	e->lists[0] = lists[0].C();
	e->lists[1] = lists[1].C();
	for (int c = 0; c < 4; c++)
		for (u32 p = 0; p < GS_MAX_PAGES; p++)
			s_read_draw[wi][c][p] = -1;
	e->page_read_draw = s_read_draw[wi];
	e->reads = &s_w[wi];
	e->read_init = read_init;
	e->read_queue = read_queue;
	e->read_store = read_store;
	e->destroy = tgt_destroy;
	e->memory = &s_mem[wi];
}

static const u32 s_tpsms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16};
static const u32 s_spsms[] = {PSMCT32, PSMCT16, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32, PSMCT24};

static void make_world()
{
	unsigned seed[NT][12], sseed[NS][10], pe[NE];
	for (int k = 0; k < NT; k++)
		for (int j = 0; j < 12; j++)
			seed[k][j] = rnd(1u << 30);
	for (int k = 0; k < NS; k++)
		for (int j = 0; j < 10; j++)
			sseed[k][j] = rnd(1u << 30);
	for (int k = 0; k < NE; k++)
		pe[k] = rnd(1u << 30);
	const u32 base = rnd(40) << 5, bw = 1 + rnd(10);
	const int parked = (int)rnd(3);
	for (int wi = 0; wi < 2; wi++)
	{
		World* const w = &s_w[wi];
		FastList<RefTarget*>* const lists = wi ? s_ref.m_dst : s_clists;
		gs_tc_park* const park = wi ? &s_ref.m_park : &s_cpark;
		lists[0].clear();
		lists[1].clear();
		park->count = 0;
		/* a tile map: a page's tiles, a few each */
		for (int k = 0; k < NE; k++)
		{
			w->entries[k].x = (int)(pe[k] % GS_MAX_PAGES);
			w->entries[k].y = (int)(pe[k] >> 9);
		}
		w->p2t.entries = reinterpret_cast<const GSVector2i*>(w->entries);
		for (u32 p = 0; p <= GS_MAX_PAGES; p++)
			w->p2t.first[p] = p < 64 ? p * 4 : 256;
		for (int k = 0; k < NT; k++)
		{
			const unsigned* s = seed[k];
			RefTarget& t = w->t[k];
			const u32 p = s_tpsms[s[0] % 8];
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.id = k;
			t.m_type = gs_psm[p].depth ? 1 : 0;
			t.m_TEX0.PSM = p;
			t.m_TEX0.TBW = s[1] % 3 ? bw : 1 + s[1] % 10;
			t.m_TEX0.TBP0 = (base + (s[2] % 6) * 32 + (s[2] % 7 == 0 ? s[3] % 32 : 0)) & 0x3fff;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_unscaled_size.x = 64 * (1 + (int)(s[4] % 8));
			t.m_unscaled_size.y = 32 * (1 + (int)(s[5] % 12));
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, p, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_valid = GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_drawn_since_read = s[6] % 4 ? GSVector4i((int)(s[7] % 2) * 32, 0, t.m_unscaled_size.x, (int)(s[7] >> 4) % 256 + 32)
			                               : GSVector4i::zero();
			t.m_age = s[9] % 3;
			t.m_valid_alpha_low = s[8] & 1;
			t.m_valid_alpha_high = s[8] & 2;
			t.m_valid_rgb = s[8] & 4;
			t.m_32_bits_fmt = s[8] & 8;
			t.readbacks_since_draw = (int)(s[8] >> 4) % 3;
			t.m_scale = 1.0f;
			for (int j = (int)(s[9] % 3); j > 0; j--)
			{
				GSDirtyRect d;
				memset(&d, 0, sizeof(d));
				const int x = (int)((s[10] >> j) % 3) * 64, y = (int)((s[10] >> (j + 3)) % 3) * 32;
				d.r = GSVector4i(x, y, x + 64 * (1 + (int)((s[11] >> j) % 4)), y + 32 * (1 + (int)((s[11] >> (j + 4)) % 6)));
				d.psm = p;
				d.bw = t.m_TEX0.TBW;
				d.rgba._u32 = 1 + (s[11] >> (j * 2)) % 15;
				gs_dirty_rect_list_push(&t.m_dirty, &d);
			}
			w->alive[k] = true;
			if (k < parked)
				gs_tc_park_target(park, &s_drop[wi], &t, wi ? &s_ref.m_env : &s_cenv);
			else
				lists[t.m_type].InsertFront(&t);
		}
		/* the sources */
		gs_tc_source_map_remove_all(&w->map, [](gs_tc_source*) {});
		for (int k = 0; k < NS; k++)
		{
			const unsigned* s = sseed[k];
			RefSource& src = w->s[k];
			const u32 p = s_spsms[s[0] % 9];
			const u32 sbp = (base + (s[1] % 8) * 32 + (s[1] % 5 == 0 ? s[1] % 32 : 0)) & 0x3fff;
			const u32 sbw = s[2] % 3 ? bw : 1 + s[2] % 10;
			const int sw = 64 * (1 + (int)(s[3] % 6)), sh = 32 * (1 + (int)(s[3] >> 4) % 8);
			const gs_offset off = gs_offset_make(&gs_psm[p].info, sbp, sbw, p);
			memset(static_cast<gs_tc_source*>(&src), 0, sizeof(gs_tc_source));
			src.id = k;
			src.m_alive = GS_TC_SOURCE_ALIVE;
			src.m_TEX0.TBP0 = sbp;
			src.m_base_block = src.m_TEX0.TBP0;
			src.m_block_shift = 14;
			src.m_TEX0.TBW = sbw;
			src.m_TEX0.PSM = p;
			src.m_TEX0.TW = 6 + s[4] % 5;
			src.m_TEX0.TH = 6 + (s[4] >> 4) % 5;
			src.m_end_block = gs_psm_end_block(sbp, sbw, p, sw, sh);
			src.m_unscaled_size.x = sw;
			src.m_unscaled_size.y = sh;
			src.m_target = s[5] % 4 == 0;
			src.m_from_target_TEX0.TBP0 = s[5] % 3 ? sbp : (sbp + 32) & 0x3fff;
			src.m_from_hash_cache = s[6] % 5 == 0 ? reinterpret_cast<gs_tc_hash_entry*>(&w->hash[k]) : nullptr;
			src.m_repeating = s[6] % 3 == 1;
			src.m_p2t = src.m_repeating && s[6] % 2 ? &w->p2t : nullptr;
			src.m_valid_init = s[7] % 4 != 0;
			for (u32 j = 0; j < GS_MAX_PAGES; j++)
				src.m_valid[j] = (s[8] * (j + 1)) ^ s[9];
			src.m_complete_layers = (u8)(s[7] >> 8);
			gs_offset_page_looper(&src.m_pages, &off, 0, 0, sw, sh);
			gs_tc_source_map_add(&w->map, &src);
		}
		w->log.clear();
	}
	gs_flat_map_clear(&s_coffsets);
	gs_flat_map_clear(&s_ref.m_surface_offset_cache);
}

static void sig(std::vector<long long>& v, const RefTarget& t)
{
	const long long a[] = {t.id, (long long)t.m_TEX0.U64, t.m_valid_alpha_low, t.m_valid_alpha_high, t.m_valid_rgb, t.readbacks_since_draw,
		t.m_drawn_since_read.x, t.m_drawn_since_read.y, t.m_drawn_since_read.z, t.m_drawn_since_read.w, (long long)t.m_dirty.count};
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
	const gs_tc_park* const park = wi ? &s_ref.m_park : &s_cpark;
	v.clear();
	for (int k = 0; k < NT; k++)
	{
		v.push_back(w->alive[k]);
		if (w->alive[k])
			sig(v, w->t[k]);
	}
	for (int type = 0; type < 2; type++)
	{
		v.push_back(-1);
		for (RefTarget* t : lists[type])
			v.push_back(t->id);
	}
	v.push_back(park->count);
	for (u32 i = 0; i < park->count; i++)
		v.push_back(tid(park->target[i]));
	v.push_back(w->map.count);
	for (u32 i = 0; i < w->map.count; i++)
		v.push_back(static_cast<RefSource*>(w->map.surfaces[i])->id);
	for (u32 p = 0; p < GS_MAX_PAGES; p++)
		for (u16 i = gs_fast_list_first(&w->map.map[p]); i; i = gs_fast_list_next(&w->map.map[p], i))
			v.push_back(p * 1000 + (*static_cast<RefSource* const*>(gs_fast_list_data(&w->map.map[p], i)))->id);
	for (int k = 0; k < NS; k++)
	{
		unsigned long long h = 1469598103934665603ull;
		for (u32 j = 0; j < GS_MAX_PAGES; j++)
			h = (h ^ w->s[k].m_valid[j]) * 1099511628211ull;
		v.push_back((long long)(h >> 1));
		v.push_back(w->s[k].m_complete_layers);
		v.push_back(w->s[k].m_alive == GS_TC_SOURCE_ALIVE);
	}
}

/* Same low register bits, different physical pages. Test real map insertion
 * and erasure too: a modulo-512 index must not select the opposite bank. */
static void expanded_pages()
{
	static gs_local_memory mem;
	const int rect[4] = {0, 0, 64, 32};
	mem.m_vm_bytes = 2u * VM_SIZE;
	s_w[0].rb.mem = &mem;
	for (u32 page = 0; page < 1024; page++)
		for (u32 mode = 0; mode < 3; mode++)
		{
			gs_tc_source_map_remove_all(&s_w[0].map, src_destroy);
			for (u32 j = 0; j < 4; j++)
			{
				RefSource& source = s_w[0].s[j];
				const u32 bp = (j == 1 ? page ^ 512u : page) << 5;
				const u32 psm = j < 2 ? PSMCT32 : j == 2 ? PSMT8H : PSMT4HL;
				const gs_offset off = gs_offset_make(&gs_psm[psm].info, bp, 1, psm);
				memset(static_cast<gs_tc_source*>(&source), 0, sizeof(gs_tc_source));
				source.id = (int)j;
				source.m_alive = GS_TC_SOURCE_ALIVE;
				source.m_TEX0.TBP0 = bp;
				source.m_TEX0.TBW = 1;
				source.m_TEX0.PSM = psm;
				source.m_base_block = bp;
				source.m_block_shift = 15;
				gs_offset_page_looper(&source.m_pages, &off, 0, 0, 64, 32);
				gs_tc_source_map_add(&s_w[0].map, &source);
			}
			gs_tc_invalidate_write(&s_env, page << 5, 1, mode == 0 ? PSMZ24 : PSMZ32,
				rect, false, nullptr, mode == 1 ? 0xff000000u : 0);
			CHECK(s_w[0].s[0].m_alive == 0, "expanded written page invalidated", page);
			CHECK(s_w[0].s[1].m_alive == GS_TC_SOURCE_ALIVE, "expanded opposite bank retained", page);
			CHECK((s_w[0].s[2].m_alive != 0) == (mode != 2), "expanded high byte mask", page);
			CHECK((s_w[0].s[3].m_alive != 0) == (mode != 2), "expanded high nibble mask", page);
			CHECK(s_w[0].map.count == (mode == 2 ? 1u : 3u), "expanded map removal", page);
		}
	gs_tc_source_map_remove_all(&s_w[0].map, src_destroy);
	s_w[0].rb.mem = nullptr;
	printf("  expanded: 1024 physical pages, opposite-bank isolation and byte/nibble masks\n");
}


static void expanded_cpu_pages()
{
 static gs_local_memory mem;
 FastList<RefTarget*> empty[2];
 gs_tc_drop_env drop = s_cenv;
 gs_tc_invalidate_env env = s_env;
 gs_tc_park park = {};
 drop.lists[0] = empty[0].C(); drop.lists[1] = empty[1].C();
 env.drop_env = &drop; env.park = &park; env.preloading = 0; env.partial_off = false;
 mem.m_vm_bytes = 2u * VM_SIZE; s_w[0].rb.mem = &mem;
 const int rect[4] = {0,0,64,32};
 for (u32 page=0;page<1024;page++)
 {
  gs_tc_source_map_remove_all(&s_w[0].map,src_destroy);
  RefSource& source = s_w[0].s[0];
  memset(static_cast<gs_tc_source*>(&source),0,sizeof(gs_tc_source));
  source.id=0; source.m_alive=GS_TC_SOURCE_ALIVE; source.m_base_block=page<<5;
  source.m_block_shift=15; source.m_TEX0.TBP0=source.m_base_block;
  source.m_TEX0.TBW=1; source.m_TEX0.PSM=PSMCT32;
  source.m_TEX0.TW=6; source.m_TEX0.TH=5; source.m_valid_init=true;
  memset(source.m_valid,0xff,sizeof(source.m_valid)); source.m_complete_layers=1;
  const gs_offset off=gs_offset_make(&gs_psm[PSMCT32].info,page<<5,1,PSMCT32);
  gs_offset_page_looper(&source.m_pages,&off,0,0,64,32);
  gs_tc_source_map_add(&s_w[0].map,&source);
  gs_tc_invalidate_write(&env,page<<5,1,PSMCT32,rect,true,nullptr,0);
  CHECK((source.m_alive!=0)==(page<512),"CPU lower texture retained / upper removed",page);
  if(page<512)
  {
   CHECK(source.m_complete_layers==0,"CPU complete mip layers invalid",page);
   for(u32 j=0;j<512;j++) CHECK(source.m_valid[j]==(j==page?0u:0xffffffffu),"CPU only written page invalid",page);
  }
 }
 gs_tc_source_map_remove_all(&s_w[0].map,src_destroy); s_w[0].rb.mem=nullptr;

 s_w[0].rb.mem=&mem;
 for (u32 page=1;page<512;page++)
 {
  RefSource& source=s_w[0].s[0];
  memset(static_cast<gs_tc_source*>(&source),0,sizeof(gs_tc_source));
  source.id=0;source.m_alive=GS_TC_SOURCE_ALIVE;source.m_base_block=(page-1)<<5;source.m_block_shift=15;
  source.m_TEX0.TBP0=source.m_base_block;source.m_TEX0.TBW=2;source.m_TEX0.PSM=PSMCT32;
  source.m_TEX0.TW=7;source.m_TEX0.TH=5;source.m_valid_init=true;source.m_complete_layers=1;
  memset(source.m_valid,0xff,sizeof(source.m_valid));
  const gs_offset off=gs_offset_make(&gs_psm[PSMCT32].info,source.m_base_block,2,PSMCT32);
  gs_offset_page_looper(&source.m_pages,&off,0,0,128,32);
  gs_tc_source_map_add(&s_w[0].map,&source);
  gs_tc_invalidate_write(&env,page<<5,1,PSMCT32,rect,false,nullptr,0);
  CHECK(source.m_alive!=0,"draw away from lower texture base retains source",page);
  CHECK(source.m_complete_layers==0 && source.m_valid[page]==0 && source.m_valid[page-1]==0xffffffffu,"draw invalidates only written page",page);
  gs_tc_source_map_remove_all(&s_w[0].map,src_destroy);
 }
 s_w[0].rb.mem=nullptr;

 s_w[0].rb.mem=&mem;
 for (u32 mode=0;mode<7;mode++)
 {
  RefSource& source=s_w[0].s[0];
  const u32 base=mode==6?511u:1u, written=base+1;
  memset(static_cast<gs_tc_source*>(&source),0,sizeof(gs_tc_source));
  source.id=0;source.m_alive=GS_TC_SOURCE_ALIVE;source.m_base_block=base<<5;source.m_block_shift=15;
  source.m_TEX0.TBP0=source.m_base_block;source.m_TEX0.TBW=2;source.m_TEX0.PSM=PSMCT32;
  source.m_TEX0.TW=7;source.m_TEX0.TH=5;source.m_valid_init=true;source.m_complete_layers=1;
  source.m_repeating=mode<=2;source.m_target=mode==4;
  if(mode==5)source.m_from_hash_cache=reinterpret_cast<gs_tc_hash_entry*>(&s_w[0].hash[0]);
  if(mode==1)
  {
   for(u32 j=0;j<=512;j++)s_w[0].p2t.first[j]=j<=written?0:1;
   s_w[0].entries[0].x=7;s_w[0].entries[0].y=(int)~8u;
   s_w[0].p2t.entries=reinterpret_cast<const GSVector2i*>(s_w[0].entries);
   source.m_p2t=&s_w[0].p2t;
  }
  memset(source.m_valid,0xff,sizeof(source.m_valid));
  const gs_offset off=gs_offset_make(&gs_psm[PSMCT32].info,source.m_base_block,2,PSMCT32);
  gs_offset_page_looper(&source.m_pages,&off,0,0,128,32);
  gs_tc_source_map_add(&s_w[0].map,&source);
  env.partial_off=mode==2;env.preloading=mode==3?GS_PRELOAD_FULL:0;
  gs_tc_invalidate_write(&env,written<<5,1,PSMCT32,rect,false,nullptr,0);
  const bool keep=mode==0||mode==1||mode==3;
  CHECK((source.m_alive!=0)==keep,"repeating/hash/target/cross-bank eligibility",mode);
  if(keep)
  {
   CHECK(source.m_complete_layers==0,"retained layer made incomplete",mode);
   for(u32 j=0;j<512;j++)
   {
    const u32 expected=mode==0?0u:mode==1&&j==7?~8u:0xffffffffu;
    CHECK(source.m_valid[j]==expected,"repeated page-to-tile masks or preload retention",mode);
   }
  }
  gs_tc_source_map_remove_all(&s_w[0].map,src_destroy);
 }
 s_w[0].rb.mem=nullptr;
 printf("  expanded CPU uploads: lower-page tile retention and upper-page whole invalidation\n");
}

/* The old scalar expanded-memory walk is retained as allocation-failure
 * fallback. Exercise it and the index over identical worlds and compare
 * source lifetime, destruction/hash order, dense moves and partial tiles. */
static void expanded_differential()
{
 static gs_local_memory mem[2];
 FastList<RefTarget*> targets[2][2];
 gs_tc_drop_env drops[2] = {s_cenv,s_cenv};
 gs_tc_park parks[2] = {};
 gs_tc_invalidate_env env[2] = {s_env,s_env};
 static const u32 formats[]={PSMCT32,PSMCT24,PSMCT16,PSMCT16S,PSMT8,PSMT4,PSMT8H,PSMT4HL,PSMT4HH,PSMZ32,PSMZ24,PSMZ16S};
 unsigned tests=0;
 CHECK(s_w[0].map.physical!=nullptr && s_w[1].map.physical==nullptr,"indexed/scalar worlds",0);
 for(int wi=0;wi<2;wi++)
 {
  gs_tc_source_map_remove_all(&s_w[wi].map,src_destroy);
  mem[wi].m_vm_bytes=2u*VM_SIZE;s_w[wi].rb.mem=&mem[wi];
  drops[wi].lists[0]=targets[wi][0].C();drops[wi].lists[1]=targets[wi][1].C();
  env[wi].src=&s_w[wi].map;env[wi].rb=&s_w[wi].rb;env[wi].drop_env=&drops[wi];env[wi].park=&parks[wi];
 }
 for(unsigned trial=0;trial<2500;trial++)
 {
  for(int wi=0;wi<2;wi++){gs_tc_source_map_remove_all(&s_w[wi].map,src_destroy);s_w[wi].log.clear();}
  for(unsigned k=0;k<NS;k++)
  {
   const u32 bp=rnd(1024)*32u+rnd(2),bw=1u<<rnd(5),psm=formats[rnd(sizeof(formats)/sizeof(formats[0]))];
   const unsigned tw=5+rnd(6),th=4+rnd(7),flags=rnd(64);const u32 valid=rnd(0xffffffffu);
   for(int wi=0;wi<2;wi++)
   {
    RefSource& source=s_w[wi].s[k];memset(static_cast<gs_tc_source*>(&source),0,sizeof(gs_tc_source));
    source.id=k;source.m_alive=GS_TC_SOURCE_ALIVE;source.m_base_block=bp;source.m_block_shift=15;
    source.m_TEX0.TBP0=bp;source.m_TEX0.TBW=bw;source.m_TEX0.PSM=psm;source.m_TEX0.TW=tw;source.m_TEX0.TH=th;
    source.m_valid_init=(flags&1)!=0;source.m_repeating=(flags&2)!=0;source.m_target=(flags&4)!=0;
    source.m_complete_layers=3;if(flags&8)source.m_from_hash_cache=reinterpret_cast<gs_tc_hash_entry*>(&s_w[wi].hash[k]);
    for(unsigned j=0;j<512;j++)source.m_valid[j]=valid^(j*0x10203u);
    const gs_offset off=gs_offset_make(&gs_psm[psm].info,bp,bw,psm);
    gs_offset_page_looper(&source.m_pages,&off,0,0,1<<tw,1<<th);
    gs_tc_source_map_add(&s_w[wi].map,&source);
   }
  }
  for(unsigned step=0;step<12;step++)
  {
   const u32 bp=step&1?rnd(1024)*32u:s_w[0].s[rnd(NS)].m_base_block;
   const u32 bw=1u<<rnd(5),psm=formats[rnd(sizeof(formats)/sizeof(formats[0]))],mask=rnd(3)==0?0xff000000u:0;
   const bool cpu=(rnd(2)!=0),partial=(rnd(2)!=0);const int preload=rnd(3);
   const int x=rnd(32),y=rnd(32),rect[4]={x,y,x+(int)rnd(257),y+(int)rnd(513)};
   for(int wi=0;wi<2;wi++)
   {
    env[wi].partial_off=partial;env[wi].preloading=preload;
    gs_tc_invalidate_write(&env[wi],bp,bw,psm,rect,cpu,nullptr,mask);
   }
   CHECK(s_w[0].log==s_w[1].log,"indexed/scalar callbacks and destruction order",trial);
   CHECK(s_w[0].map.count==s_w[1].map.count,"indexed/scalar survivor count",trial);
   for(unsigned k=0;k<s_w[0].map.count;k++)
    CHECK(static_cast<RefSource*>(s_w[0].map.surfaces[k])->id==static_cast<RefSource*>(s_w[1].map.surfaces[k])->id,"indexed/scalar dense order",trial);
   for(unsigned k=0;k<NS;k++)
   {
    const RefSource& a=s_w[0].s[k];const RefSource& b=s_w[1].s[k];
    CHECK(a.m_alive==b.m_alive && a.m_complete_layers==b.m_complete_layers,"indexed/scalar source lifetime and layers",trial);
    CHECK(!memcmp(a.m_valid,b.m_valid,sizeof(a.m_valid)),"indexed/scalar partial valid tiles",trial);
   }
   tests++;
  }
 }
 for(int wi=0;wi<2;wi++){gs_tc_source_map_remove_all(&s_w[wi].map,src_destroy);s_w[wi].rb.mem=nullptr;}
 printf("  expanded index/scalar differential: %u writes over 2500 multi-source worlds, exact callbacks, dense order and partial tiles\n",tests);
}
int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 40000;
	int i, hits[12] = {0};
	std::vector<long long> a, b;

	gs_util_init();
	for (int wi = 0; wi < 2; wi++)
	{
		s_w[wi].s = new RefSource[NS];
		gs_tc_source_map_init(&s_w[wi].map);
	}
	gs_tc_surface_offset_cache_init(&s_coffsets);
	gs_tc_surface_offset_cache_init(&s_ref.m_surface_offset_cache);
	env_init(&s_cenv, 0, s_clists);
	env_init(&s_ref.m_env, 1, s_ref.m_dst);
	s_ref.m_src.m = &s_w[1].map;
	s_ref.m_src.destroy = src_destroy;
	s_ref.m_rb = &s_w[1].rb;
	s_env.src = &s_w[0].map;
	s_env.src_destroy = src_destroy;
	s_env.drop_env = &s_cenv;
	s_env.park = &s_cpark;
	s_env.rb = &s_w[0].rb;
	s_env.offsets = &s_coffsets;
	s_env.update = c_update;

	for (i = 0; i < n; i++)
	{
		if (i % 8 == 0)
			make_world();
		s_w[0].log.clear();
		s_w[1].log.clear();
		s_w[0].calls = s_w[1].calls = 0;
		s_read_seed = rnd(1u << 30);
		g_ref_partial_off = s_env.partial_off = rnd(4) == 0;
		g_ref_downloads = s_env.downloads = rnd(6) != 0;
		g_ref_no_depth = s_env.no_depth = rnd(6) == 0;
		g_ref_preloading = s_env.preloading = (int)rnd(3);
		s_cenv.download = s_ref.m_env.download = rnd(2) != 0;

		const RefTarget& T = s_w[0].t[rnd(NT)];
		const u32 psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ24, PSMZ16, PSMT8, PSMT8H, PSMT4HL, PSMT4HH, PSMT4, PSMCT16S};
		const u32 psm = rnd(3) ? T.m_TEX0.PSM : psms[rnd(12)];
		/* (at the target, past or before it, or anywhere) */
		u32 bp = rnd(4) ? (T.m_TEX0.TBP0 + (rnd(3) ? 0 : 32 * rnd(4) + (rnd(4) ? 0 : rnd(32))) - (rnd(5) ? 0 : 32 * (1 + rnd(3)))) & 0x3fff
		                : rnd(0x4000);
		u32 bw = rnd(4) ? (T.m_TEX0.TBW ? T.m_TEX0.TBW : 1) : 1 + rnd(20);
		/* (a write half a wide buffer above a source, or at the top of
		 * memory, for the half-down sources) */
		const int half = (int)rnd(8);
		if (half < 2)
		{
			bw = 15 + rnd(3);
			const u32 hbw = GSOffset(gs_psm[psm].info, 0, bw, psm).bw();
			bp = half ? (s_w[0].s[rnd(NS)].m_TEX0.TBP0 - hbw * 0x10) & 0x3fff : 0x3f00 + rnd(256);
		}
		const gs_int2 pg = gs_psm[psm].pgs;
		int r[4];
		const int shape = (int)rnd(12);
		if (shape == 0)
		{
			/* (all of the target) */
			r[0] = r[1] = 0;
			r[2] = T.m_unscaled_size.x;
			r[3] = T.m_unscaled_size.y;
		}
		else if (shape == 1)
		{
			/* (nothing, or ends before its start: whole pages of nothing) */
			r[0] = rnd(2) ? 0 : (int)rnd(40);
			r[1] = rnd(2) ? 0 : (int)rnd(40);
			r[2] = r[3] = 0;
		}
		else if (shape < 7)
		{
			/* (whole pages) */
			r[0] = pg.x * (int)rnd(3);
			r[1] = pg.y * (int)rnd(4);
			r[2] = r[0] + pg.x * (1 + (int)rnd(4));
			r[3] = r[1] + pg.y * (1 + (int)rnd(5));
		}
		else
		{
			r[0] = (int)rnd(200);
			r[1] = (int)rnd(200);
			r[2] = r[0] + (rnd(10) ? 1 + (int)rnd(300) : 0);
			r[3] = r[1] + (rnd(10) ? 1 + (int)rnd(300) : 0);
		}
		const GSVector4i rv(r[0], r[1], r[2], r[3]);
		const GSOffset off(gs_psm[psm].info, bp, bw, psm);
		/* (the width the cache passes: the offset's, whole pages of the format) */
		const u32 obw = off.bw();

		if (rnd(2))
		{
			const bool target = rnd(3) != 0;
			const int kk = (int)rnd(NT);
			const bool with_keep = rnd(4) == 0;
			const u32 masks[] = {0, 0xFF000000u, 0x0F000000u, 0xF0000000u, 0x00FFFFFFu, 0xFFFFFFFFu, 0x80000000u, 0x7F000000u, 0x00FFFFFEu};
			const u32 fbmsk = masks[rnd(9)];
			gs_tc_invalidate_write(&s_env, bp, obw, psm, r, target, with_keep ? &s_w[0].t[kk] : nullptr, fbmsk);
			s_ref.InvalidateVideoMem(off, rv, target, with_keep ? &s_w[1].t[kk] : nullptr, fbmsk);
			hits[target ? 0 : 1]++;
		}
		else
		{
			const bool full_flush = rnd(5) == 0;
			gs_tc_read_batch bc, br;
			memset(&bc, 0, sizeof(bc));
			memset(&br, 0, sizeof(br));
			gs_tc_invalidate_reads(&s_env, bp, obw, psm, r, full_flush, &bc);
			s_ref.InvalidateLocalMemReads(off, rv, full_flush, &br);
			hits[2]++;
		}
		CHECK(s_w[0].log == s_w[1].log, "what each did", i);
		if (getenv("DUMP") && s_w[0].log != s_w[1].log && s_fails < 3)
			for (int wi = 0; wi < 2; wi++, printf("\n"))
				for (size_t j = 0; j < s_w[wi].log.size(); j++)
					printf("%lld%s", s_w[wi].log[j], j % 5 == 4 ? " | " : ",");
		state(a, 0);
		state(b, 1);
		CHECK(a == b, "the targets, lists, park, sources and their tiles", i);
		if (getenv("DUMP") && a != b && s_fails < 4)
		{
			size_t j = 0;
			while (j < a.size() && j < b.size() && a[j] == b[j])
				j++;
			printf("bp %x bw %u psm %x r %d %d %d %d logs:", bp, bw, psm, r[0], r[1], r[2], r[3]);
			for (size_t k = 0; k < s_w[0].log.size(); k++)
				printf("%lld%s", s_w[0].log[k], k % 5 == 4 ? " | " : ",");
			printf("\nat %zu of %zu/%zu:", j, a.size(), b.size());
			for (size_t k = j > 4 ? j - 4 : 0; k < j + 6 && k < a.size() && k < b.size(); k++)
				printf(" %lld/%lld", a[k], b[k]);
			printf("\n");
		}
		for (const long long* p = s_w[0].log.data(); p < s_w[0].log.data() + s_w[0].log.size(); p += 5)
		{
			if (*p == 1)
				hits[3]++;
			else if (*p == 2)
				hits[4]++;
			else if (*p == 4)
				hits[5]++;
			else if (*p == 9)
				hits[6]++;
			else if (*p == 8)
				hits[7]++;
		}
	}
	CHECK(hits[3] > n / 20 && hits[4] > n / 100 && hits[5] > n / 400 && hits[6] > n / 50 && hits[7] > n / 400, "(the cases reach every path)", 0);
	printf("  %d cases: %d draws' writes, %d uploads, %d reads; %d sources gone, %d targets gone, %d updates, %d reads queued, "
		"%d hash entries given back\n", n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6], hits[7]);
	gs_tc_source_map_remove_all(&s_w[0].map,src_destroy);
	CHECK(gs_tc_source_map_init_physical(&s_w[0].map),"physical index init",0);
	expanded_pages();
	expanded_cpu_pages();
	expanded_differential();
	for (int wi = 0; wi < 2; wi++)
	{
		gs_tc_source_map_free(&s_w[wi].map);
		delete &s_w[wi].map;
		delete[] s_w[wi].s;
	}
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
