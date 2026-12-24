/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef DK_GLSL_H
#define DK_GLSL_H

/* The GLSL each of the deko3d renderer's programs (GSDekoPrograms.h) is
 * compiled from, for the generator and for tests/dkshaders, which draws
 * with the same text on a desktop GL. A host tool: C99, no SDK.
 *
 * There is no GLSL of deko3d's own. Every program is the OpenGL
 * renderer's (its .glsl files, the TFX ones built dynamic), as uam takes
 * it: variables with locations between the stages, the loose uniforms in a
 * block, and no integer divided by a variable, which uam does by a float
 * reciprocal and may round the wrong side of a whole number. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "GS/Renderers/Common/GSDynamicKey.h"
#include "GS/Renderers/Common/GSShaderNames.h"
#include "GS/Renderers/Deko3D/GSDekoPrograms.h"

#include "GS/Renderers/OpenGL/convert.glsl"
#include "GS/Renderers/OpenGL/interlace.glsl"
#include "GS/Renderers/OpenGL/merge.glsl"
#include "GS/Renderers/OpenGL/tfx_fs.glsl"
#include "GS/Renderers/OpenGL/tfx_vs.glsl"
#include "GS/Renderers/OpenGL/vr.glsl"

/* The utility passes' uniform block */
#define DK_GLSL_UTIL_BINDING "3"

static void dk_glsl_fail(const char* what, const char* detail)
{
	fprintf(stderr, "dk_glsl: %s: %s\n", what, detail);
	exit(1);
}

static char* dk_glsl_cat(char* s, const char* more)
{
	const size_t a = s ? strlen(s) : 0, b = strlen(more);
	s = (char*)realloc(s, a + b + 1);
	if (!s)
		dk_glsl_fail("out of memory", "");
	memcpy(s + a, more, b + 1);
	return s;
}

static char* dk_glsl_define(char* s, const char* name, int value)
{
	char line[128];
	snprintf(line, sizeof(line), "#define %s %d\n", name, value);
	return dk_glsl_cat(s, line);
}

/* Every from in s made to; there must be at least one unless optional */
static char* dk_glsl_replace(char* s, const char* from, const char* to, int optional)
{
	char* out     = NULL;
	const char* p = s;
	const char* f = strstr(p, from);
	if (!f)
	{
		if (!optional)
			dk_glsl_fail("the GLSL no longer has", from);
		return s;
	}
	while (f)
	{
		char* piece = (char*)malloc((size_t)(f - p) + 1);
		memcpy(piece, p, (size_t)(f - p));
		piece[f - p] = 0;
		out          = dk_glsl_cat(out, piece);
		out          = dk_glsl_cat(out, to);
		free(piece);
		p = f + strlen(from);
		f = strstr(p, from);
	}
	out = dk_glsl_cat(out, p);
	free(s);
	return out;
}

/* Each run of loose uniforms put in a block of the same order. (The
 * device's constants have the layout, std140's: GSDeviceDK.c.) */
static char* dk_glsl_block_uniforms(char* s)
{
	char* out = NULL;
	char* p   = s;
	int in    = 0;
	while (*p)
	{
		char* e = strchr(p, '\n');
		size_t n = e ? (size_t)(e - p) + 1 : strlen(p);
		char line[1024];
		const int loose = !strncmp(p, "uniform ", 8);
		if (n >= sizeof(line))
			dk_glsl_fail("a line is too long", "");
		if (loose && !in)
			out = dk_glsl_cat(out, "layout(std140, binding = " DK_GLSL_UTIL_BINDING ") uniform cb_util {\n");
		if (!loose && in)
			out = dk_glsl_cat(out, "};\n");
		in = loose;
		memcpy(line, p + (loose ? 8 : 0), n - (loose ? 8 : 0));
		line[n - (loose ? 8 : 0)] = 0;
		out = dk_glsl_cat(out, line);
		p += n;
	}
	free(s);
	return out;
}

static const char dk_glsl_header[] =
	"#version 450 core\n"
	"#define HAS_DUAL_SOURCE 1\n"
	"#define HAS_FRAMEBUFFER_FETCH 0\n"
	"#define HAS_CLIP_CONTROL 1\n";

