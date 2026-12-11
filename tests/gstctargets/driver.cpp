/* GSTCTargets.c held to the C++ it replaced (reference.cpp) on random
 * targets in random lists: whether a read's pages are whole clean pages
 * of a target, pages re-laid out at another width, a 32-bit target at a
 * block (and the list it is moved to the front of), the colour target
 * under a depth write, the target a draw is a page of (and the stale one
 * it drops), and the channels a dropped target's page writes back (and
 * what that leaves in the batch). */
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "reference.h"
#include "GS/Renderers/HW/GSTCTargets.h"

RefLM::psm_t RefLM::m_psm[64];
RefTarget* g_ref_dropped;
bool g_ref_clip_control;

/* GSTCSurface.c's, which the queries do not reach */
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t) { (void)t; }

static int s_fails;
static unsigned long long s_rng = 7;
static unsigned rnd(unsigned n)
{
	s_rng = s_rng * 6364136223846793005ull + 1442695040888963407ull;
	return (unsigned)(s_rng >> 33) % n;
}
#define CHECK(c, what, i) do { if (!(c)) { if (s_fails++ < 20) printf("  FAIL: %s (case %d)\n", what, (int)(i)); } } while (0)

static const u32 s_psms[] = {PSMCT32, PSMCT32, PSMCT24, PSMCT16, PSMZ32, PSMZ24, PSMZ16};
#define NT 12
static RefTarget* s_t[NT];

static u32 any_bp(u32 near) { return rnd(3) ? (near + (rnd(8) << 5) - (rnd(3) << 5) + (rnd(5) ? 0 : rnd(32))) & 0x3fff : rnd(0x4000); }

static GSVector4i any_rect(u32 psm)
{
	const gs_int2 pg = gs_psm[psm].pgs;
	const int ux = rnd(2) ? pg.x : 8, uy = rnd(2) ? pg.y : 8;
	const int x = (int)rnd(6) * ux, y = (int)rnd(6) * uy;
	return GSVector4i(x + (rnd(6) ? 0 : (int)rnd(ux)), y, x + (1 + (int)rnd(4)) * ux + (rnd(8) ? 0 : 1), y + (1 + (int)rnd(4)) * uy);
}

static void make_target(RefTarget* t, u32 near)
{
	t->m_dirty.clear();
	t->m_TEX0.U64 = 0;
	t->m_base_block = t->m_TEX0.TBP0;
	t->m_block_shift = 14;
	t->m_TEX0.PSM = s_psms[rnd(7)];
	t->m_TEX0.TBP0 = any_bp(near);
	t->m_base_block = t->m_TEX0.TBP0;
	t->m_block_shift = 14;
	t->m_TEX0.TBW = rnd(10) ? 1 + rnd(10) : 0;
	t->m_type = gs_psm[t->m_TEX0.PSM].depth ? 1 : 0;
	t->m_unscaled_size = GSVector2i((int)(t->m_TEX0.TBW ? t->m_TEX0.TBW : 1) * 64, 32 * (1 + (int)rnd(12)));
	t->m_end_block = (t->m_TEX0.TBP0 + 32 * (1 + rnd(40)) - 1) & 0x3fff;
	t->m_valid = GSVector4i(0, 0, t->m_unscaled_size.x, t->m_unscaled_size.y);
	t->m_valid_rgb = rnd(4) != 0;
	t->m_valid_alpha_low = rnd(2) != 0;
	t->m_valid_alpha_high = rnd(3) == 0;
	t->m_last_draw = (int)rnd(50);
	t->m_32_bits_fmt = rnd(2) != 0;
	for (int k = (int)rnd(3); k > 0; k--)
	{
		GSDirtyRect d;
		memset(&d, 0, sizeof(d));
		d.r = any_rect(t->m_TEX0.PSM);
		d.psm = rnd(3) ? t->m_TEX0.PSM : s_psms[rnd(7)];
		d.bw = rnd(3) ? t->m_TEX0.TBW : 1 + rnd(8);
		d.rgba._u32 = rnd(2) ? 0xf : 1u + rnd(15);
		gs_dirty_rect_list_push(&t->m_dirty, &d);
	}
}

/* the same targets in the C's lists and the reference's, in one order */
static void fill(FastList<RefTarget*> c[2], FastList<RefTarget*> r[2])
{
	for (int type = 0; type < 2; type++)
	{
		c[type].clear();
		r[type].clear();
	}
	for (int k = 0; k < NT; k++)
	{
		const int type = s_t[k]->m_type;
		c[type].push_front(s_t[k]);
		r[type].push_front(s_t[k]);
	}
}

