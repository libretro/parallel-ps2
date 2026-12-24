/* Every selector the renderer can make has a deko3d program, and one that
 * draws it: see build.sh.
 *
 * The programs are tfx_fs.glsl's dynamic shader with fields of the
 * selector fixed (dk_glsl_tfx_fixed), or a discard or a read of the target
 * taken out. So a program draws a selector if every field it has fixed
 * has that value in the selector, and what was taken out is nothing the
 * selector does. What a selector does is said here again, from the
 * shader, and not asked of GSDekoPrograms.c, whose answer is what is
 * tried. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../tools/deko3d/dk_glsl.h"
#include "GS/Renderers/Deko3D/GSDekoBank.h"
#ifdef __SWITCH2__
#include "GS/Renderers/Deko3D/shaders/drako3d_bank.inc"
#define BANK "drako3d"
#else
#include "GS/Renderers/Deko3D/shaders/deko3d_bank.inc"
#define BANK "deko3d"
#endif

static unsigned long checks, fails;
static unsigned long used[GS_DK_PS_COUNT];
#define CHECK(c, ...) do { checks++; if (!(c) && fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* --- what tfx_fs.glsl does with a selector --------------------------------- */

static int sw_blend(const gs_hw_ps_selector* s) { return s->blend_a != 0 || s->blend_b != 0 || s->blend_d != 0; }

/* fetch_rt() is reached */
static int shader_reads_target(const gs_hw_ps_selector* s)
{
	if (s->date >= 5)                              /* ps_main's test */
		return 1;
	if (s->date == 1 || s->date == 2)              /* returns before the blend, but SW_AD_TO_HW comes first */
		return s->tex_is_fb || (s->blend_c == 1 && s->a_masked);
	if (s->tex_is_fb)                              /* sample_c, fetch_raw_* */
		return 1;
	if (s->blend_c == 1 && s->a_masked)            /* SW_AD_TO_HW */
		return 1;
	if (sw_blend(s) && (s->blend_a == 1 || s->blend_b == 1 || s->blend_c == 1 || s->blend_d == 1))
		return 1;
	return s->fbmask != 0;                         /* ps_fbmask */
}

/* A discard is reached for some pixel */
static int shader_discards(const gs_hw_ps_selector* s)
{
	if (s->scanmsk & 2)
		return 1;
	if (s->date >= 5 && ((s->date & 3) == 1 || (s->date & 3) == 2))
		return 1;
	if (s->date == 3)
		return 1;
	return s->afail == 0 && s->atst >= 1 && s->atst <= 4;
}

/* The selector's fields, in the shader's order */
static const char* const s_fields[] = {
#define F(macro, field, bits) #field,
	GS_DYNAMIC_PS_FIELDS(F)
#undef F
};
#define FIELDS (sizeof(s_fields) / sizeof(s_fields[0]))

static void values_of(const gs_hw_ps_selector* s, int v[FIELDS])
{
	int i = 0;
#define F(macro, field, bits) v[i++] = (int)s->field;
	GS_DYNAMIC_PS_FIELDS(F)
#undef F
}

/* What each program has fixed (dk_glsl_tfx_fixed) */
static signed char s_fixed[GS_DK_PS_COUNT][FIELDS];

