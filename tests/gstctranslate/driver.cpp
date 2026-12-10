/* GSTCTranslate.c held to the C++ it replaced (reference.cpp) on random
 * buffers, formats and rectangles: whether a rectangle translates by
 * pages, where it translates to, and where one area is in another (the
 * C's answer from its cache, too, before and after the cache fills and
 * is emptied), plain and against a target's dirty rectangles. */
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "reference.h"
#include "GS/Renderers/HW/GSTCTranslate.h"

RefLM::psm_t RefLM::m_psm[64];
std::vector<RefAdded> g_ref_added;
static std::vector<RefAdded> s_c_added;

/* GSTCSurface.c's, which only keeps the list: here what is added */
extern "C" void gs_tc_target_add_dirty(gs_tc_target* t, const int r[4], u32 psm, u32 bw, RGBAMask rgba)
{
	const GSVector4i v(r[0], r[1], r[2], r[3]);
	(void)t;
	if (!v.rempty())
		s_c_added.push_back({v, psm, bw, rgba._u32});
}

static unsigned long s_rng = 4242;
static int s_fails;

static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}

#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMZ32, PSMZ24, PSMZ16, PSMZ16S};

static u32 any_psm() { return s_psms[rnd(sizeof(s_psms) / sizeof(s_psms[0]))]; }

/* bp: often on a page, sometimes not; bw: 0 to 16 */
static u32 any_bp() { return rnd(4) ? rnd(0x200) << 5 : rnd(0x4000); }
static u32 any_bw() { return rnd(8) ? 1 + rnd(16) : 0; }

/* a rectangle: often page or block aligned, sometimes empty or negative */
static GSVector4i any_rect(u32 psm)
{
	const gs_psm_attr& a = gs_psm[psm];
	const int unit_x = rnd(3) == 0 ? a.pgs.x : rnd(2) ? a.bs.x : 1;
	const int unit_y = rnd(3) == 0 ? a.pgs.y : rnd(2) ? a.bs.y : 1;
	const int x = (int)rnd(1024 / unit_x) * unit_x;
	const int y = (int)rnd(1024 / unit_y) * unit_y;
	const int w = (int)(rnd(8) ? 1 + rnd(512 / unit_x) : 0) * unit_x;
	const int h = (int)(rnd(8) ? 1 + rnd(512 / unit_y) : 0) * unit_y;
	return GSVector4i(rnd(32) ? x : -unit_x, y, x + w, y + h);
}

/* Earlier areas and their answers, asked again later: past what the
 * cache holds, and among pairs that share an area */
struct Past
{
	gs_tc_area a, b;
	RefTC::SurfaceOffset ref;
};
#define PAST 8192
static Past s_past[PAST];

/* a small write: a few blocks, sometimes not on their edges */
static GSVector4i small_rect(u32 psm)
{
	const gs_psm_attr& a = gs_psm[psm];
	const int x = (int)rnd(16) * a.bs.x + (rnd(3) ? 0 : (int)rnd(a.bs.x));
	const int y = (int)rnd(16) * a.bs.y + (rnd(3) ? 0 : (int)rnd(a.bs.y));
	return GSVector4i(x, y, x + 1 + (int)rnd(4 * a.bs.x), y + 1 + (int)rnd(4 * a.bs.y));
}

