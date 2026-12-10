/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSTCSurface.c and the dirty rectangle list (GSDirtyRect.c) against
 * the C++ they replace (reference.cpp): random targets, random
 * operations on them, every field compared after each. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "reference.h"
#include "reference_source.h"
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

/* The texture cache's: a full list applied to the texture, emptied. Only
 * ever called on a full one. */
static int s_applied, s_applied_full;
extern "C" void gs_tc_target_apply_dirty(gs_tc_target* t)
{
	s_applied++;
	s_applied_full += (t->m_dirty.count == GS_DIRTY_MAX);
	t->m_dirty.count = 0;
}

/* What the C does where its list was full: the reference's operation as
 * if the target had held only the rectangles it merged into the new one
 * (the rest were applied), from where it started. after is the reference
 * having run on the whole list: what it kept, but the new one at the end,
 * is the rest. */
template <class Op>
static void as_applied(RefTarget& r, const RefTarget& before, Op op)
{
	const RefTarget after = r;
	size_t k, j = 0;
	r = before;
	r.m_dirty.clear();
	for (k = 0; k < before.m_dirty.size(); k++)
	{
		const GSDirtyRect& e = before.m_dirty[k];
		if (j + 1 < after.m_dirty.size() && e.r.eq(after.m_dirty[j].r) && e.psm == after.m_dirty[j].psm &&
			e.bw == after.m_dirty[j].bw && e.rgba._u32 == after.m_dirty[j].rgba._u32)
			j++;
		else
			r.m_dirty.push_back(e);
	}
	op(r);
}

static void test_targets(int n)
{
	int i, k;
	for (i = 0; i < n; i++)
	{
		gs_tc_target c = gs_tc_target();
		RefTarget r;
		/* (to a full list and past: what it holds then is applied) */
		const int dirty = rnd_n(2) ? (int)rnd_n(GS_DIRTY_MAX + 1) : (int)rnd_n(22);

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
		c.m_base_block = c.m_TEX0.TBP0;
		c.m_block_shift = 14;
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
						c.m_base_block = c.m_TEX0.TBP0;
						c.m_block_shift = 14;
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
					const RefTarget before = r;
					const int applied = s_applied;
					const bool a = gs_tc_target_has_valid_bits(&c, psm, flag, flag2);
					CHECK(a == r.HasValidBitsForFormat(psm, flag, flag2), "HasValidBitsForFormat's answer", i);
					if (s_applied != applied)
						as_applied(r, before, [&](RefTarget& t) { t.HasValidBitsForFormat(psm, flag, flag2); });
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
					const RefTarget before = r;
					const int applied = s_applied;
					gs_tc_target_add_dirty(&c, d.v, dpsm, bw, m);
					RefTarget::AddDirtyRectTarget(&r, d, dpsm, bw, m);
					if (s_applied != applied)
						as_applied(r, before, [&](RefTarget& t) { RefTarget::AddDirtyRectTarget(&t, d, dpsm, bw, m); });
					CHECK(c.m_dirty.count <= GS_DIRTY_MAX, "the list holds no more than it can", i);
					compare(c, r, "AddDirtyRectTarget", i);
					break;
				}
			}
		}
	}
}


/* --- a source's region, palette keys, a source's pages ---------------------- */

static gs_tc_region c_region(const RefTC::SourceRegion& r)
{
	gs_tc_region c;
	c.bits = r.bits;
	return c;
}

static RefTC::SourceRegion rnd_ref_region(void)
{
	RefTC::SourceRegion r = {};
	switch (rnd_n(3))
	{
		case 0:
			r.bits = ((u64)rnd() << 32) | rnd();
			break;
		case 1:
		{
			GIFRegTEX0 TEX0 = rnd_tex0();
			GIFRegCLAMP CLAMP;
			TEX0.TW = rnd_n(11);
			TEX0.TH = rnd_n(11);
			CLAMP.U64 = 0;
			CLAMP.WMS = rnd_n(4);
			CLAMP.WMT = rnd_n(4);
			CLAMP.MINU = rnd_n(2) ? rnd_n(1024) : (1u << rnd_n(10)) - 1;
			CLAMP.MAXU = rnd_n(1024);
			CLAMP.MINV = rnd_n(2) ? rnd_n(1024) : (1u << rnd_n(10)) - 1;
			CLAMP.MAXV = rnd_n(1024);
			r = RefTC::SourceRegion::Create(TEX0, CLAMP);
			break;
		}
		default:
			if (rnd_n(2))
				r.SetX((int)rnd_n(1100) - 30, (int)rnd_n(0x9000));
			if (rnd_n(2))
				r.SetY((int)rnd_n(1100) - 30, (int)rnd_n(1100));
			break;
	}
	return r;
}

