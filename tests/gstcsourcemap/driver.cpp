/* GSTCSourceMap.c held to the C++ it replaced (reference.cpp): random
 * sources over random pages added, taken out (some already destroyed,
 * some with a stale index), their textures swapped and all of them
 * dropped, in two worlds, the C map in one and the C++ in the other. The
 * flat lists, every page's list in order, each source's indices into
 * them, and what was destroyed and given back are compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "reference.h"
#include "GS/Renderers/HW/GSTCSourceMap.h"
#include "GS/GSPsm.h"
#include "GS/GSUtil.h"

/* GSTCSurface.c's, which these do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }

static int s_fails;
static unsigned long long s_rng = 17;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NS 600
static RefSource s_src[2][NS];
static int s_state[NS]; /* 0 free, 1 listed, 2 destroyed while listed */
static std::vector<int> s_log[2];
static unsigned char s_tex[2][8];
static unsigned char s_hash[2][NS];

void RefDestroy(RefSource* s)
{
	s_log[1].push_back(1000 + s->id);
	s->m_alive = 0;
}
void RefHashRelease(gs_tc_hash_entry* e)
{
	s_log[1].push_back(2000 + (int)(reinterpret_cast<unsigned char*>(e) - s_hash[1]));
}
static void c_destroy(gs_tc_source* s)
{
	s_log[0].push_back(1000 + static_cast<RefSource*>(s)->id);
	s->m_alive = 0;
}
extern "C" void gs_tc_hash_release(gs_tc_hash_entry* e)
{
	s_log[0].push_back(2000 + (int)(reinterpret_cast<unsigned char*>(e) - s_hash[0]));
}

static void make_source(int k)
{
	static const u32 psms[] = {PSMCT32, PSMCT16, PSMT8, PSMT4, PSMZ32};
	const u32 psm = psms[rnd(5)];
	const u32 bp = rnd(16384), bw = 1 + rnd(rnd(8) ? 10 : 40);
	const int x = (int)rnd(512), y = (int)rnd(512);
	const int w = 1 + (int)rnd(rnd(6) ? 128 : 2048), h = 1 + (int)rnd(rnd(6) ? 128 : 2048);
	const gs_offset off = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	const bool hashed = rnd(4) == 0;
	const int tex = (int)rnd(8);
	const u32 tw = rnd(12), th = rnd(12);
	const int age = rnd(3) ? (int)rnd(4) : (int)rnd(40);
	for (int wi = 0; wi < 2; wi++)
	{
		RefSource& s = s_src[wi][k];
		memset(static_cast<gs_tc_source*>(&s), 0, sizeof(gs_tc_source));
		s.id = k;
		s.m_alive = GS_TC_SOURCE_ALIVE;
		gs_offset_page_looper(&s.m_pages, &off, x, y, x + w, y + h);
		s.m_from_hash_cache = hashed ? reinterpret_cast<gs_tc_hash_entry*>(&s_hash[wi][k]) : nullptr;
		s.m_texture = reinterpret_cast<GS_TC_TEX*>(&s_tex[wi][tex]);
		s.m_surface_index = rnd(4) ? 0 : rnd(500);
		s.m_TEX0.TW = tw;
		s.m_TEX0.TH = th;
		s.m_age = age;
	}
}

static int tex_of(const void* t, int wi) { return t ? (int)(static_cast<const unsigned char*>(t) - s_tex[wi]) : -1; }