static bool same_lists(FastList<RefTarget*> c[2], FastList<RefTarget*> r[2])
{
	for (int type = 0; type < 2; type++)
	{
		auto a = c[type].begin(), b = r[type].begin();
		for (; a != c[type].end() && b != r[type].end(); ++a, ++b)
			if (*a != *b)
				return false;
		if (a != c[type].end() || b != r[type].end())
			return false;
	}
	return true;
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 100000;
	static RefTC ref;
	static FastList<RefTarget*> clists[2];
	static int c_page_draw[4][GS_MAX_PAGES];
	static RefTC::DropBatch r_batch;
	int i, owners = 0, stales = 0, kept = 0, pages_in = 0, under = 0, has32 = 0;

	gs_util_init();
	for (i = 0; i < 64; i++)
	{
		RefLM::m_psm[i].pgs = GSVector2i(gs_psm[i].pgs.x, gs_psm[i].pgs.y);
		RefLM::m_psm[i].bs = GSVector2i(gs_psm[i].bs.x, gs_psm[i].bs.y);
	}
	for (i = 0; i < NT; i++)
		s_t[i] = new RefTarget();
	for (i = 0; i < NT; i++)
		make_target(s_t[i], 0x1000);
	fill(clists, ref.m_dst);
	for (int c = 0; c < 4; c++)
		for (int p = 0; p < GS_MAX_PAGES; p++)
			c_page_draw[c][p] = r_batch.page_draw[c][p] = ref.m_page_read_draw[c][p] = (int)rnd(60) - 10;

	for (i = 0; i < n; i++)
	{
		if (rnd(50) == 0)
		{
			make_target(s_t[rnd(NT)], 0x1000);
			fill(clists, ref.m_dst);
		}
		RefTarget* const t = s_t[rnd(NT)];
		const u32 psm = rnd(4) ? t->m_TEX0.PSM : s_psms[rnd(7)];
		const u32 bp = any_bp(t->m_TEX0.TBP0);
		const u32 bw = rnd(4) ? t->m_TEX0.TBW : rnd(10);
		const GSVector4i r = any_rect(psm);
		gs_fast_list* lists[2] = {clists[0].C(), clists[1].C()};

		CHECK(gs_tc_read_end_x(bw, psm, r.v) == RefTC::ReadEndX(bw, psm, r), "read end x", i);
		{
			const bool a = gs_tc_pages_in_target(t, bp, bw, psm, r.v);
			CHECK(a == (RefTC::PagesInTarget(t, bp, bw, psm, r) != 0), "pages in target", i);
			pages_in += a;
		}
		{
			const GSVector2i pgs(gs_psm[psm].pgs.x, gs_psm[psm].pgs.y);
			const int old_tbw = 1 + (int)rnd(8), tbw = 1 + (int)rnd(8);
			int o[4];
			gs_tc_relayout_rect(o, r.v, gs_psm[psm].pgs, old_tbw, tbw);
			CHECK(RefTC::relayout_rect(r, pgs, old_tbw, tbw).eq(GSVector4i(o[0], o[1], o[2], o[3])), "relayout rect", i);
		}
		switch (rnd(4))
		{
			case 0:
			{
				const u32 b = rnd(2) ? s_t[rnd(NT)]->m_TEX0.TBP0 : bp;
				const bool a = gs_tc_has_32bit_target(lists, b);
				CHECK(a == ref.Has32BitTarget(b), "32-bit target", i);
				CHECK(same_lists(clists, ref.m_dst), "the lists after a 32-bit lookup", i);
				has32 += a;
				break;
			}
			case 1:
			{
				gs_tc_target* const a = gs_tc_find_colour_under_depth_write(lists, bp, bw, psm, r.v);
				CHECK(a == ref.FindColourUnderDepthWrite(bp, bw, psm, r), "colour under a depth write", i);
				under += a != nullptr;
				break;
			}
			case 2:
			{
				const int page_in_draw = rnd(2) ? -1 : (int)rnd(4);
				const u32 b = rnd(2) ? (t->m_TEX0.TBP0 + (rnd(6) << 5)) & 0x3fff : bp;
				int cx = -7, cy = -7, rx = -7, ry = -7;
				u16 stale;
				g_ref_dropped = nullptr;
				gs_tc_target* const a = gs_tc_find_page_owner(lists[0], b, bw, psm, &cx, &cy, page_in_draw, &stale);
				RefTarget* const ro = ref.FindPageOwner(b, bw, psm, rx, ry, page_in_draw);
				CHECK(a == ro && (!a || (cx == rx && cy == ry)), "page owner", i);
				CHECK((a && stale) == (g_ref_dropped != nullptr) &&
					(!g_ref_dropped || *static_cast<gs_tc_target**>(gs_fast_list_data(lists[0], stale)) == g_ref_dropped),
					"the stale target dropped", i);
				if (a && stale)
				{
					gs_fast_list_erase(lists[0], stale);
					/* (back in both, for the cases to come) */
					clists[0].push_front(g_ref_dropped);
					ref.m_dst[0].push_front(g_ref_dropped);
					stales++;
				}
				CHECK(same_lists(clists, ref.m_dst), "the lists after a page owner", i);
				owners += a != nullptr;
				break;
			}
			default:
			{
				const int px = (int)rnd(t->m_TEX0.TBW ? t->m_TEX0.TBW : 1), py = (int)rnd(4);
				const u32 a = gs_tc_drop_keeps_page(lists, t, px, py, c_page_draw, ref.m_page_read_draw);
				CHECK(a == ref.DropKeepsPage(&r_batch, t, px, py), "channels a dropped page keeps", i);
				CHECK(!memcmp(c_page_draw, r_batch.page_draw, sizeof(c_page_draw)), "the batch's page draws", i);
				kept += a != 0;
				break;
			}
		}
	}
	/* target sizes: asked (keys past their bits wrapping, as the bit
	 * fields did), known, aged; the sizes kept the same throughout */
	{
		static FastList<gs_tc_target_height> ch;
		int known = 0, grown = 0;
		for (i = 0; i < n; i++)
		{
			const u32 b = rnd(64) << 5, w = rnd(8), p = s_psms[rnd(7)];
			const u32 bx = rnd(8) ? b : b + 0x4000, wx = rnd(8) ? w : w + 64;
			switch (rnd(10))
			{
				case 0:
					gs_tc_target_heights_age(ch.C(), 120);
					ref.AgeHeights();
					break;
				case 1:
				case 2:
				{
					const u32 age = rnd(2) ? 0xFFFFFFFFu : rnd(130);
					const bool mf = rnd(2) != 0;
					const bool a = gs_tc_target_height_known(ch.C(), bx, wx, p, age, mf);
					CHECK(a == ref.HasTargetInHeightCache(bx, wx, p, age, mf), "a size known", i);
					known += a;
					break;
				}
				default:
				{
					const s32 mw = (s32)rnd(700), mh = (s32)rnd(600);
					const bool ce = rnd(4) != 0;
					int o[2];
					gs_tc_target_size(ch.C(), bx, wx, p, mw, mh, ce, o);
					const GSVector2i rs = ref.GetTargetSize(bx, wx, p, mw, mh, ce);
					CHECK(o[0] == rs.x && o[1] == rs.y, "a target's size", i);
					grown += o[0] > mw || o[1] > mh;
					break;
				}
			}
			auto it = ref.m_target_heights.begin();
			bool same = true;
			for (u16 k = gs_fast_list_first(ch.C()); k; k = gs_fast_list_next(ch.C(), k), ++it)
			{
				const gs_tc_target_height* e = static_cast<const gs_tc_target_height*>(gs_fast_list_data(ch.C(), k));
				if (it == ref.m_target_heights.end() || (*it).width != e->width || (*it).height != e->height || (*it).age != e->age)
					same = false;
			}
			CHECK(same && it == ref.m_target_heights.end(), "the sizes kept", i);
		}
		CHECK(known > n / 100 && grown > n / 10, "(sizes reach every answer)", 0);
	}

	/* Height hints retain the independent physical bank bit. */
	{
		gs_fast_list heights;
		int size[2];
		gs_fast_list_init(&heights, sizeof(gs_tc_target_height));
		gs_tc_target_size_at(&heights, 0, 10, PSMZ24, 640, 448, true, size);
		gs_tc_target_size_at(&heights, 16384, 10, PSMZ24, 640, 480, true, size);
		gs_tc_target_size_at(&heights, 0, 10, PSMZ24, 0, 0, false, size);
		CHECK(size[0] == 640 && size[1] == 448, "lower-bank height independent", 0);
		gs_tc_target_size_at(&heights, 16384, 10, PSMZ24, 0, 0, false, size);
		CHECK(size[0] == 640 && size[1] == 480, "upper-bank height independent", 0);
		gs_fast_list_clear(&heights);
	}

	/* depth as colour */
	for (i = 0; i < n; i++)
	{
		const float d = rnd(10) == 0 ? (rnd(2) ? 1.0f : 0.0f) : (float)rnd(1u << 24) / 16777216.0f + (rnd(4) ? 0.0f : 1e-9f * (float)rnd(1000));
		const bool rgb5a1 = rnd(2) != 0;
		g_ref_clip_control = rnd(2) != 0;
		CHECK(gs_tc_depth_to_colour(d, rgb5a1, g_ref_clip_control) ==
			RefTC::ConvertDepthToColor(d, rgb5a1 ? ShaderConvert::FLOAT16_TO_RGB5A1 : ShaderConvert::FLOAT32_TO_RGBA8), "depth as colour", i);
	}

	CHECK(owners > n / 100 && stales > 0 && kept > n / 50 && pages_in > n / 200 && under > n / 100 && has32 > n / 50,
		"(the cases reach every answer)", 0);
	printf("  %d cases: %d in target, %d 32-bit, %d under depth, %d owners (%d stale), %d pages kept\n",
		n, pages_in, has32, under, owners, stales, kept);
	printf(s_fails ? "FAIL\n" : "PASS\n");
	return s_fails ? 1 : 0;
}
