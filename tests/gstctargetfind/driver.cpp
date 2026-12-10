/* GSTCTargetFind.c held to the C++ it replaced (reference.cpp): random
 * render targets and depth buffers in two lists, the same in two worlds,
 * every query asked of both, the C in one and the C++ in the other, and
 * what each found and the lists' order left compared. */
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "reference.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"

/* GSTCSurface.c's, which these do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }

static int s_fails;
static unsigned long long s_rng = 21;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

#define NT 12
static RefTarget s_t[2][NT];
static RefTC s_tc[2];
static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMZ32, PSMZ24, PSMZ16, PSMZ16S};

static u32 near_bp(u32 base) { return rnd(3) ? (base + rnd(400)) & 0x3fff : rnd(16384); }

static void make_targets()
{
	const u32 base = rnd(16384);
	for (int wi = 0; wi < 2; wi++)
	{
		s_tc[wi].m_dst[0].clear();
		s_tc[wi].m_dst[1].clear();
	}
	for (int k = 0; k < NT; k++)
	{
		const u32 psm = s_psms[rnd(9)];
		const int type = psm >= PSMZ32 ? 1 : 0;
		const u32 bp = near_bp(base), bw = rnd(4);
		const u32 end = rnd(5) ? (bp + rnd(800)) & 0x3fff : rnd(16384);
		const bool la = rnd(2), ha = rnd(3) == 0;
		for (int wi = 0; wi < 2; wi++)
		{
			RefTarget& t = s_t[wi][k];
			memset(static_cast<gs_tc_target*>(&t), 0, sizeof(gs_tc_target));
			t.id = k;
			t.m_type = type;
			t.m_TEX0.PSM = psm;
			t.m_TEX0.TBP0 = bp;
			t.m_base_block = t.m_TEX0.TBP0;
			t.m_block_shift = 14;
			t.m_TEX0.TBW = bw;
			t.m_end_block = end;
			t.m_valid_alpha_low = la;
			t.m_valid_alpha_high = ha;
			s_tc[wi].m_dst[type].InsertFront(&t);
		}
	}
}

static int id_of(const void* t) { return t ? static_cast<const RefTarget*>(static_cast<const gs_tc_target*>(t))->id : -1; }

static bool same_order()
{
	for (int type = 0; type < 2; type++)
	{
		gs_fast_list* a = s_tc[0].m_dst[type].C();
		gs_fast_list* b = s_tc[1].m_dst[type].C();
		u16 i = gs_fast_list_first(a), j = gs_fast_list_first(b);
		for (; i && j; i = gs_fast_list_next(a, i), j = gs_fast_list_next(b, j))
			if ((*static_cast<RefTarget**>(gs_fast_list_data(a, i)))->id != (*static_cast<RefTarget**>(gs_fast_list_data(b, j)))->id)
				return false;
		if (i || j)
			return false;
	}
	return true;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 100000;
	int i, hits[8] = {0, 0, 0, 0, 0, 0, 0, 0};

	gs_util_init();
	for (i = 0; i < n; i++)
	{
		if (i % 8 == 0)
			make_targets();
		gs_fast_list* const lists[2] = {s_tc[0].m_dst[0].C(), s_tc[0].m_dst[1].C()};
		const int k = (int)rnd(NT);
		RefTarget* const ct = &s_t[0][k];
		RefTarget* const rt = &s_t[1][k];
		const u32 bp = rnd(2) ? ct->m_TEX0.TBP0 : near_bp(ct->m_TEX0.TBP0);
		const u32 bw = rnd(2) ? (u32)ct->m_TEX0.TBW : rnd(10);
		/* (the alpha-only formats too, which share bits with a 24-bit
		 * target only through its alpha) */
		static const u32 qpsms[] = {PSMCT32, PSMCT24, PSMCT16, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32, PSMZ24, PSMZ16, PSMT8};
		const u32 psm = qpsms[rnd(10)];
		int a = -2, b = -3;
		const int q = (int)rnd(8);
		switch (q)
		{
			case 0:
			{
				const int type = (int)rnd(2);
				const u32 end = rnd(3) ? gs_tc_surface_unwrapped_end(reinterpret_cast<const gs_tc_surface*>(ct)) - rnd(3) + 1 : bp + rnd(900);
				a = id_of(gs_tc_get_exact_target(s_tc[0].m_dst[type].C(), bp, bw, end));
				b = id_of(s_tc[1].GetExactTarget(bp, bw, type, end));
				break;
			}
			case 1:
				a = gs_tc_has_target_at(lists, bp, bw);
				b = s_tc[1].HasTargetAt(bp, bw);
				break;
			case 2:
				a = id_of(gs_tc_target_with_shared_bits(lists, bp, psm));
				b = id_of(s_tc[1].GetTargetWithSharedBits(bp, psm));
				break;
			case 3:
				a = id_of(gs_tc_find_depth_target(lists[1], bp));
				b = id_of(s_tc[1].FindDepthTarget(bp));
				break;
			case 4:
				a = id_of(gs_tc_find_overlapping(lists, ct));
				b = id_of(s_tc[1].FindOverlappingTarget(rt));
				break;
			case 5:
			{
				const u32 end = rnd(4) ? (bp + rnd(600)) & 0x3fff : rnd(16384);
				a = id_of(gs_tc_find_overlapping_range(lists, bp, end));
				b = id_of(s_tc[1].FindOverlappingTarget(bp, end));
				break;
			}
			case 6:
			{
				const GSVector4i rc(0, 0, 1 + (int)rnd(700), 1 + (int)rnd(500));
				a = id_of(gs_tc_find_overlapping_range(lists, bp, gs_psm_end_block_unwrapped(bp, bw, psm, rc.z, rc.w)));
				b = id_of(s_tc[1].FindOverlappingTarget(bp, bw, psm, rc));
				break;
			}
			default:
			{
				const int type = (int)rnd(2);
				a = id_of(gs_tc_find_target_overlap(s_tc[0].m_dst[type].C(), ct, psm));
				b = id_of(s_tc[1].FindTargetOverlap(rt, type, (int)psm));
				break;
			}
		}
		hits[q] += a >= 0 && (q != 1 || a == 1);
		CHECK(a == b, "what was found", i);
		CHECK(same_order(), "the lists' order", i);
	}
	for (i = 0; i < 8; i++)
		CHECK(hits[i] > n / 400, "(the cases reach every query)", i);
	printf("  %d cases: found %d exact, %d at, %d sharing, %d depth, %d overlapping, %d in range, %d in rect, %d inside\n", n,
		hits[0], hits[1], hits[2], hits[3], hits[4], hits[5], hits[6], hits[7]);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