static void test_regions(int n)
{
	int i;
	for (i = 0; i < n; i++)
	{
		const RefTC::SourceRegion r = rnd_ref_region();
		const gs_tc_region c = c_region(r);
		const int tw = 1 << rnd_n(11), th = 1 << rnd_n(11);
		const u32 level = rnd_n(7);
		int cv[4];
		GIFRegTEX0 t0 = rnd_tex0(), t1;
		GIFRegCLAMP CLAMP;

		CHECK(gs_tc_region_has_x(c) == r.HasX() && gs_tc_region_has_y(c) == r.HasY(), "region HasX/HasY", i);
		CHECK(gs_tc_region_min_x(c) == r.GetMinX() && gs_tc_region_max_x(c) == r.GetMaxX() &&
			gs_tc_region_min_y(c) == r.GetMinY() && gs_tc_region_max_y(c) == r.GetMaxY(), "region bounds", i);
		CHECK(gs_tc_region_fixed(c, tw, th) == r.IsFixedTEX0(tw, th) && gs_tc_region_fixed_w(c, tw) == r.IsFixedTEX0W(tw) &&
			gs_tc_region_fixed_h(c, th) == r.IsFixedTEX0H(th), "region IsFixedTEX0", i);
		gs_tc_region_size(c, tw, th, cv);
		CHECK(GSVector2i(cv[0], cv[1]) == r.GetSize(tw, th), "region GetSize", i);
		gs_tc_region_rect(c, tw, th, cv);
		CHECK(GSVector4i(cv[0], cv[1], cv[2], cv[3]).eq(r.GetRect(tw, th)), "region GetRect", i);
		gs_tc_region_offset(c, tw, th, cv);
		CHECK(GSVector4i(cv[0], cv[1], cv[2], cv[3]).eq(r.GetOffset(tw, th)), "region GetOffset", i);
		CHECK(gs_tc_region_for_mip(c, level).bits == r.AdjustForMipmap(level).bits, "region AdjustForMipmap", i);
		t0.TBW = rnd_n(2) ? t0.TBW : rnd_n(64);
		t1 = t0;
		gs_tc_region_adjust_tex0(c, &t0);
		r.AdjustTEX0(&t1);
		CHECK(t0.U64 == t1.U64, "region AdjustTEX0", i);
		{
			RefTC::SourceRegion a = {}, b2 = {};
			gs_tc_region cc;
			const int x0 = (int)rnd_n(0x10000) - 0x8000, x1 = (int)rnd_n(0x10000) - 0x8000;
			cc.bits = 0;
			gs_tc_region_set_x(&cc, x0, x1);
			gs_tc_region_set_y(&cc, x1, x0);
			a.SetX(x0, x1);
			a.SetY(x1, x0);
			(void)b2;
			CHECK(cc.bits == a.bits, "region SetX/SetY", i);
		}
		t0 = rnd_tex0();
		t0.TW = rnd_n(16);
		t0.TH = rnd_n(16);
		CLAMP.U64 = ((u64)rnd() << 32) | rnd();
		if (rnd_n(2))
			CLAMP.MINU = (1u << rnd_n(11)) - 1;
		if (rnd_n(2))
			CLAMP.MINV = (1u << rnd_n(11)) - 1;
		/* on the edges: a max at the texture's size, a max of 0 */
		switch (rnd_n(4))
		{
			case 0: CLAMP.MAXU = 1u << (t0.TW & 9); CLAMP.MAXV = 1u << (t0.TH & 9); break;
			case 1: CLAMP.MAXU = 0; CLAMP.MAXV = 0; CLAMP.MINU = (1u << (t0.TW & 9)) - 1; CLAMP.MINV = (1u << (t0.TH & 9)) - 1; break;
			case 2: t0.TW = rnd_n(10); t0.TH = rnd_n(10); CLAMP.MAXU = (1u << t0.TW) - (rnd_n(2)); CLAMP.MAXV = (1u << t0.TH) - (rnd_n(2)); break;
			default: break;
		}
		CHECK(gs_tc_region_create(t0, CLAMP).bits == RefTC::SourceRegion::Create(t0, CLAMP).bits, "region Create", i);
	}
}

static void test_preload_sizes(void)
{
	u32 tw, th;
	int pre;
	for (pre = 0; pre < 3; pre++)
		for (tw = 0; tw < 16; tw++)
			for (th = 0; th < 16; th++)
			{
				RefTC::g_preloading = pre;
				CHECK(gs_tc_can_preload_size(tw, th, pre) == RefTC::CanPreloadTextureSize(tw, th), "CanPreloadTextureSize", (int)(tw * 16 + th));
			}
}