/* a / b towards zero, for b over zero and a quotient floats hold: half
 * added, a whole quotient cannot come out one short, and a fraction is at
 * least 1/b under the next, which the half over b does not reach */
static const char dk_glsl_idiv[] =
	"ivec2 dk_idiv(ivec2 a, ivec2 b) { return sign(a) * ivec2((vec2(abs(a)) + 0.5f) / vec2(b)); }\n"
	"uvec2 dk_udiv(uvec2 a, uvec2 b) { return uvec2((vec2(a) + 0.5f) / vec2(b)); }\n"
	"uint dk_udiv(uint a, uint b) { return uint((float(a) + 0.5f) / float(b)); }\n";

static char* dk_glsl_locations(char* s, const char* way, int optional)
{
	static const char* const names[3] = {"vec4 PSin_p;\n", "vec2 PSin_t;\n", "vec4 PSin_c;\n"};
	int i;
	for (i = 0; i < 3; i++)
	{
		char from[64], to[96];
		snprintf(from, sizeof(from), "\n%s %s", way, names[i]);
		snprintf(to, sizeof(to), "\nlayout(location = %d) %s %s", i, way, names[i]);
		s = dk_glsl_replace(s, from, to, optional);
	}
	return s;
}

/* The TFX stages' interface block as variables with locations: uam2 takes
 * no location on a block. pad and inner are the block's indents. */
static char* dk_glsl_varyings(char* s, const char* way, const char* block, const char* pad, const char* inner)
{
	char from[256], to[256];
	snprintf(from, sizeof(from), "\n%s SHADER\n{\n%svec4 t_float;\n%svec4 t_int;\n", way, pad, pad);
	snprintf(to, sizeof(to), "\nlayout(location = 0) %s vec4 dk_v_t_float;\nlayout(location = 1) %s vec4 dk_v_t_int;\n",
		way, way);
	s = dk_glsl_replace(s, from, to, 0);
	snprintf(from, sizeof(from), "\n%svec4 c;\n", inner);
	snprintf(to, sizeof(to), "\nlayout(location = 2) %s vec4 dk_v_c;\n", way);
	s = dk_glsl_replace(s, from, to, 0);
	snprintf(from, sizeof(from), "\n%sflat vec4 c;\n", inner);
	snprintf(to, sizeof(to), "\nlayout(location = 2) flat %s vec4 dk_v_c;\n", way);
	s = dk_glsl_replace(s, from, to, 0);
	snprintf(from, sizeof(from), "\n} %s;\n", block);
	s = dk_glsl_replace(s, from, "\n", 0);
	snprintf(from, sizeof(from), "%s.", block);
	return dk_glsl_replace(s, from, "dk_v_", 0);
}

/* A utility pixel program: entry in code made main */
static char* dk_glsl_util(const char* code, const char* entry)
{
	char* s = dk_glsl_cat(NULL, code);
	char* h = dk_glsl_cat(NULL, dk_glsl_header);
	h = dk_glsl_cat(h, dk_glsl_idiv);
	h = dk_glsl_cat(h, "#define FRAGMENT_SHADER 1\n#define ");
	h = dk_glsl_cat(h, entry);
	h = dk_glsl_cat(h, strncmp(entry, "ps_stencil_image", 16) ? " main\n" : " 1\n");
	s = dk_glsl_locations(s, "in", 0);
	s = dk_glsl_block_uniforms(s);
	if (code == convert_glsl_shader_raw)
	{
		s = dk_glsl_replace(s, "rel / scale;", "dk_idiv(rel, ivec2(scale));", 0);
		s = dk_glsl_replace(s, "sub = pos % iscale;", "sub = pos - dk_udiv(pos, iscale) * iscale;", 0);
		s = dk_glsl_replace(s, "pos /= iscale;", "pos = dk_udiv(pos, iscale);", 0);
		s = dk_glsl_replace(s, "(block_num % (SBW / 64u))",
			"(block_num - dk_udiv(block_num, SBW / 64u) * (SBW / 64u))", 0);
		s = dk_glsl_replace(s, "(block_num / (SBW / 64u))", "dk_udiv(block_num, SBW / 64u)", 0);
	}
	h = dk_glsl_cat(h, s);
	free(s);
	return h;
}

