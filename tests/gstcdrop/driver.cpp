/* GSTCDrop.c held to the C++ it replaced (reference.cpp): random targets
 * in the cache's lists parked, dropped in batches, read back whole,
 * flushed by range and retired by writes, in two worlds, the C in one
 * and the C++ in the other. Every readback queued (target, rect and
 * channels), store, destruction and source invalidation in order, the
 * parked list, the drop's page stamps and the targets left (their dirty
 * rects and alpha) are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCDrop.h"

bool g_ref_download;

static int s_fails;
static unsigned long long s_rng = 25;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 48
static RefTarget s_t[2][NT];
static int s_state[NT]; /* 0 gone, 1 listed, 2 parked */
static RefTC s_ref;
static FastList<RefTarget*> s_clists[2];
static int s_c_read_draw[4][GS_MAX_PAGES];
static gs_tc_drop s_cdrop;
static gs_tc_park s_cpark;
static std::vector<int> s_log[2];
/* a texture each, the bytes it holds counted in the world's memory */
struct Tex
{
	gs_texture base;
};
static Tex s_tex[2][NT];
static u64 s_cmem;
static int s_warn_c, s_warn_r;
static int s_warn_world;
static void warn_any(enum retro_log_level, const char*, ...) { if (s_warn_world) s_warn_r++; else s_warn_c++; }
retro_log_printf_t log_cb = warn_any;
static u64 bytes_of(const RefTarget* t)
{
	const gs_texture* const x = reinterpret_cast<const gs_texture*>(t->m_texture);
	return x ? (u64)(u32)(x->m_size.x * x->m_size.y * 4) : 0;
}