static bool same(const GSVector4i& a, const int b[4])
{
	return a.x == b[0] && a.y == b[1] && a.z == b[2] && a.w == b[3];
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 200000;
	gs_flat_map_t cache;
	int i, valid = 0, translated = 0, dirty_hits = 0;

	gs_util_init(); /* (the psm table, and the swizzle and channel tables) */
	for (i = 0; i < 64; i++)
	{
		RefLM::m_psm[i].pgs = GSVector2i(gs_psm[i].pgs.x, gs_psm[i].pgs.y);
		RefLM::m_psm[i].bs = GSVector2i(gs_psm[i].bs.x, gs_psm[i].bs.y);
		RefLM::m_psm[i].bpp = gs_psm[i].bpp;
		RefLM::m_psm[i].info = gs_psm[i].info;
		RefLM::m_psm[i].depth = gs_psm[i].depth;
	}
	gs_tc_surface_offset_cache_init(&cache);

	for (i = 0; i < n; i++)
	{
		const u32 spsm = any_psm(), dpsm = any_psm();
		const u32 sbp = any_bp(), dbp = rnd(4) ? any_bp() : sbp, sbw = any_bw(), dbw = rnd(3) ? any_bw() : sbw;
		const GSVector4i r = any_rect(spsm);

		CHECK(gs_tc_can_translate(sbp, sbw, spsm, r.v, dbp, dpsm, dbw)
			== RefTC::CanTranslate(sbp, sbw, spsm, r, dbp, dpsm, dbw), "can translate", i);

		{
			const u32 tebp = rnd(2) ? (dbp + rnd(0x800)) & 0x3fff : rnd(0x4000);
			const bool inv = rnd(2) != 0;
			int out[4];
			const GSVector4i ref = RefTC::TranslateAlignedRectByPage(dbp, tebp, dbw, dpsm, sbp, spsm, sbw, r, inv);
			gs_tc_translate_rect_by_page(out, dbp, tebp, dbw, dpsm, sbp, spsm, sbw, r.v, inv);
			CHECK(same(ref, out), "translate by page", i);
			translated += !ref.eq(GSVector4i::zero());
		}

		{
			/* A near B: B's start, a few pages either way */
			const u32 b_bp = any_bp();
			const u32 a_bp = rnd(2) ? b_bp : (b_bp + (rnd(16) << 5) - (rnd(4) << 5) + (rnd(4) ? 0 : rnd(32))) & 0x3fff;
			const GSVector4i br = any_rect(dpsm);
			RefTC::SurfaceOffsetKey sok;
			gs_tc_area a, b;
			sok.elems[0] = {spsm, a_bp, sbw, r};
			sok.elems[1] = {dpsm, b_bp, dbw, br};
			a = {spsm, a_bp, sbw, {r.x, r.y, r.z, r.w}};
			b = {dpsm, b_bp, dbw, {br.x, br.y, br.z, br.w}};
			const RefTC::SurfaceOffset ref = RefTC::ComputeSurfaceOffset(sok);
			const gs_tc_surface_offset c1 = gs_tc_surface_offset_find(&cache, &a, &b);
			const gs_tc_surface_offset c2 = gs_tc_surface_offset_find(&cache, &a, &b);
			CHECK(c1.is_valid == ref.is_valid && (!ref.is_valid || same(ref.b2a_offset, c1.b2a)), "surface offset", i);
			CHECK(c2.is_valid == c1.is_valid && !memcmp(c2.b2a, c1.b2a, sizeof(c1.b2a)), "the cache's answer", i);
			valid += ref.is_valid;
			s_past[i % PAST] = {a, b, ref};
			if (i > 0)
			{
				const Past& p = s_past[rnd(i < PAST ? i : PAST)];
				const gs_tc_surface_offset c3 = gs_tc_surface_offset_find(&cache, &p.a, &p.b);
				CHECK(c3.is_valid == p.ref.is_valid && (!p.ref.is_valid || same(p.ref.b2a_offset, c3.b2a)),
					"an earlier pair asked again", i);
			}
			/* the same A against another B */
			{
				gs_tc_area b2 = b;
				b2.bw = any_bw();
				b2.rect[2] += 64;
				const gs_tc_surface_offset c4 = gs_tc_surface_offset_find(&cache, &a, &b2);
				RefTC::SurfaceOffsetKey sok2 = sok;
				sok2.elems[1].bw = b2.bw;
				sok2.elems[1].rect.z += 64;
				const RefTC::SurfaceOffset ref2 = RefTC::ComputeSurfaceOffset(sok2);
				CHECK(c4.is_valid == ref2.is_valid && (!ref2.is_valid || same(ref2.b2a_offset, c4.b2a)),
					"the same A in another B", i);
			}

			/* in a target, with dirty rectangles */
			{
				static gs_tc_target t;
				RefTarget rt;
				int k, nd = (int)rnd(4);
				memset(&t, 0, sizeof(t));
				gs_dirty_rect_list_init(&t.m_dirty);
				t.m_TEX0.U64 = 0;
				t.m_base_block = t.m_TEX0.TBP0;
				t.m_block_shift = 14;
				t.m_TEX0.PSM = dpsm;
				t.m_TEX0.TBP0 = b_bp;
				t.m_base_block = t.m_TEX0.TBP0;
				t.m_block_shift = 14;
				t.m_TEX0.TBW = dbw;
				gs_v4i_storeu(&t.m_valid, gs_v4i_loadu(br.v));
				rt.m_TEX0 = t.m_TEX0;rt.m_TEX0 = t.m_TEX0;
				rt.m_valid = br;
				for (k = 0; k < nd; k++)
				{
					gs_dirty_rect d;
					const u32 dpsm2 = any_psm();
					const GSVector4i dr = any_rect(dpsm2);
					memset(&d, 0, sizeof(d));
					gs_v4i_storeu(&d.r, gs_v4i_loadu(dr.v));
					d.psm = dpsm2;
					d.bw = rnd(4) ? dbw : any_bw();
					gs_dirty_rect_list_push(&t.m_dirty, &d);
					rt.m_dirty.push_back({dr, d.psm, d.bw});
				}
				const RefTC::SurfaceOffset rref = RefTC::ComputeSurfaceOffset(a_bp, sbw, spsm, r, &rt);
				const gs_tc_surface_offset ct = gs_tc_surface_offset_in_target(&cache, a_bp, sbw, spsm, r.v, &t);
				CHECK(ct.is_valid == rref.is_valid && (!rref.is_valid || same(rref.b2a_offset, ct.b2a)),
					"surface offset in a target", i);
				dirty_hits += ref.is_valid && !rref.is_valid;
				gs_dirty_rect_list_free(&t.m_dirty);
			}
		}
	}
	gs_flat_map_free(&cache);

	/* writes near targets: what each marks dirty */
	int dirtied = 0, whole = 0;
	for (i = 0; i < n; i++)
	{
		static gs_tc_target t;
		RefTarget rt;
		const u32 tpsm = any_psm(), spsm = rnd(2) ? tpsm : any_psm();
		const u32 tbw = rnd(4) ? any_bw() : 1, sbw = rnd(2) ? tbw : rnd(4) ? any_bw() : 1;
		const u32 tbp = any_bp();
		const u32 sbp = rnd(3) ? (tbp + (rnd(24) << 5) - (rnd(4) << 5) + (rnd(3) ? 0 : rnd(32))) & 0x3fff : any_bp();
		const GSVector4i valid = rnd(2) ? GSVector4i(0, 0, (int)(tbw ? tbw : 1) * 64, (int)(32 + rnd(480))) : any_rect(tpsm);
		const GSVector4i r = rnd(2) ? small_rect(spsm) : any_rect(spsm);
		memset(&t, 0, sizeof(t));
		t.m_TEX0.U64 = 0;
		t.m_base_block = t.m_TEX0.TBP0;
		t.m_block_shift = 14;
		t.m_TEX0.PSM = tpsm;
		t.m_TEX0.TBP0 = tbp;
		t.m_base_block = t.m_TEX0.TBP0;
		t.m_block_shift = 14;
		t.m_TEX0.TBW = tbw;
		t.m_end_block = (tbp + 32 * (1 + rnd(64)) - 1) & 0x3fff;
		gs_v4i_storeu(&t.m_valid, gs_v4i_loadu(valid.v));
		rt.m_TEX0 = t.m_TEX0;rt.m_TEX0 = t.m_TEX0;
		rt.m_end_block = t.m_end_block;
		rt.m_valid = valid;
		g_ref_added.clear();
		s_c_added.clear();
		RefTC::DirtyRectByPage(sbp, spsm, sbw, &rt, r);
		gs_tc_dirty_rect_by_page(sbp, spsm, sbw, &t, r.v);
		bool ok = g_ref_added.size() == s_c_added.size();
		for (size_t k = 0; ok && k < s_c_added.size(); k++)
			ok = g_ref_added[k].r.eq(s_c_added[k].r) && g_ref_added[k].psm == s_c_added[k].psm
				&& g_ref_added[k].bw == s_c_added[k].bw && g_ref_added[k].rgba == s_c_added[k].rgba;
		CHECK(ok, "dirty rectangles by page", i);
		dirtied += !s_c_added.empty();
		whole += s_c_added.size() == 1 && s_c_added[0].r.eq(valid);
	}
	CHECK(dirtied > n / 20 && whole > n / 400, "(writes reach the paths)", 0);
	printf("  %d writes: %d dirtied a target, %d all of it\n", n, dirtied, whole);

	CHECK(valid > n / 100 && translated > n / 20 && dirty_hits > n / 200, "(the cases reach every answer)", 0);
	printf("  %d cases: %d offsets found, %d translated, %d hidden by dirty rects\n", n, valid, translated, dirty_hits);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