static char* dk_glsl_tfx_vs(u32 index)
{
	char* s = dk_glsl_cat(NULL, tfx_vs_glsl_shader_raw);
	char* h = dk_glsl_cat(NULL, dk_glsl_header);
	h = dk_glsl_cat(h, "#define VERTEX_SHADER 1\n#define vs_main main\n#define VS_DYNAMIC 1\n");
	h = dk_glsl_define(h, "VS_IIP", (int)(index / 4));
	h = dk_glsl_define(h, "VS_EXPAND", (int)(index % 4));
	s = dk_glsl_varyings(s, "out", "VSout", "    ", "      ");
	/* (the vertices are bound from the draw's first) */
	s = dk_glsl_replace(s, "defined(GL_ARB_shader_draw_parameters) && GL_ARB_shader_draw_parameters", "0", 0);
	h = dk_glsl_cat(h, s);
	free(s);
	return h;
}

/* The value a TFX pixel program has for a field of the selector, or -1
 * where it reads it. Whoever maps a selector to the program must have
 * that value in it (tests/dkprograms). */
static int dk_glsl_tfx_fixed(const gs_dk_tfx_class* c, const char* field)
{
	static const char* const plain_tex[] = {"channel", "depth_fmt", "shuffle", "sample_map", "native_taps",
		"urban_chaos_hle", "tales_of_abyss_hle"};
	/* (wrapping by the sampler alone is 0 or 1, which the shader does not
	 * tell apart where it reads once) */
	static const char* const one_read[] = {"ltf", "aem_fmt", "region_rect", "wms", "wmt"};
	static const char* const no_target[] = {"tex_is_fb", "fbmask"};
	size_t i;
	if (c->date != GS_DK_DATE_NONE)
		return -1;
	if (c->tex != GS_DK_TEX_ANY)
	{
		/* (with no texture function they are read by nothing but the
		 * shuffle, and that is ruled out) */
		if (c->tex == GS_DK_TEX_NONE)
		{
			if (!strcmp(field, "tfx"))
				return 4;
			if (!strcmp(field, "shuffle"))
				return 0;
		}
		else
			for (i = 0; i < sizeof(plain_tex) / sizeof(plain_tex[0]); i++)
				if (!strcmp(field, plain_tex[i]))
					return 0;
		if ((c->tex == GS_DK_TEX_PLAIN || c->tex == GS_DK_TEX_COLOR) && !strcmp(field, "pal_fmt"))
			return 0;
		if (c->tex == GS_DK_TEX_PLAIN)
			for (i = 0; i < sizeof(one_read) / sizeof(one_read[0]); i++)
				if (!strcmp(field, one_read[i]))
					return 0;
	}
	if (!c->reads_target)
		for (i = 0; i < sizeof(no_target) / sizeof(no_target[0]); i++)
			if (!strcmp(field, no_target[i]))
				return 0;
	if (!strcmp(field, "zclamp"))
		return c->depth_write;
	return -1;
}