static bool same(const gs_tc_source_map& c, RefSourceMap& r)
{
	if (c.count != r.m_surfaces_count)
		return printf("count %u %u\n", c.count, r.m_surfaces_count), false;
	for (u32 i = 0; i < c.count; i++)
		if (static_cast<RefSource*>(c.surfaces[i])->id != r.m_surfaces[i]->id)
			return false;
	for (u32 p = 0; p < GS_MAX_PAGES; p++)
	{
		const gs_fast_list* a = &c.map[p];
		gs_fast_list* b = r.m_map[p].C();
		u16 i = gs_fast_list_first(a), j = gs_fast_list_first(b);
		for (; i && j; i = gs_fast_list_next(a, i), j = gs_fast_list_next(b, j))
			if (i != j || (*static_cast<RefSource* const*>(gs_fast_list_data(a, i)))->id
				!= (*static_cast<RefSource* const*>(gs_fast_list_data(b, j)))->id)
				return false;
		if (i || j)
			return printf("page %u tail %u %u\n", p, i, j), false;
	}
	for (int k = 0; k < NS; k++)
	{
		const RefSource& a = s_src[0][k];
		const RefSource& b = s_src[1][k];
		if (a.m_surface_index != b.m_surface_index || a.m_alive != b.m_alive || memcmp(a.m_erase_it, b.m_erase_it, sizeof(a.m_erase_it))
			|| tex_of(a.m_texture, 0) != tex_of(b.m_texture, 1))
			return printf("src %d: idx %u %u alive %x %x tex %d %d erase %d\n", k, a.m_surface_index, b.m_surface_index, a.m_alive, b.m_alive,
				tex_of(a.m_texture, 0), tex_of(b.m_texture, 1), memcmp(a.m_erase_it, b.m_erase_it, sizeof(a.m_erase_it))), false;
	}
	return s_log[0] == s_log[1];
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 40000;
	static gs_tc_source_map cm;
	static RefSourceMap rm;
	int i, hits[6] = {0, 0, 0, 0, 0, 0};

	gs_util_init();
	gs_tc_source_map_init(&cm);
	for (i = 0; i < n; i++)
	{
		const unsigned op = rnd(20);
		int k = (int)rnd(NS);
		if (op < 9)
		{
			/* a free one added, if the pool has room */
			if (s_state[k] != 0 || cm.count >= GS_TC_SOURCE_MAP_MAX)
				continue;
			make_source(k);
			gs_tc_source_map_add(&cm, &s_src[0][k]);
			rm.Add(&s_src[1][k], GIFRegTEX0{});
			s_state[k] = 1;
			hits[0]++;
		}
		else if (op < 15)
		{
			/* a listed one taken out; now and then one destroyed already */
			if (s_state[k] != 1)
				continue;
			if (rnd(10) == 0)
			{
				s_src[0][k].m_alive = s_src[1][k].m_alive = 0;
				s_state[k] = 2;
				hits[1]++;
			}
			else
				s_state[k] = 0;
			gs_tc_source_map_remove_at(&cm, &s_src[0][k], c_destroy);
			rm.RemoveAt(&s_src[1][k]);
			hits[2]++;
		}
		else if (op < 17)
		{
			/* unlisted only (its pages kept), or one not listed at all */
			if (s_state[k] == 1)
				s_state[k] = 2;
			gs_tc_source_map_unlist(&cm, &s_src[0][k]);
			rm.Unlist(&s_src[1][k]);
			hits[3]++;
		}
		else if (op == 17 && rnd(3) == 0)
		{
			/* a frame on, the old ones going; or the oldest past a count */
			if (rnd(2))
			{
				const int pre = (int)rnd(3);
				gs_tc_source_map_age(&cm, pre, c_destroy);
				rm.Age(pre);
			}
			else
			{
				/* (now and then just short of them all: the oldest age alone goes) */
				const u32 keep = rnd(3) == 0 && cm.count > 24 ? cm.count - 1 - rnd(20) : rnd(2) ? 192 : rnd(64);
				gs_tc_source_map_trim(&cm, keep, c_destroy);
				rm.Trim(keep);
			}
			for (int j = 0; j < NS; j++)
				if (s_state[j] == 1 && s_src[0][j].m_alive != GS_TC_SOURCE_ALIVE)
					s_state[j] = 0;
			hits[5]++;
		}
		else if (op < 19)
		{
			const int a = (int)rnd(8), b = (int)rnd(8);
			gs_tc_source_map_swap_texture(&cm, reinterpret_cast<GS_TC_TEX*>(&s_tex[0][a]), reinterpret_cast<GS_TC_TEX*>(&s_tex[0][b]));
			rm.SwapTexture(reinterpret_cast<GSTexture*>(&s_tex[1][a]), reinterpret_cast<GSTexture*>(&s_tex[1][b]));
		}
		else if (rnd(40) == 0)
		{
			gs_tc_source_map_remove_all(&cm, c_destroy);
			rm.RemoveAll();
			memset(s_state, 0, sizeof(s_state));
			hits[4]++;
		}
		CHECK(same(cm, rm), "the lists, indices and what was let go", i);
		s_log[0].clear();
		s_log[1].clear();
		/* (a ghost's pages stay listed until all go: none made again) */
	}
	gs_tc_source_map_free(&cm);
	CHECK(hits[0] > n / 10 && hits[1] > n / 500 && hits[2] > n / 40 && hits[3] > n / 50 && hits[4] > 2 && hits[5] > n / 100, "(the cases reach every path)", 0);
	printf("  %d cases: %d added, %d taken out (%d destroyed before), %d unlisted, %d dropped all, %d aged or trimmed\n", n, hits[0],
		hits[2], hits[1], hits[3], hits[4], hits[5]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