static void check(const gs_hw_ps_selector* s)
{
	const u32 p = gs_dk_tfx_ps(s);
	gs_dk_tfx_class c;
	int values[FIELDS];
	size_t i;
	CHECK(p >= GS_DK_PS_TFX && p < GS_DK_PS_COUNT, "no program (%u) for %08x%08x%08x", (unsigned)p, (unsigned)s->key_hi,
		(unsigned)(s->key_lo >> 32), (unsigned)s->key_lo);
	if (p < GS_DK_PS_TFX || p >= GS_DK_PS_COUNT)
		return;
	used[p]++;
	gs_dk_tfx_class_of(p - GS_DK_PS_TFX, &c);

	/* what shapes the interface */
	CHECK(c.smooth == s->iip, "the wrong shading for %x", (unsigned)s->key_hi);
	if (s->date >= 1 && s->date <= 3)
		CHECK(c.date == (s->date == 3 ? GS_DK_DATE_TEST : GS_DK_DATE_FIND), "the wrong primitive ID pass for date %d", (int)s->date);
	else
	{
		CHECK(c.date == GS_DK_DATE_NONE, "a primitive ID pass for date %d", (int)s->date);
		/* a depth written where it is not clamped would be right, but slow */
		CHECK(c.depth_write == s->zclamp, "depth write for zclamp %d", (int)s->zclamp);
	}
	/* what was taken out */
	CHECK(c.may_discard || !shader_discards(s), "discard taken out for scanmsk %d date %d atst %d afail %d", (int)s->scanmsk,
		(int)s->date, (int)s->atst, (int)s->afail);
	CHECK(c.reads_target || !shader_reads_target(s), "the target taken out for fb %d mask %d date %d blend %d%d%d%d",
		(int)s->tex_is_fb, (int)s->fbmask, (int)s->date, (int)s->blend_a, (int)s->blend_b, (int)s->blend_c, (int)s->blend_d);
	CHECK(c.tex != GS_DK_TEX_NONE || s->tfx == 4, "the texture taken out for tfx %d", (int)s->tfx);
	/* what was fixed. (Sampled once, 0 and 1 of the wrap modes are one:
	 * sample_color tests < 2 and nothing more.) */
	values_of(s, values);
	for (i = 0; i < FIELDS; i++)
	{
		const int fixed = s_fixed[p][i];
		const int v     = values[i];
		if (fixed < 0)
			continue;
		if (c.tex == GS_DK_TEX_PLAIN && (!strcmp(s_fields[i], "wms") || !strcmp(s_fields[i], "wmt")))
			CHECK(v < 2, "%s fixed for %d", s_fields[i], v);
		else
			CHECK(v == fixed, "%s is %d and fixed at %d", s_fields[i], v, fixed);
	}
	/* and none wider than it need be: the narrowest class is the fast one */
	if (c.date == GS_DK_DATE_NONE)
	{
		CHECK(c.may_discard == shader_discards(s) || (s->atst > 4) || s->date >= 4, "a discard kept for nothing");
		CHECK(c.reads_target == shader_reads_target(s), "a target read kept for nothing");
	}
}

/* --- the selectors -------------------------------------------------------- */

static unsigned long long rng = 88172645463325252ULL;
static u32 rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (u32)(rng >> 16);
}

/* Any bits at all: the renderer makes a part of these */
static void random_selector(gs_hw_ps_selector* s)
{
	memset(s, 0, sizeof(*s));
	s->key_lo = ((u64)rnd() << 32) | rnd();
	s->key_hi = rnd();
}

/* ...and with most bits clear, as the renderer's are: the narrow programs
 * take none with every feature on */
static void sparse_selector(gs_hw_ps_selector* s)
{
	gs_hw_ps_selector t;
	int i;
	random_selector(s);
	for (i = 0; i < 3; i++)
	{
		random_selector(&t);
		s->key_lo &= t.key_lo;
		s->key_hi &= t.key_hi;
	}
}

