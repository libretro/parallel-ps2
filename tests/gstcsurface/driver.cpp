/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSTCSurface.c and the dirty rectangle list (GSDirtyRect.c) against
 * the C++ they replace (reference.cpp): random targets, random
 * operations on them, every field compared after each. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "reference.h"
#include "GS/Renderers/HW/GSTCSurface.h"

static u64 s_rng = 0x9e3779b97f4a7c15ull;
static u32 rnd(void)
{
	s_rng ^= s_rng << 13;
	s_rng ^= s_rng >> 7;
	s_rng ^= s_rng << 17;
	return (u32)(s_rng >> 16);
}
static u32 rnd_n(u32 n) { return n ? rnd() % n : 0; }

static int s_failures;
static unsigned long s_checks;
#define CHECK(c, what, i) \
	do \
	{ \
		s_checks++; \
		if (!(c)) \
		{ \
			if (s_failures++ < 20) \
				printf("  FAIL: %s (case %d)\n", what, i); \
		} \
	} while (0)

static const u32 s_psms[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH,
	PSMZ32, PSMZ24, PSMZ16, PSMZ16S, PSGPU24};

static u32 rnd_psm(void) { return s_psms[rnd_n(sizeof(s_psms) / sizeof(s_psms[0]))]; }

/* A coordinate: anywhere, on a block, on a page, near the 2048 edge */
static int rnd_coord(void)
{
	switch (rnd_n(5))
	{
		case 0: return (int)rnd_n(2100) - 16;
		case 1: return (int)rnd_n(64) * 8;
		case 2: return (int)rnd_n(32) * 64;
		case 3: return 2048 - 64 + (int)rnd_n(128);
		default: return (int)rnd_n(700);
	}
}

static GSVector4i rnd_rect(void)
{
	const int x = rnd_coord(), y = rnd_coord();
	switch (rnd_n(6))
	{
		case 0: return GSVector4i(x, y, rnd_coord(), rnd_coord()); /* any, empty or inverted too */
		case 1: return GSVector4i::zero();
		case 2: return GSVector4i(x & ~63, y & ~31, (x & ~63) + 64 * (1 + (int)rnd_n(10)), (y & ~31) + 32 * (1 + (int)rnd_n(10)));
		default: return GSVector4i(x, y, x + 1 + (int)rnd_n(300), y + 1 + (int)rnd_n(300));
	}
}

static RGBAMask rnd_rgba(void)
{
	RGBAMask m;
	static const u32 common[] = {0xf, 0x7, 0x8, 0x3, 0xc};
	m._u32 = rnd_n(3) ? common[rnd_n(5)] : rnd_n(16);
	return m;
}

static GIFRegTEX0 rnd_tex0(void)
{
	GIFRegTEX0 t;
	t.U64 = 0;
	t.TBP0 = rnd_n(2) ? rnd_n(0x4000) : rnd_n(64) * 32;
	t.TBW = rnd_n(4) ? 1 + rnd_n(16) : rnd_n(64);
	t.PSM = rnd_psm();
	return t;
}

static bool same_rect(const GSVector4i& a, const GSVector4i& b) { return a.eq(b); }

template <class L>
static bool same_list(const GSDirtyRectList& c, const L& r)
{
	if (c.size() != r.size())
		return false;
	for (size_t i = 0; i < c.size(); i++)
		if (!c[i].r.eq(r[i].r) || c[i].psm != r[i].psm || c[i].bw != r[i].bw || c[i].rgba._u32 != r[i].rgba._u32)
			return false;
	return true;
}

static void compare(const gs_tc_target& c, const RefTarget& r, const char* after, int i)
{
	char what[160];
	snprintf(what, sizeof(what), "%s: TEX0, end block, age and channels", after);
	CHECK(c.m_TEX0.U64 == r.m_TEX0.U64 && c.m_end_block == r.m_end_block && c.m_age == r.m_age &&
		c.m_valid_alpha_low == r.m_valid_alpha_low && c.m_valid_alpha_high == r.m_valid_alpha_high &&
		c.m_valid_rgb == r.m_valid_rgb, what, i);
	snprintf(what, sizeof(what), "%s: valid and drawn", after);
	CHECK(same_rect(c.m_valid, r.m_valid) && same_rect(c.m_drawn_since_read, r.m_drawn_since_read), what, i);
	snprintf(what, sizeof(what), "%s: the dirty rectangles", after);
	CHECK(same_list(c.m_dirty, r.m_dirty), what, i);
}