static void log2(int w, int a, int b = 0, int c = 0, int d = 0, int e = 0, int f = 0)
{
	const int v[6] = {a, b, c, d, e, f};
	s_log[w].insert(s_log[w].end(), v, v + 6);
}
void RefReadInit() { log2(1, 1); }
void RefReadQueue(RefTarget* t, const GSVector4i& r, u32 channels) { log2(1, 2, t->id, r.x, r.y, r.z * 64 + r.w, (int)channels); }
void RefReadStore() { log2(1, 3); }
void RefDestroy(RefTarget* t) { log2(1, 4, t->id); s_state[t->id] = 0; s_ref.m_target_memory_usage -= bytes_of(t); }
void RefInvalidate(RefTarget* t) { log2(1, 5, t->id); }
static void c_read_init(void*, void*) { log2(0, 1); }
static void c_read_queue(void*, void*, gs_tc_target* t, const int r[4], u32 channels)
{
	log2(0, 2, static_cast<RefTarget*>(t)->id, r[0], r[1], r[2] * 64 + r[3], (int)channels);
}
static void c_read_store(void*, void*) { log2(0, 3); }
static void c_destroy(void*, gs_tc_target* t) { log2(0, 4, static_cast<RefTarget*>(t)->id); s_cmem -= bytes_of(static_cast<RefTarget*>(t)); }
extern "C" void gs_tc_invalidate_sources_from_target(const gs_tc_target* t) { log2(0, 5, static_cast<const RefTarget*>(t)->id); }
/* GSTCSurface.c's, which these do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }

static gs_tc_drop_env s_env;

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMZ32, PSMZ24, PSMZ16};

static void make_world()
{
	const u32 base = rnd(256) << 5;
	for (int wi = 0; wi < 2; wi++)
	{
		s_clists[0].clear();
		s_clists[1].clear();
		s_ref.m_dst[0].clear();
		s_ref.m_dst[1].clear();
	}
	s_ref.m_parked_count = 0;
	s_cpark.count = 0;
	s_cmem = s_ref.m_target_memory_usage = 0;
	for (int c = 0; c < 4; c++)
		for (u32 p = 0; p < GS_MAX_PAGES; p++)
			s_ref.m_page_read_draw[c][p] = s_c_read_draw[c][p] = rnd(4) ? -1 : (int)rnd(40);
	for (int k = 0; k < NT; k++)
	{
		unsigned s[24];
		for (int j = 0; j < 24; j++)
			s[j] = rnd(1u << 30);
		const u32 psm = s_psms[s[0] % 7];
		for (int wi = 0; wi < 2; wi++)
		{
			RefTarget& t = s_t[wi][k];
			/* (all cleared but the dirty list's storage) */
			const gs_dirty_rect_list keep = t.m_dirty;
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			memcpy(static_cast<gs_dirty_rect_list*>(&t.m_dirty), &keep, sizeof(keep));
			t.m_dirty.clear();
			t.id = k;
			t.m_type = psm >= PSMZ32 ? 1 : 0;
			t.m_TEX0.PSM = psm;
			t.m_TEX0.TBP0 = (base + (s[1] % 24) * 32 + (s[1] % 7 == 0 ? s[2] % 32 : 0)) & 0x3fff;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.TBW = 1 + s[3] % 10;
			/* (now and then one of more pages than a read takes) */
			t.m_unscaled_size.x = s[4] % 9 == 0 ? 1024 * (1 + (int)(s[4] % 2)) : 64 * (1 + (int)(s[4] % 10));
			t.m_unscaled_size.y = s[4] % 9 == 0 ? 1024 : 32 * (1 + (int)(s[5] % 14));
			t.m_valid = s[6] % 3 ? GSVector4i(0, 0, t.m_unscaled_size.x, t.m_unscaled_size.y)
			                     : GSVector4i((int)(s[7] % 64), (int)(s[7] >> 8) % 64, (int)(s[8] % 700), (int)(s[8] >> 10) % 500);
			t.m_drawn_since_read = s[9] % 4 ? t.m_valid : GSVector4i((int)(s[10] % 128), (int)(s[10] >> 8) % 128, (int)(s[11] % 640), (int)(s[11] >> 10) % 448);
			t.m_end_block = gs_psm_end_block(t.m_TEX0.TBP0, t.m_TEX0.TBW, psm, t.m_unscaled_size.x, t.m_unscaled_size.y);
			t.m_last_draw = (int)(s[12] % 40);
			t.m_age = (int)(s[13] % 3);
			t.m_was_dst_matched = s[13] % 5 == 0;
			t.m_valid_alpha_low = s[14] % 2;
			t.m_valid_alpha_high = s[14] % 3 == 0;
			t.m_valid_rgb = s[14] % 4 != 0;
			memset(&s_tex[wi][k], 0, sizeof(Tex));
			s_tex[wi][k].base.m_size.x = t.m_unscaled_size.x;
			s_tex[wi][k].base.m_size.y = t.m_unscaled_size.y;
			s_tex[wi][k].base.m_format = static_cast<decltype(s_tex[wi][k].base.m_format)>(GS_TEX_COLOR);
			t.m_texture = s[15] % 20 ? reinterpret_cast<GS_TC_TEX*>(&s_tex[wi][k].base) : nullptr;
			for (int n = (int)(s[16] % 4) - 1; n >= 0; n--)
			{
				GSDirtyRect dr;
				memset(&dr, 0, sizeof(dr));
				if (s[17] % 3 == 0 && n == 0)
					dr.r = t.m_valid;
				else
				{
					dr.r = GSVector4i((int)((s[18] >> n) % 400), (int)((s[19] >> n) % 300), 0, 0);
					dr.r.z = dr.r.x + 8 + (int)((s[20] >> n) % 300);
					dr.r.w = dr.r.y + 8 + (int)((s[21] >> n) % 200);
				}
				dr.psm = psm;
				dr.bw = t.m_TEX0.TBW;
				dr.rgba._u32 = s[22] % 3 ? 0xfu : 1u + (s[22] >> 4) % 15;
				gs_dirty_rect_list_push(&t.m_dirty, &dr);
			}
		}
		s_clists[s_t[0][k].m_type].InsertFront(&s_t[0][k]);
		s_cmem += bytes_of(&s_t[0][k]);
		s_ref.m_target_memory_usage += bytes_of(&s_t[1][k]);
		s_ref.m_dst[s_t[1][k].m_type].InsertFront(&s_t[1][k]);
		s_state[k] = 1;
	}
}

/* Out of the world's lists, as the cache takes a target out */
static void unlist(int k)
{
	for (int wi = 0; wi < 2; wi++)
	{
		FastList<RefTarget*>& l = wi ? s_ref.m_dst[s_t[1][k].m_type] : s_clists[s_t[0][k].m_type];
		for (auto it = l.begin(); it != l.end(); ++it)
			if (*it == &s_t[wi][k])
			{
				l.erase(it);
				break;
			}
	}
}

