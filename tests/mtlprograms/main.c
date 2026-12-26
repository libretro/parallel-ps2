/* Every selector the renderer can make has a Metal pixel function, one
 * that draws it, and so does what stands in for it: see build.sh.
 *
 * The functions are tfx_fs.glsl's dynamic shader with fields of the
 * selector fixed (dk_glsl_tfx_fixed), or a discard or a read of the target
 * taken out. So a function draws a selector if every field it has fixed
 * has that value in the selector, and what was taken out is nothing the
 * selector does. What a selector does is said here again, from the
 * shader, and not asked of GSMetalPrograms.c, whose answer is what is
 * tried. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../tools/metal/mtl_glsl.h"
#include "GS/Renderers/Metal/GSMetalBank.h"
#include "GS/Renderers/Metal/GSMetalPipelineKey.h"
#include "GS/Renderers/Metal/shaders/metal_bank.inc"

static unsigned long checks, fails;
static unsigned long used[GS_MTL_PS_COUNT];
#define CHECK(c, ...) do { checks++; if (!(c) && fails++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* --- what tfx_fs.glsl does with a selector --------------------------------- */

static int sw_blend(const gs_hw_ps_selector* s) { return s->blend_a != 0 || s->blend_b != 0 || s->blend_d != 0; }

/* fetch_rt() is reached */
static int shader_reads_target(const gs_hw_ps_selector* s)
{
	if (s->date >= 5)                              /* ps_main's test */
		return 1;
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
static signed char s_fixed[GS_MTL_PS_COUNT][FIELDS];

static void check_one(const gs_hw_ps_selector* s, u32 p, u32 read, int own)
{
	gs_mtl_tfx_class c;
	int values[FIELDS];
	size_t i;
	CHECK(p >= GS_MTL_PS_TFX && p < GS_MTL_PS_COUNT, "no function (%u) for %08x%08x%08x", (unsigned)p, (unsigned)s->key_hi,
		(unsigned)(s->key_lo >> 32), (unsigned)s->key_lo);
	if (p < GS_MTL_PS_TFX || p >= GS_MTL_PS_COUNT)
		return;
	gs_mtl_tfx_class_of(p - GS_MTL_PS_TFX, &c);

	/* a depth written where it is not clamped would be right, but slow */
	CHECK(c.depth_write == s->zclamp, "depth write for zclamp %d", (int)s->zclamp);
	CHECK(c.read == (shader_reads_target(s) ? read : GS_MTL_READ_NONE), "the target read as %d for fb %d mask %d date %d blend %d%d%d%d",
		(int)c.read, (int)s->tex_is_fb, (int)s->fbmask, (int)s->date, (int)s->blend_a, (int)s->blend_b, (int)s->blend_c,
		(int)s->blend_d);
	/* what was taken out */
	CHECK(c.may_discard || !shader_discards(s), "discard taken out for scanmsk %d date %d atst %d afail %d", (int)s->scanmsk,
		(int)s->date, (int)s->atst, (int)s->afail);
	CHECK(c.tex != GS_MTL_TEX_NONE || s->tfx == 4, "the texture taken out for tfx %d", (int)s->tfx);
	/* what was fixed. (Sampled once, 0 and 1 of the wrap modes are one:
	 * sample_color tests < 2 and nothing more.) */
	values_of(s, values);
	for (i = 0; i < FIELDS; i++)
	{
		const int fixed = s_fixed[p][i];
		const int v     = values[i];
		if (fixed < 0)
			continue;
		if (c.tex == GS_MTL_TEX_PLAIN && (!strcmp(s_fields[i], "wms") || !strcmp(s_fields[i], "wmt")))
			CHECK(v < 2, "%s fixed for %d", s_fields[i], v);
		else
			CHECK(v == fixed, "%s is %d and fixed at %d", s_fields[i], v, fixed);
	}
	/* and none wider than it need be: the narrowest class is the fast one */
	if (own)
	{
		used[p]++;
		CHECK(c.may_discard == shader_discards(s) || s->zclamp || (s->atst > 4) || s->date >= 4, "a discard kept for nothing");
	}
}

static void check(const gs_hw_ps_selector* any)
{
	static const u32 reads[2] = {GS_MTL_READ_FETCH, GS_MTL_READ_TEXTURE};
	gs_hw_ps_selector s = *any;
	u32 i;
	/* (the device has no primitive IDs, whose passes these are) */
	if (s.date >= 1 && s.date <= 3)
		s.date = 0;
	for (i = 0; i < 2; i++)
	{
		const u32 p = gs_mtl_tfx_ps(&s, reads[i]);
		check_one(&s, p, reads[i], 1);
		/* what draws it until that one's pipeline is there */
		check_one(&s, gs_mtl_tfx_ps_any(p), reads[i], 0);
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
	u8* library;
	size_t bytes = 0, total = 0;
	static gs_mtl_pipeline_key keys[GS_MTL_MAX_COVER];
	unsigned long long h = mtl_glsl_hash();

	for (i = GS_MTL_PS_TFX; i < GS_MTL_PS_COUNT; i++)
	{
		gs_mtl_tfx_class c0;
		gs_dk_tfx_class k;
		size_t j;
		gs_mtl_tfx_class_of((u32)i - GS_MTL_PS_TFX, &c0);
		memset(&k, 0, sizeof(k));
		k.depth_write  = c0.depth_write;
		k.may_discard  = c0.may_discard;
		k.reads_target = c0.read != GS_MTL_READ_NONE;
		k.tex          = c0.tex;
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

	/* A function none takes is one built for nothing */
	for (i = GS_MTL_PS_TFX; i < GS_MTL_PS_COUNT; i++)
	{
		gs_mtl_tfx_class k;
		CHECK(used[i], "no selector takes function %lu", i);
		gs_mtl_tfx_class_of((u32)i - GS_MTL_PS_TFX, &k);
		CHECK(gs_mtl_tfx_index(&k) == i - GS_MTL_PS_TFX, "function %lu is not its class's", i);
	}

	/* The pipelines made before the first frame: every function of the
	 * utility passes, no pipeline twice (each is one more to wait for),
	 * and none of a function with no second colour that wants one.
	 * (That no draw asks for another: tests/gshwblend.) */
	for (a = GS_MTL_READ_FETCH; a < GS_MTL_READ_COUNT; a++)
		for (b = 0; b < 3; b++)
		{
			/* (2: and no second colour to blend by) */
			const u32 count = gs_mtl_cover(b != 0, a, b != 2, keys, GS_MTL_MAX_COVER);
			CHECK(count, "the cover is too large for its list");
			for (c = 0; c < GS_MTL_PS_TFX; c++)
			{
				for (d = 0; d < count && keys[d].ps != c; d++)
					;
				CHECK(d < count || c == GS_MTL_PS_FETCH, "function %u has no pipeline", (unsigned)c);
			}
			for (c = 0; c < count; c++)
			{
				const u32 blend = keys[c].blend;
				gs_mtl_tfx_class k;
				for (d = 0; d < c; d++)
					CHECK(memcmp(&keys[c], &keys[d], sizeof(keys[0])), "pipelines %u and %u are one", (unsigned)c, (unsigned)d);
				if (keys[c].ps < GS_MTL_PS_TFX || !blend)
					continue;
				gs_mtl_tfx_class_of(keys[c].ps - GS_MTL_PS_TFX, &k);
				CHECK(b != 2 || !(GS_HW_BLEND_IS_DUAL_SOURCE(GS_MTL_BLEND_SRC(blend)) || GS_HW_BLEND_IS_DUAL_SOURCE(GS_MTL_BLEND_DST(blend))
					|| GS_HW_BLEND_IS_DUAL_SOURCE(GS_MTL_BLEND_SRC_A(blend)) || GS_HW_BLEND_IS_DUAL_SOURCE(GS_MTL_BLEND_DST_A(blend))),
					"a blend by a second colour there is not");
				CHECK(k.read != GS_MTL_READ_FETCH, "a hardware blend of a function that reads the attachment");
			}
			printf("mtlprograms: %u pipelines ahead of the first frame (%s, the target read as %s)\n", (unsigned)count,
				b == 2 ? "the hardware renderer with one colour" : b ? "the hardware renderer" : "the software renderer", a == GS_MTL_READ_FETCH ? "the attachment" : "a texture");
		}

	/* The bank: this list's functions, of this tree's GLSL */
	CHECK((((unsigned long long)GS_MTL_BANK_GLSL_HASH_HI << 32) | GS_MTL_BANK_GLSL_HASH_LO) == h,
		"the bank is of other GLSL: run tools/metal/gen_metal_shaders.sh");
	for (a = 0; a < 2; a++)
	{
		/* every function's name, once and in its own library, before the
		 * code (its NAME tag) */
		library = gs_mtl_bank_open(a != 0, &bytes);
		CHECK(library != NULL, "the bank does not unpack");
		if (!library)
			continue;
		total += bytes;
		for (i = 0; i < GS_MTL_FUNCTIONS; i++)
		{
			const int second = gs_mtl_one_colour_of((u32)i) != i && i < GS_MTL_PROGRAMS;
			char tag[24];
			size_t len, at;
			int found = 0;
			CHECK(gs_mtl_one_colour_of(gs_mtl_program_of((u32)i)) == i || i < GS_MTL_PROGRAMS, "function %lu is not its program's", i);
			memcpy(tag, "NAME", 4);
			gs_mtl_bank_name((u32)i, tag + 6);
			len    = strlen(tag + 6) + 1;
			tag[4] = (char)len;
			tag[5] = 0;
			for (at = 0; at + 6 + len <= bytes; at++)
				found += library[at] == 'N' && !memcmp(library + at, tag, 6 + len);
			CHECK(found == (second == (int)a), "function %s is %d times in library %u", tag + 6, found, (unsigned)a);
		}
		/* and nothing but AIR 1.8 in the one for every system */
		for (i = 0; i + 8 < bytes; i++)
			if (library[i] == 'V' && !memcmp(library + i, "VERS\10\0", 6))
				CHECK(library[i + 6] == (a ? 2 : 1), "AIR %d in library %u", library[i + 6], (unsigned)a);
		free(library);
	}
	if (!fails)
		printf("mtlprograms: %lu selectors, each on a function that draws it and one that stands in; %u functions (%u TFX), "
			"%u KB of AIR, %u KB in the core\n", n, (unsigned)GS_MTL_FUNCTIONS, (unsigned)(GS_MTL_TFX_COUNT + GS_MTL_ONE_COLOUR_COUNT), (unsigned)(total >> 10),
			(unsigned)((GS_MTL_BANK_PACKED_BYTES + GS_MTL_BANK_TWO_PACKED_BYTES) >> 10));
	printf("mtlprograms: %lu checks, %lu failed\n", checks, fails);
	return fails != 0;
}