static char* dk_glsl_tfx_ps(u32 index)
{
	gs_dk_tfx_class c;
	char* s = dk_glsl_cat(NULL, tfx_fs_glsl_shader_raw);
	char* h = dk_glsl_cat(NULL, dk_glsl_header);
	u32 at = 0, place;
	char buf[128];
	int fixed;

	gs_dk_tfx_class_of(index, &c);
	h = dk_glsl_cat(h, dk_glsl_idiv);
	h = dk_glsl_cat(h, "#define FRAGMENT_SHADER 1\n#define ps_main main\n#define PS_DYNAMIC 1\n");
	h = dk_glsl_define(h, "IF_IIP", c.smooth);
	h = dk_glsl_define(h, "IF_PRIMID", c.date != GS_DK_DATE_NONE);
	h = dk_glsl_define(h, "IF_DATE3", c.date == GS_DK_DATE_TEST);
	h = dk_glsl_define(h, "IF_ZCLAMP", c.depth_write);
#define DK_GLSL_FIELD(name, field, bits) \
	place = gs_dynamic_key_place(&at, bits); \
	fixed = dk_glsl_tfx_fixed(&c, #field); \
	if (fixed >= 0) \
		snprintf(buf, sizeof(buf), "#define " #name " %d\n", fixed); \
	else \
		snprintf(buf, sizeof(buf), "#define " #name " int((PsKey[%u] >> %uu) & %uu)\n", (unsigned)(place >> 5), \
			(unsigned)(place & 31u), (unsigned)((1u << bits) - 1u)); \
	h = dk_glsl_cat(h, buf);
	GS_DYNAMIC_PS_FIELDS(DK_GLSL_FIELD)
#undef DK_GLSL_FIELD

	s = dk_glsl_varyings(s, "in", "PSin", "\t", "\t\t");
	s = dk_glsl_replace(s, "ivec2(0.5f - d) * ivec2(ts) / ivec2(s)",
		"dk_idiv(ivec2(0.5f - d) * ivec2(ts), ivec2(s))", 0);
	/* What the class rules out, whatever the fields say: a read of the
	 * target, a discard */
	s = dk_glsl_replace(s, "#define IF_NEEDS_RT 1\n", c.reads_target ? "#define IF_NEEDS_RT 1\n" : "#define IF_NEEDS_RT 0\n", 0);
	if (c.tex == GS_DK_TEX_NONE)
		s = dk_glsl_replace(s, "#define IF_NEEDS_TEX 1\n", "#define IF_NEEDS_TEX 0\n", 0);
	if (!c.may_discard)
		s = dk_glsl_replace(s, "discard;", ";", 0);
	h = dk_glsl_cat(h, s);
	free(s);
	return h;
}

/* A program's source (the caller's to free): the vertex programs, then
 * the pixel ones from GS_DK_VS_COUNT */
static char* dk_glsl_program(u32 program)
{
	static const char* const convert_names[] = {GS_SHADER_CONVERT_NAMES};
	char entry[64];
	u32 ps;
	if (program == GS_DK_VS_CONVERT)
	{
		char* s = dk_glsl_cat(NULL, dk_glsl_header);
		char* c = dk_glsl_cat(NULL, convert_glsl_shader_raw);
		s = dk_glsl_cat(s, "#define VERTEX_SHADER 1\n#define vs_main main\n");
		s = dk_glsl_cat(s, dk_glsl_locations(c, "out", 0));
		return s;
	}
	if (program < GS_DK_VS_COUNT)
		return dk_glsl_tfx_vs(program - GS_DK_VS_TFX);
	ps = program - GS_DK_VS_COUNT;
	if (ps < GS_DK_PS_PRIMID)
		return dk_glsl_util(convert_glsl_shader_raw, convert_names[ps]);
	if (ps < GS_DK_PS_MERGE)
	{
		snprintf(entry, sizeof(entry), "ps_stencil_image_init_%u", (unsigned)(ps - GS_DK_PS_PRIMID));
		return dk_glsl_util(convert_glsl_shader_raw, entry);
	}
	if (ps < GS_DK_PS_VR)
	{
		const int merge = ps < GS_DK_PS_INTERLACE;
		snprintf(entry, sizeof(entry), "ps_main%u", (unsigned)(ps - (merge ? GS_DK_PS_MERGE : GS_DK_PS_INTERLACE)));
		return dk_glsl_util(merge ? merge_glsl_shader_raw : interlace_glsl_shader_raw, entry);
	}
	if (ps < GS_DK_PS_TFX)
		return dk_glsl_util(vr_glsl_shader_raw, ps == GS_DK_PS_VR ? "ps_vr_range" : "ps_vr_eye");
	return dk_glsl_tfx_ps(ps - GS_DK_PS_TFX);
}

/* FNV-1a of every program's source: what a bank says it was made from */
static unsigned long long dk_glsl_hash(void)
{
	unsigned long long h = 14695981039346656037ULL;
	u32 i;
	for (i = 0; i < GS_DK_PROGRAMS; i++)
	{
		char* s = dk_glsl_program(i);
		const char* p;
		for (p = s; ; p++)
		{
			h = (h ^ (unsigned char)*p) * 1099511628211ULL;
			if (!*p)
				break;
		}
		free(s);
	}
	return h;
}

#endif
