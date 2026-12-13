/* GSTCTranslate.c held to the C++ it replaced (reference.cpp) on random
 * buffers, formats and rectangles: whether a rectangle translates by
 * pages, where it translates to, and where one area is in another (the
 * C's answer from its cache, too, before and after the cache fills and
 * is emptied), plain and against a target's dirty rectangles. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>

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

static u64 s_rng = 4242; /* 64-bit on Windows too. */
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


/* Independent page block layouts; depth toggles physical block bits 3/4.
 * Check every pixel, rather than comparing against the old page heuristic. */
static void depth_pixel_uploads()
{
 static const u32 formats[4] = {0, 1, 2, 10};
 static const unsigned blocks32[32] = {0,1,4,5,16,17,20,21,2,3,6,7,18,19,22,23,8,9,12,13,24,25,28,29,10,11,14,15,26,27,30,31};
 static const unsigned blocks16[32] = {0,2,8,10,1,3,9,11,4,6,12,14,5,7,13,15,16,18,24,26,17,19,25,27,20,22,28,30,21,23,29,31};
 static const unsigned blocks16s[32] = {0,2,16,18,1,3,17,19,8,10,24,26,9,11,25,27,4,6,20,22,5,7,21,23,12,14,28,30,13,15,29,31};
 unsigned checks = 0;
 for (unsigned f = 0; f < 4; f++)
 for (unsigned reverse = 0; reverse < 2; reverse++)
 for (unsigned bank = 0; bank < 2; bank++)
 {
  const unsigned* const blocks = f < 2 ? blocks32 : f == 2 ? blocks16 : blocks16s;
  const unsigned bw = f < 2 ? 8 : 16, height = f < 2 ? 32 : 64, cols = 64 / bw;
  for (unsigned y = 0; y < height; y++)
  for (unsigned x = 0; x < 64; x++)
  {
   gs_tc_target t = {};
   t.m_TEX0.PSM = formats[f] | (reverse ? 48u : 0u);
   t.m_TEX0.TBW = 1;
   t.m_base_block = bank * 16384u;
   t.m_block_shift = bank ? 15 : 14;
   t.m_end_block = t.m_base_block + 31;
   const int valid[4] = {0,0,64,(int)height};
   gs_v4i_storeu(&t.m_valid, gs_v4i_loadu(valid));
   const int rect[4] = {(int)x,(int)y,(int)x+1,(int)y+1};
   const unsigned target_block = blocks[(y / 8) * cols + x / bw] ^ 24;
   unsigned dest = 0; while (blocks[dest] != target_block) dest++;
   const int dx = (int)(dest % cols * bw + x % bw), dy = (int)(dest / cols * 8 + y % 8);
   s_c_added.clear();
   gs_tc_dirty_rect_by_page(t.m_base_block, formats[f] | (reverse ? 0u : 48u), 1, &t, rect);
   CHECK(s_c_added.size() == 1, "depth pixel maps once", checks);
   if (s_c_added.size() == 1)
    CHECK(s_c_added[0].r.eq(GSVector4i(dx,dy,dx+1,dy+1)), "depth pixel physical block", checks);
   checks++;
  }
 }

 for (unsigned bank = 0; bank < 2; bank++)
 {
  gs_tc_target t = {};
  t.m_TEX0.PSM = PSMCT32; t.m_TEX0.TBW = 1;
  t.m_base_block = bank * 16384; t.m_block_shift = 15; t.m_end_block = t.m_base_block + 31;
  const int rect[4] = {0,0,64,32};
  gs_v4i_storeu(&t.m_valid, gs_v4i_loadu(rect));
  s_c_added.clear();
  gs_tc_dirty_rect_by_page((bank ^ 1) * 16384, PSMZ32, 1, &t, rect);
  CHECK(s_c_added.empty(), "cross-type opposite bank remains clean", bank);
 }
 printf("  independent cross-type pixel uploads: %u checks\n", checks);
}
int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 200000;
	gs_flat_map_t cache;
	int i, valid = 0, translated = 0, dirty_hits = 0;

	gs_util_init();
 depth_pixel_uploads(); /* (the psm table, and the swizzle and channel tables) */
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
        /* Indexed byte writes deliberately differ from this page-rounded
         * oracle; gstcindexedbyte checks their physical byte coverage. */
        if (spsm == PSMT8 && tpsm == PSMCT32 && sbw && tbw && !(tbp & 31u) && r.x >= 0 && r.y >= 0 && !r.rempty())
            continue;
		RefTC::DirtyRectByPage(sbp, spsm, sbw, &rt, r);
		gs_tc_dirty_rect_by_page(sbp, spsm, sbw, &t, r.v);
		bool ok = g_ref_added.size() == s_c_added.size();
		for (size_t k = 0; ok && k < s_c_added.size(); k++)
			ok = g_ref_added[k].r.eq(s_c_added[k].r) && g_ref_added[k].psm == s_c_added[k].psm
				&& g_ref_added[k].bw == s_c_added[k].bw && g_ref_added[k].rgba == s_c_added[k].rgba;

        if (!ok && gs_psm[spsm].depth != gs_psm[tpsm].depth &&
            gs_util_has_same_swizzle_bits(spsm & ~0x30u, tpsm & ~0x30u))
        {
            /* The old heuristic is wrong for these cross-type writes.
             * Compare physical pixel coverage independently of its rectangles. */
            const gs_psm_attr& sp = gs_psm[spsm];
            const int nx = ((r.z + sp.bs.x - 1) & ~(sp.bs.x - 1)) - (r.x & ~(sp.bs.x - 1));
            const int ny = ((r.w + sp.bs.y - 1) & ~(sp.bs.y - 1)) - (r.y & ~(sp.bs.y - 1));
            const int blocks = nx / sp.bs.x * (ny / sp.bs.y);
            if (blocks > 0 && blocks <= 64 && !r.rempty())
            {
                std::vector<u32> expected, observed;
                const u32 pixels = 2048u / sp.bpp;
                const u32 mask = GS_MAX_BLOCKS * pixels - 1;
                const u32 end = gs_tc_surface_unwrapped_end((const gs_tc_surface*)&t);
                for (int y = r.y; y < r.w; y++)
                for (int x = r.x; x < r.z; x++)
                {
                    const u32 pa = gs_swizzle_pa(&sp.info, x, y, sbp, sbw) & mask;
                    const u32 rel = (pa / pixels - tbp) & (GS_MAX_BLOCKS - 1);
                    if (tbp + rel <= end) expected.push_back(pa);
                }
                bool metadata = true;
                for (const RefAdded& d : s_c_added)
                {
                    metadata &= d.psm == tpsm && d.bw == tbw && d.rgba == gs_util_channel_mask(spsm);
                    for (int y = d.r.y; y < d.r.w; y++)
                    for (int x = d.r.x; x < d.r.z; x++)
                        observed.push_back(gs_swizzle_pa(&gs_psm[tpsm].info, x, y, tbp, tbw) & mask);
                }
                std::sort(expected.begin(), expected.end()); expected.erase(std::unique(expected.begin(), expected.end()), expected.end());
                std::sort(observed.begin(), observed.end()); observed.erase(std::unique(observed.begin(), observed.end()), observed.end());
                ok = metadata && observed == expected;
            }
        }
        CHECK(ok, "dirty rectangles by page / physical cross-type pixels", i);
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