static bool same_state()
{
	if (s_log[0] != s_log[1] || s_cpark.count != s_ref.m_parked_count || memcmp(s_cdrop.page_draw, s_ref.m_drop.page_draw, sizeof(s_cdrop.page_draw)))
		return false;
	for (u32 i = 0; i < s_cpark.count; i++)
		if (static_cast<RefTarget*>(s_cpark.target[i])->id != s_ref.m_parked[i]->id)
			return false;
	for (int k = 0; k < NT; k++)
	{
		const RefTarget& a = s_t[0][k];
		const RefTarget& b = s_t[1][k];
		if (a.m_age != b.m_age || a.m_valid_alpha_low != b.m_valid_alpha_low || a.m_valid_alpha_high != b.m_valid_alpha_high || a.m_dirty.count != b.m_dirty.count)
			return false;
		for (size_t n = 0; n < a.m_dirty.count; n++)
			if (!a.m_dirty.items[n].r.eq(b.m_dirty.items[n].r) || a.m_dirty.items[n].rgba._u32 != b.m_dirty.items[n].rgba._u32
				|| a.m_dirty.items[n].psm != b.m_dirty.items[n].psm || a.m_dirty.items[n].bw != b.m_dirty.items[n].bw)
				return false;
	}
	return true;
}

/* Bank identity survives retirement even when TEX0 is identical. */
static gs_tc_target s_eight_target[2];
static gs_tc_drop s_eight_drop;
static int s_eight_low[4][GS_MAX_PAGES], s_eight_high[4][GS_MAX_PAGES];
static u32 s_eight_channels[2];
static void eight_read_init(void* ctx, void* reads) { (void)ctx; (void)reads; }
static void eight_read_queue(void* ctx, void* reads, gs_tc_target* t, const int r[4], u32 channels)
{ (void)ctx; (void)reads; (void)r; s_eight_channels[t->m_base_block >> 14] = channels; }
static void check_eight_drops(void)
{
 gs_tc_drop_env e;
 gs_fast_list list[2];
 static gs_texture texture;
 unsigned i;
 memset(&e,0,sizeof(e));memset(&s_eight_drop,0,sizeof(s_eight_drop));
 memset(s_eight_target,0,sizeof(s_eight_target));
 memset(s_eight_low,0xff,sizeof(s_eight_low));memset(s_eight_high,0xff,sizeof(s_eight_high));
 memset(s_eight_channels,0,sizeof(s_eight_channels));
 for(i=0;i<2;i++)
 {
  gs_tc_target* t=&s_eight_target[i];
  gs_fast_list_init(&list[i],sizeof(t));
  t->m_TEX0.TBW=1;t->m_TEX0.PSM=PSMCT32;t->m_base_block=i*16384u;t->m_block_shift=15;t->m_end_block=t->m_base_block+31u;
  t->m_valid_rgb=t->m_valid_alpha_low=t->m_valid_alpha_high=true;
  t->m_last_draw=i?10:20;t->m_texture=(GSTexture*)(void*)&texture;
  t->m_valid.x=0;t->m_valid.y=0;t->m_valid.z=64;t->m_valid.w=32;t->m_drawn_since_read=t->m_valid;
 }
 for(i=0;i<2;i++){gs_tc_target* t=&s_eight_target[i];CHECK(gs_fast_list_insert_front(&list[0],&t),"eight-MiB target list",i);}
 e.lists[0]=&list[0];e.lists[1]=&list[1];e.page_read_draw=s_eight_low;e.upper_page_read_draw=s_eight_high;
 e.download=true;e.read_init=eight_read_init;e.read_queue=eight_read_queue;
 s_eight_high[0][0]=30;
 CHECK(gs_tc_drop_begin(&s_eight_drop,&e)!=NULL,"eight-MiB drop begins",0);
 gs_tc_drop_queue(&s_eight_drop,&s_eight_target[0],&e);
 gs_tc_drop_queue(&s_eight_drop,&s_eight_target[1],&e);
 CHECK(s_eight_channels[0]==15,"lower target keeps every channel",0);
 CHECK(s_eight_channels[1]==14,"upper target excludes only its newer read channel",0);
 CHECK(s_eight_drop.page_draw[1][0]==20,"lower draw stamp independent",0);
 CHECK(s_eight_drop.upper_page_draw[1][0]==10,"upper draw stamp independent",0);
 gs_tc_drop_end(&s_eight_drop);
 for(i=0;i<2;i++)gs_fast_list_clear(&list[i]);
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 60000;
	int i, hits[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

	gs_util_init();
	s_env.ctx = nullptr;
	s_env.lists[0] = s_clists[0].C();
	s_env.lists[1] = s_clists[1].C();
	s_env.page_read_draw = s_c_read_draw;
	s_env.reads = nullptr;
	s_env.read_init = c_read_init;
	s_env.read_queue = c_read_queue;
	s_env.read_store = c_read_store;
	s_env.destroy = c_destroy;
	s_env.memory = &s_cmem;

	for (i = 0; i < n; i++)
	{
		if (i % 40 == 0)
			make_world();
		g_ref_download = s_env.download = rnd(8) != 0;
		const int k = (int)rnd(NT);
		const unsigned op = rnd(16);
		if (op < 5)
		{
			/* a listed one parked */
			if (s_state[k] != 1)
				continue;
			unlist(k);
			gs_tc_park_target(&s_cpark, &s_cdrop, &s_t[0][k], &s_env);
			s_ref.ParkTarget(&s_t[1][k]);
			s_state[k] = 2;
			hits[0]++;
		}
		else if (op < 8)
		{
			/* the parked over a range written back (or all of them) */
			const u32 bp = s_t[0][k].m_TEX0.TBP0 + rnd(64) - 32, end = rnd(6) == 0 ? 0xFFFFFFFFu : bp + rnd(900);
			gs_tc_park_flush(&s_cpark, &s_cdrop, bp, end, &s_env);
			s_ref.FlushParked(bp, end);
			hits[1]++;
		}
		else if (op < 10)
		{
			/* a write over parked pages */
			/* (formats too that share no bits with some targets') */
			static const u32 wpsms[] = {PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ16, PSMT8H, PSMT4HL, PSMT4HH};
			const u32 psm = wpsms[rnd(8)], bp = s_t[0][k].m_TEX0.TBP0 + (rnd(3) ? 0 : rnd(128)), bw = 1 + rnd(10);
			const gs_offset o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
			const GSOffset off(o);
			const GSVector4i r((int)rnd(300), (int)rnd(200), 0, 0);
			const GSVector4i rr(r.x, r.y, r.x + 1 + (int)rnd(500), r.y + 1 + (int)rnd(400));
			gs_tc_park_retire(&s_cpark, off.bp(), off.bw(), off.psm(), rr.v, &s_env);
			s_ref.RetireParked(off, rr);
			hits[2]++;
		}
		else if (op < 12)
		{
			/* a few listed ones dropped in a batch (past its size at times) */
			gs_tc_drop* const d = gs_tc_drop_begin(&s_cdrop, &s_env);
			RefTC::DropBatch* const rd = s_ref.DropBegin();
			CHECK(!d == !rd, "a batch begun", i);
			/* (now and then every listed one: more than a batch holds) */
			const int many = rnd(6) == 0 ? NT : 1 + (int)rnd(5);
			for (int j = 0; j < many && d && rd; j++)
			{
				const int kk = many == NT ? j : (int)rnd(NT);
				if (s_state[kk] != 1)
					continue;
				unlist(kk);
				gs_tc_drop_target(d, &s_t[0][kk], &s_env);
				s_ref.DropTarget(rd, &s_t[1][kk]);
				s_state[kk] = 3;
			}
			if (d && rd)
			{
				gs_tc_drop_flush(d, &s_env);
				s_ref.DropFlush(rd);
				gs_tc_drop_end(d);
				s_ref.DropEnd(rd);
			}
			hits[3]++;
		}
		else if (op < 13)
		{
			/* everything listed read back, the targets kept */
			gs_tc_drop* const d = gs_tc_drop_begin(&s_cdrop, &s_env);
			RefTC::DropBatch* const rd = s_ref.DropBegin();
			if (d && rd)
			{
				for (int type = 0; type < 2; type++)
				{
					for (RefTarget* t : s_clists[type])
						gs_tc_drop_queue(d, t, &s_env);
					for (RefTarget* t : s_ref.m_dst[type])
						s_ref.DropQueue(rd, t);
				}
				c_read_store(nullptr, nullptr);
				RefReadStore();
				gs_tc_drop_end(d);
				s_ref.DropEnd(rd);
			}
			hits[4]++;
		}
		else if (op == 13 && rnd(3) == 0)
		{
			/* a park with the parked list full: dropped now, or destroyed
			 * when a drop is open already */
			/* (the two lists alike, or one has gone wrong already) */
			if (s_state[k] != 1 || s_cpark.count == 0 || s_cpark.count != s_ref.m_parked_count)
				continue;
			while (s_cpark.count < GS_TC_PARK_MAX)
			{
				s_cpark.target[s_cpark.count] = s_cpark.target[s_cpark.count - 1];
				s_ref.m_parked[s_ref.m_parked_count] = s_ref.m_parked[s_ref.m_parked_count - 1];
				s_cpark.count++;
				s_ref.m_parked_count++;
			}
			unlist(k);
			const bool open = rnd(2) != 0;
			gs_tc_drop* const d = open ? gs_tc_drop_begin(&s_cdrop, &s_env) : nullptr;
			RefTC::DropBatch* const rd = open ? s_ref.DropBegin() : nullptr;
			gs_tc_park_target(&s_cpark, &s_cdrop, &s_t[0][k], &s_env);
			s_ref.ParkTarget(&s_t[1][k]);
			if (d)
				gs_tc_drop_end(d);
			if (rd)
				s_ref.DropEnd(rd);
			s_state[k] = 3;
			/* (the copies made to fill it go, not destroyed twice) */
			s_cpark.count = s_ref.m_parked_count = 0;
			hits[5]++;
		}
		else if (op < 14)
		{
			/* a drop inside a drop is refused */
			gs_tc_drop* const d = gs_tc_drop_begin(&s_cdrop, &s_env);
			RefTC::DropBatch* const rd = s_ref.DropBegin();
			CHECK(!gs_tc_drop_begin(&s_cdrop, &s_env) && !s_ref.DropBegin(), "a second batch refused", i);
			if (d)
				gs_tc_drop_end(d);
			if (rd)
				s_ref.DropEnd(rd);
			hits[5]++;
		}
		else if (op < 15)
		{
			const u32 mask = rnd(2) ? 0xfu : rnd(16);
			const bool a = rnd(2) ? gs_tc_full_rect_dirty_mask(&s_t[0][k], mask) : gs_tc_full_rect_dirty(&s_t[0][k]);
			const bool b = (s_rng & 1) ? RefTC::FullRectDirty(&s_t[1][k], mask) : RefTC::FullRectDirty(&s_t[1][k]);
			(void)a;
			(void)b;
			/* (the same question both ways: asked again to compare) */
			CHECK(gs_tc_full_rect_dirty_mask(&s_t[0][k], mask) == RefTC::FullRectDirty(&s_t[1][k], mask), "every block dirty", i);
			hits[6] += gs_tc_full_rect_dirty_mask(&s_t[0][k], mask);
		}
		else if (rnd(2))
		{
			/* a frame on (the ages up to past the limit now and then), or
			 * the budget held to */
			if (rnd(2))
			{
				const int max_age = rnd(3) ? 2 : 60;
				gs_tc_age_targets(&s_cpark, &s_cdrop, max_age, &s_env);
				s_ref.AgeTargets(max_age);
				hits[9]++;
			}
			else
			{
				const u64 budget = rnd(4) ? s_cmem - (s_cmem >> (1 + rnd(4))) : s_cmem + rnd(1000);
				static u64 wc, wr;
				s_warn_world = 0;
				gs_tc_enforce_budget(&s_cpark, &s_cdrop, budget, &wc, &s_env);
				s_warn_world = 1;
				s_ref.EnforceTargetBudget(budget);
				CHECK(wc == s_ref.m_budget_warned_mb && s_warn_c == s_warn_r, "the budget warned", i);
				wr = s_ref.m_budget_warned_mb;
				(void)wr;
				hits[8]++;
			}
		}
		else if (rnd(10) == 0)
		{
			gs_tc_park_delete(&s_cpark, &s_env);
			s_ref.DeleteParked();
			hits[7]++;
		}
		CHECK(same_state(), "the readbacks, destruction, parked list and targets", i);
		CHECK(s_cmem == s_ref.m_target_memory_usage, "the target memory", i);
		/* (where each target is now: aging and the budget move them) */
		for (int kk = 0; kk < NT; kk++)
			if (s_state[kk] != 3)
				s_state[kk] = 0;
		for (int type = 0; type < 2; type++)
			for (RefTarget* t : s_clists[type])
				s_state[t->id] = 1;
		for (u32 j = 0; j < s_cpark.count; j++)
			s_state[static_cast<RefTarget*>(s_cpark.target[j])->id] = 2;
		for (int kk = 0; kk < NT; kk++)
			if (s_state[kk] == 3)
				s_state[kk] = 0;
		s_log[0].clear();
		s_log[1].clear();
	}
	CHECK(hits[0] > n / 20 && hits[1] > n / 20 && hits[2] > n / 20 && hits[3] > n / 20 && hits[6] > n / 400 && hits[7] > 20 && hits[8] > n / 100 && hits[9] > n / 100,
		"(the cases reach every path)", 0);
	printf("  %d cases: %d parked, %d flushed, %d retiring writes, %d drop batches, %d readbacks of all, %d all dirty, %d all deleted, "
		"%d budgets, %d frames aged\n", n, hits[0], hits[1], hits[2], hits[3], hits[4], hits[6], hits[7], hits[8], hits[9]);
	check_eight_drops();
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