static void test_targets(int n)
{
	int i, k;
	for (i = 0; i < n; i++)
	{
		gs_tc_target c = gs_tc_target();
		RefTarget r;
		const int dirty = (int)rnd_n(22);

		r.m_TEX0 = rnd_tex0();
		r.m_unscaled_size = GSVector2i(64 * (1 + (int)rnd_n(20)), 32 * (1 + (int)rnd_n(30)));
		r.m_age = (int)rnd_n(2);
		r.m_end_block = rnd_n(3) ? rnd_n(0x4000) : RefTarget::MAX_BP;
		r.m_valid_alpha_low = rnd_n(2);
		r.m_valid_alpha_high = rnd_n(2);
		r.m_valid_rgb = rnd_n(2);
		r.m_valid = rnd_n(4) ? rnd_rect() : GSVector4i::zero();
		r.m_drawn_since_read = rnd_n(3) ? rnd_rect() : GSVector4i::zero();
		for (k = 0; k < dirty; k++)
		{
			const GSDirtyRect d(rnd_rect(), rnd_n(2) ? r.m_TEX0.PSM : rnd_psm(), rnd_n(2) ? r.m_TEX0.TBW : rnd_n(8), rnd_rgba());
			r.m_dirty.push_back(d);
			c.m_dirty.push_back(d);
		}
		c.m_TEX0 = r.m_TEX0;
		c.m_unscaled_size = r.m_unscaled_size;
		c.m_age = r.m_age;
		c.m_end_block = r.m_end_block;
		c.m_valid_alpha_low = r.m_valid_alpha_low;
		c.m_valid_alpha_high = r.m_valid_alpha_high;
		c.m_valid_rgb = r.m_valid_rgb;
		c.m_valid = r.m_valid;
		c.m_drawn_since_read = r.m_drawn_since_read;

		for (k = 0; k < 10; k++)
		{
			const GSVector4i rect = rnd_rect();
			const u32 psm = rnd_n(2) ? r.m_TEX0.PSM : rnd_psm();
			const bool flag = rnd_n(2), flag2 = rnd_n(2);
			switch (rnd_n(9))
			{
				case 0:
				{
					const u32 bp = rnd_n(2) ? r.m_TEX0.TBP0 : rnd_n(0x4000), bw = rnd_n(4) ? r.m_TEX0.TBW : rnd_n(33);
					if (rnd_n(2) && !rect.rempty())
					{
						/* the surface's ends on or about the rect's own corner blocks */
						const gs_offset o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
						const u32 first = gs_offset_bn_nowrap(&o, rect.x, rect.y);
						const u32 last = gs_offset_bn_nowrap(&o, rect.z - 1, rect.w - 1);
						const u32 lo = (rnd_n(2) ? first : last) & (rnd_n(2) ? ~31u : ~0u);
						const u32 hi = (rnd_n(2) ? last : first) | (rnd_n(2) ? 31u : 0u);
						r.m_TEX0.TBP0 = (lo + (int)rnd_n(3) - 1) & 0x3fff;
						r.m_end_block = (hi + (int)rnd_n(3) - 1) & 0x3fff;
						c.m_TEX0 = r.m_TEX0;
						c.m_end_block = r.m_end_block;
					}
					CHECK(gs_tc_surface_inside(GS_TC_TARGET_SURFACE(&c), bp, bw, psm, rect.v) == r.Inside(bp, bw, psm, rect), "Inside", i);
					CHECK(gs_tc_surface_overlaps(GS_TC_TARGET_SURFACE(&c), bp, bw, psm, rect.v) == r.Overlaps(bp, bw, psm, rect), "Overlaps", i);
					break;
				}
				case 1:
				{
					const u32 fbmsk = rnd_n(2) ? rnd() : (rnd_n(2) ? 0xff000000u : 0x00ffffffu);
					gs_tc_target_update_valid_channels(&c, psm, fbmsk);
					r.UpdateValidChannels(psm, fbmsk);
					compare(c, r, "UpdateValidChannels", i);
					break;
				}
				case 2:
				{
					const bool a = gs_tc_target_has_valid_bits(&c, psm, flag, flag2);
					CHECK(a == r.HasValidBitsForFormat(psm, flag, flag2), "HasValidBitsForFormat's answer", i);
					compare(c, r, "HasValidBitsForFormat", i);
					break;
				}
				case 3:
					gs_tc_target_resize_drawn(&c, rect.v);
					r.ResizeDrawn(rect);
					compare(c, r, "ResizeDrawn", i);
					break;
				case 4:
					gs_tc_target_update_drawn(&c, rect.v, flag);
					r.UpdateDrawn(rect, flag);
					compare(c, r, "UpdateDrawn", i);
					break;
				case 5:
					gs_tc_target_resize_validity(&c, rect.v);
					r.ResizeValidity(rect);
					compare(c, r, "ResizeValidity", i);
					break;
				case 6:
					gs_tc_target_update_validity(&c, rect.v, flag);
					r.UpdateValidity(rect, flag);
					compare(c, r, "UpdateValidity", i);
					break;
				default:
				{
					/* often lined up with one already there */
					GSVector4i d = rect;
					u32 bw = rnd_n(2) ? r.m_TEX0.TBW : rnd_n(8);
					RGBAMask m = rnd_rgba();
					u32 dpsm = psm;
					if (r.m_dirty.size() && rnd_n(2))
					{
						const GSDirtyRect& e = r.m_dirty[rnd_n((u32)r.m_dirty.size())];
						dpsm = e.psm;
						bw = e.bw;
						m = e.rgba;
						switch (rnd_n(4))
						{
							case 0: d = GSVector4i(e.r.x, e.r.w - (int)rnd_n(8), e.r.z, e.r.w + (int)rnd_n(100)); break;
							case 1: d = GSVector4i(e.r.z - (int)rnd_n(8), e.r.y, e.r.z + (int)rnd_n(100), e.r.w); break;
							case 2: d = GSVector4i(e.r.x - (int)rnd_n(20), e.r.y - (int)rnd_n(20), e.r.z + (int)rnd_n(20), e.r.w + (int)rnd_n(20)); break;
							default: d = GSVector4i(e.r.x + (int)rnd_n(8), e.r.y + (int)rnd_n(8), e.r.z - (int)rnd_n(8), e.r.w - (int)rnd_n(8)); break;
						}
					}
					gs_tc_target_add_dirty(&c, d.v, dpsm, bw, m);
					RefTarget::AddDirtyRectTarget(&r, d, dpsm, bw, m);
					compare(c, r, "AddDirtyRectTarget", i);
					break;
				}
			}
		}
	}
}