static void test_palette_keys(int n)
{
	static u32 a[256] alignas(64), b[256] alignas(64);
	int i;
	for (i = 0; i < n; i++)
	{
		const u16 pa = rnd_n(2) ? 16 : 256, pb = rnd_n(8) ? pa : (pa == 16 ? 256 : 16);
		int k;
		for (k = 0; k < 256; k++)
			a[k] = b[k] = rnd_n(3) ? rnd() : 0x80808080u;
		if (rnd_n(2))
			b[rnd_n(pa)] ^= 1u << rnd_n(32);
		{
			const RefTC::PaletteKey ka = {a, pa}, kb = {b, pb};
			CHECK(gs_tc_palette_key_equal(a, pa, b, pb) == RefTC::PaletteKeyEqual()(ka, kb), "palette keys equal", i);
			CHECK(gs_tc_palette_key_hash(a, pa) == RefTC::PaletteKeyHash()(ka), "palette key hash", i);
		}
	}
}

static void test_sources(int n, gs_local_memory* lm)
{
	int i;
	for (i = 0; i < n; i++)
	{
		gs_tc_source* c = new gs_tc_source();
		RefTC::Source r;
		static gs_tc_palette cp;
		static RefTC::Palette rp;
		const int preloading = (int)rnd_n(3);
		int k;

		r.m_TEX0 = rnd_tex0();
		r.m_TEX0.TW = rnd_n(11);
		r.m_TEX0.TH = rnd_n(11);
		if (rnd_n(2))
			r.m_TEX0.PSM = rnd_n(2) ? PSMT8 : PSMT4;
		r.m_from_target_TEX0 = rnd_tex0();
		r.m_target = rnd_n(2);
		r.m_from_hash_cache = rnd_n(4) ? nullptr : (void*)&r;
		r.m_region = rnd_n(2) ? RefTC::SourceRegion() : rnd_ref_region();
		c->m_TEX0 = r.m_TEX0;
		c->m_base_block = c->m_TEX0.TBP0;
		c->m_block_shift = 14;
		c->m_from_target_TEX0 = r.m_from_target_TEX0;
		c->m_target = r.m_target;
		c->m_from_hash_cache = (gs_tc_hash_entry*)r.m_from_hash_cache;
		c->m_region.bits = r.m_region.bits;
		memset(&c->m_pages, 0, sizeof(c->m_pages));
		RefTC::g_preloading = preloading;
		gs_tc_source_set_pages(c, lm, preloading);
		r.SetPages();
		CHECK(c->m_repeating == r.m_repeating, "SetPages: repeating", i);
		CHECK(c->m_p2t == r.m_p2t, "SetPages: the page map", i);
		CHECK(memcmp(&c->m_pages, &r.m_pages, sizeof(r.m_pages)) == 0, "SetPages: the pages", i);
		CHECK(gs_tc_source_is_palette_format(c) == (gs_psm[r.m_TEX0.PSM].pal > 0), "IsPaletteFormat", i);
		gs_page2tile_map_put(c->m_p2t);
		gs_page2tile_map_put(r.m_p2t);

		/* ClutMatch, with a palette and without */
		cp.m_pal = rp.m_pal = rnd_n(2) ? 16 : 256;
		for (k = 0; k < 256; k++)
			cp.m_clut[k] = rp.m_clut[k] = rnd();
		{
			static u32 key[256] alignas(64);
			memcpy(key, rp.m_clut, sizeof(key));
			if (rnd_n(2))
				key[rnd_n(rp.m_pal)] ^= 1;
			const u16 kpal = rnd_n(8) ? rp.m_pal : (rp.m_pal == 16 ? 256 : 16);
			const RefTC::PaletteKey pk = {key, kpal};
			const bool with = rnd_n(4) != 0;
			c->m_palette_obj = with ? &cp : nullptr;
			r.m_palette_obj = with ? &rp : nullptr;
			CHECK(gs_tc_source_clut_match(c, key, kpal) == r.ClutMatch(pk), "ClutMatch", i);
		}
		delete c;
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
						/* (full, it takes no more) */
						const bool took = c[a].push_back(d);
						CHECK(took == (r[a].size() < GS_DIRTY_MAX), "a push takes until the list is full", i);
						if (took)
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
	CHECK(s_applied > 0 && s_applied == s_applied_full, "full lists applied, and only those", 0);
	test_lists(n / 4);
	test_regions(n);
	test_palette_keys(n / 4);
	test_preload_sizes();
	{
		static gs_p2t_cache p2t;
		static gs_local_memory lm;
		gs_p2t_cache_init(&p2t);
		lm.m_p2tmap = p2t;
		RefTC::g_ref_mem.p2t = &lm.m_p2tmap;
		test_sources(n / 4, &lm);
		gs_p2t_cache_free(&lm.m_p2tmap);
	}
	printf("gstcsurface: %lu comparisons, %d failures\n", s_checks, s_failures);
	return s_failures ? 1 : 0;
}