int main(void)
{
	gs_hw_ps_selector s;
	unsigned long i, n = 0;
	u32 a, b, c, d, e, f, g;
	gs_dk_bank bank;
	unsigned long long h = dk_glsl_hash();

	for (i = GS_DK_PS_TFX; i < GS_DK_PS_COUNT; i++)
	{
		gs_dk_tfx_class k;
		size_t j;
		gs_dk_tfx_class_of((u32)i - GS_DK_PS_TFX, &k);
		for (j = 0; j < FIELDS; j++)
			s_fixed[i][j] = (signed char)dk_glsl_tfx_fixed(&k, s_fields[j]);
	}

	/* Each choice a program is made by, over every value of the fields it
	 * is made from, the rest at random */
	for (a = 0; a < 81; a++)                  /* the blend's four terms */
		for (b = 0; b < 2; b++)               /* a_masked */
			for (c = 0; c < 2; c++)           /* tex_is_fb */
				for (d = 0; d < 2; d++)       /* fbmask */
					for (e = 0; e < 8; e++)   /* date */
						for (f = 0; f < 4; f++, n++)
						{
							random_selector(&s);
							s.blend_a = a % 3;
							s.blend_b = a / 3 % 3;
							s.blend_c = a / 9 % 3;
							s.blend_d = a / 27;
							s.a_masked  = b;
							s.tex_is_fb = c;
							s.fbmask    = d;
							s.date      = e;
							check(&s);
						}
	for (a = 0; a < 4; a++)                   /* scanmsk */
		for (b = 0; b < 8; b++)               /* date */
			for (c = 0; c < 8; c++)           /* atst */
				for (d = 0; d < 8; d++)       /* afail */
					for (e = 0; e < 2; e++)   /* zclamp */
						for (f = 0; f < 2; f++) /* iip */
							for (g = 0; g < 4; g++, n++)
							{
								random_selector(&s);
								s.scanmsk = a;
								s.date    = b;
								s.atst    = c;
								s.afail   = d;
								s.zclamp  = e;
								s.iip     = f;
								check(&s);
							}
	for (a = 0; a < 8; a++)                   /* tfx */
		for (b = 0; b < 8; b++)               /* channel */
			for (c = 0; c < 4; c++)           /* depth_fmt */
				for (d = 0; d < 4; d++)       /* pal_fmt */
					for (e = 0; e < 4; e++)   /* aem_fmt */
						for (f = 0; f < 16; f++) /* wms, wmt */
							for (g = 0; g < 128; g++, n++) /* the flags */
							{
								random_selector(&s);
								s.date        = 0;
								s.tfx         = a;
								s.channel     = b;
								s.depth_fmt   = c;
								s.pal_fmt     = d;
								s.aem_fmt     = e;
								s.wms         = f & 3;
								s.wmt         = f >> 2;
								s.shuffle     = g & 1;
								s.sample_map  = (g >> 1) & 1;
								s.native_taps = (g >> 2) & 1;
								s.urban_chaos_hle    = (g >> 3) & 1;
								s.tales_of_abyss_hle = (g >> 4) & 1;
								s.ltf         = (g >> 5) & 1;
								s.region_rect = (g >> 6) & 1;
								check(&s);
							}
	for (i = 0; i < 1000000; i++, n++)
	{
		if (i & 1)
			random_selector(&s);
		else
			sparse_selector(&s);
		check(&s);
	}

	/* The vertex selectors, all of them */
	for (i = 0; i < 64; i++)
	{
		gs_hw_vs_selector v;
		u32 p;
		v.key = (u8)i;
		p     = gs_dk_tfx_vs(v);
		CHECK(p >= GS_DK_VS_TFX && p < GS_DK_VS_COUNT && (p - GS_DK_VS_TFX) % 4 == v.expand && (p - GS_DK_VS_TFX) / 4 == v.iip,
			"vertex program %u for selector %lx", (unsigned)p, i);
	}

	/* A program none takes is one built for nothing */
	for (i = GS_DK_PS_TFX; i < GS_DK_PS_COUNT; i++)
	{
		gs_dk_tfx_class k;
		CHECK(used[i], "no selector takes program %lu", i);
		gs_dk_tfx_class_of((u32)i - GS_DK_PS_TFX, &k);
		CHECK(gs_dk_tfx_index(&k) == i - GS_DK_PS_TFX, "program %lu is not its class's", i);
	}

	/* The bank: this list's programs, of this tree's GLSL */
	CHECK((((unsigned long long)GS_DK_BANK_GLSL_HASH_HI << 32) | GS_DK_BANK_GLSL_HASH_LO) == h,
		"the " BANK " bank is of other GLSL: run tools/deko3d/gen_deko3d_shaders.sh" BANK_ARG);
	CHECK(gs_dk_bank_open(&bank), "the " BANK " bank does not unpack");
	if (!fails)
	{
		u32 end = 0;
		for (i = 0; i < GS_DK_PROGRAMS; i++)
		{
			u32 w[24];
			const u32 at = gs_dk_bank_code_offset(&bank, (u32)i);
			memcpy(w, gs_dk_bank_control(&bank, (u32)i), sizeof(w));
			/* DkshHeader, then DkshProgramHeader's type: 0 a vertex
			 * program, 1 a pixel one */
			CHECK(w[0] == GS_DK_DKSH_MAGIC && w[5] == 1 && w[w[4] / 4] == (i >= GS_DK_VS_COUNT), "program %lu's DKSH", i);
			CHECK(at == end && !(at & 0xFF), "program %lu's code at %u", i, (unsigned)at);
			end = at + w[3];
		}
		CHECK(end == bank.code_size, "the code is %u bytes, not %u", (unsigned)end, (unsigned)bank.code_size);
		printf("dkprograms: " BANK ": %lu selectors, each on a program that draws it; %u programs (%u TFX), %u KB of code, "
			"%u KB in the core\n", n, (unsigned)GS_DK_PROGRAMS, (unsigned)(GS_DK_PS_COUNT - GS_DK_PS_TFX),
			(unsigned)(bank.code_size >> 10), (unsigned)(GS_DK_BANK_PACKED_BYTES >> 10));
		gs_dk_bank_close(&bank);
	}
	printf("dkprograms: %lu checks, %lu failed\n", checks, fails);
	return fails != 0;
}