static void test_lists(int n)
{
	int i, k;
	for (i = 0; i < n; i++)
	{
		GSDirtyRectList c[2];
		RefDirtyList r[2];
		for (k = 0; k < 40; k++)
		{
			const int a = (int)rnd_n(2), b = 1 - a;
			switch (rnd_n(6))
			{
				case 0:
				case 1:
				{
					const int m = 1 + (int)rnd_n(rnd_n(4) ? 3 : 20);
					int j;
					for (j = 0; j < m; j++)
					{
						const GSDirtyRect d(rnd_rect(), rnd_psm(), rnd_n(16), rnd_rgba());
						c[a].push_back(d);
						r[a].push_back(d);
					}
					break;
				}
				case 2:
					if (r[a].size())
					{
						const size_t at = rnd_n((u32)r[a].size());
						c[a].erase(at);
						r[a].erase(at);
					}
					break;
				case 3:
					c[a].copy(c[b]);
					r[a].copy(r[b]);
					break;
				case 4:
					c[a].take(c[b]);
					r[a].take(r[b]);
					break;
				default:
					if (rnd_n(4) == 0)
					{
						c[a].clear();
						r[a].clear();
					}
					else
					{
						GSDirtyRectList cc(c[a]);
						RefDirtyList rc(r[a]);
						c[b] = cc;
						r[b] = rc;
					}
					break;
			}
			CHECK(same_list(c[0], r[0]) && same_list(c[1], r[1]), "the lists after push, erase, copy, take, clear", i);
			CHECK(c[0].GetDirtyChannels() == r[0].GetDirtyChannels(), "the channels", i);
		}
	}
}

int main(int argc, char** argv)
{
	const int n = argc > 1 ? atoi(argv[1]) : 20000;
	gs_tables_init();
	gs_psm_init();
	gs_util_init();
	test_targets(n);
	test_lists(n / 4);
	printf("gstcsurface: %lu comparisons, %d failures\n", s_checks, s_failures);
	return s_failures ? 1 : 0;
}
