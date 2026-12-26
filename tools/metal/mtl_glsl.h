/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef MTL_GLSL_H
#define MTL_GLSL_H

/* The GLSL each of the Metal renderer's functions (GSMetalPrograms.h) is
 * made from, for the generator and for tests/mtlprograms, which checks that
 * the bank in the tree is of the GLSL in the tree. A host tool: C99.
 *
 * There is no shader of Metal's own, in any language. Every pixel function
 * is the OpenGL renderer's (its .glsl files, the TFX ones built dynamic),
 * and so is the TFX vertex one, its three expansions behind one switch;
 * they are given to glslang as Vulkan's GLSL, which wants locations on the
 * varyings and the loose uniforms in a block. The helpers that do that are
 * deko3d's (tools/deko3d/dk_glsl.h). */

#include "GS/Renderers/Metal/GSMetalPrograms.h"
#include "tools/deko3d/dk_glsl.h"

/* (a binding here is a place in Metal: a buffer's, a texture's) */
static const char mtl_glsl_header[] =
	"#version 450 core\n"
	"#define HAS_CLIP_CONTROL 1\n";

/* The utility passes' vertices: gs_mtl_vertex_pt1 (GSDeviceMTL.c), of a
 * gs_vertex's size */
static const char mtl_glsl_convert_vs[] =
	"layout(std430, binding = 4) readonly buffer VertexBuffer { vec4 vertex_buffer[]; };\n"
	"layout(location = 1) out vec2 PSin_t;\n"
	"void main()\n"
	"{\n"
	"	uint v = uint(gl_VertexIndex) * 2u;\n"
	"	PSin_t = vertex_buffer[v + 1u].xy;\n"
	"	gl_Position = vec4(vertex_buffer[v].xy, 0.5f, 1.0f);\n"
	"}\n";

/* What the device tries its reads of the colour attachment with: each
 * channel the next one's, and a step up */
static const char mtl_glsl_fetch_ps[] =
	"layout(input_attachment_index = 0, binding = 2) uniform subpassInput RtInput;\n"
	"layout(location = 0) out vec4 SV_Target0;\n"
	"void main()\n"
	"{\n"
	"	SV_Target0 = subpassLoad(RtInput).gbar + vec4(8.0f / 255.0f);\n"
	"}\n";

static char* mtl_glsl_util(const char* code, const char* entry)
{
	char* s = dk_glsl_cat(NULL, code);
	char* h = dk_glsl_cat(NULL, mtl_glsl_header);
	h = dk_glsl_cat(h, "#define FRAGMENT_SHADER 1\n#define ");
	h = dk_glsl_cat(h, entry);
	h = dk_glsl_cat(h, " main\n");
	s = dk_glsl_locations(s, "in", 0);
	s = dk_glsl_block_uniforms(s);
	h = dk_glsl_cat(h, s);
	free(s);
	return h;
}

static char* mtl_glsl_tfx_vs(void)
{
	char* s = dk_glsl_cat(NULL, tfx_vs_glsl_shader_raw);
	char* h = dk_glsl_cat(NULL, mtl_glsl_header);
	h = dk_glsl_cat(h, "#define VERTEX_SHADER 1\n#define VS_DYNAMIC 1\n#define VS_IIP 1\n"
		"#define VS_EXPAND int((VsKey.x >> 2) & 3u)\n");
	s = dk_glsl_varyings(s, "out", "VSout", "    ", "      ");
	/* both colours, of which the pixel function takes the one it wants */
	s = dk_glsl_replace(s, "\nlayout(location = 2) out vec4 dk_v_c;\n",
		"\nlayout(location = 2) out vec4 dk_v_c;\nlayout(location = 3) flat out vec4 mtl_v_f;\n", 0);
	s = dk_glsl_replace(s, "    dk_v_c = vtx.c;\n", "    dk_v_c = vtx.c;\n    mtl_v_f = ((VsKey.y & 2u) != 0u) ? load_vertex(vid + 1u).c : vtx.c;\n"
		"    gl_PointSize = (VS_POINT_SIZE != 0) ? PointSize.x : 1.0f;\n", 0);
	/* the vertices always loaded, from the draw's first */
	s = dk_glsl_replace(s, "#if VS_EXPAND == 0\n", "#if 0\n", 0);
	s = dk_glsl_replace(s, "layout(std140, binding = 2) readonly buffer", "layout(std430, binding = 4) readonly buffer", 0);
	s = dk_glsl_replace(s, "defined(GL_ARB_shader_draw_parameters) && GL_ARB_shader_draw_parameters", "0", 0);
	s = dk_glsl_replace(s, "gl_VertexID", "gl_VertexIndex", 0);
	/* A line's end is its first vertex here, where a flat primitive's colour
	 * is taken from, and its start the one before it: the other way round
	 * than in OpenGL, whose colour is the last vertex's */
	s = dk_glsl_replace(s, "is_bottom ? vid_base - 1 : vid_base + 1", "is_bottom ? vid_base + 1 : vid_base - 1", 0);
	/* the expansions, one after another */
	s = dk_glsl_replace(s, "#if VS_EXPAND == 1 // Point\n", "    if (VS_EXPAND == 1)\n    {\n", 0);
	s = dk_glsl_replace(s, "#elif VS_EXPAND == 2 // Line\n", "    }\n    else if (VS_EXPAND == 2)\n    {\n", 0);
	s = dk_glsl_replace(s, "#elif VS_EXPAND == 3 // Sprite\n", "    }\n    else if (VS_EXPAND == 3)\n    {\n", 0);
	s = dk_glsl_replace(s, "#endif\n\n    gl_Position = vtx.p;\n",
		"    }\n    else\n        vtx = load_vertex(vid);\n\n    gl_Position = vtx.p;\n", 0);
	h = dk_glsl_cat(h, s);
	free(s);
	return h;
}

static char* mtl_glsl_tfx_ps(u32 index, int two_colours)
{
	gs_mtl_tfx_class c;
	gs_dk_tfx_class d;
	char* s = dk_glsl_cat(NULL, tfx_fs_glsl_shader_raw);
	char* h = dk_glsl_cat(NULL, mtl_glsl_header);
	u32 at = 0, place;
	char buf[128];
	int fixed;

	gs_mtl_tfx_class_of(index, &c);
	memset(&d, 0, sizeof(d));
	d.depth_write  = c.depth_write;
	d.may_discard  = c.may_discard;
	d.reads_target = c.read != GS_MTL_READ_NONE;
	d.tex          = c.tex;
	h = dk_glsl_cat(h, "#define FRAGMENT_SHADER 1\n#define ps_main main\n#define PS_DYNAMIC 1\n");
	h = dk_glsl_define(h, "IF_IIP", 1);
	h = dk_glsl_define(h, "IF_PRIMID", 0);
	h = dk_glsl_define(h, "IF_DATE3", 0);
	h = dk_glsl_define(h, "IF_ZCLAMP", c.depth_write);
	/* (Metal lets no function read the attachment and have a second colour) */
	h = dk_glsl_define(h, "HAS_FRAMEBUFFER_FETCH", c.read == GS_MTL_READ_FETCH);
	h = dk_glsl_define(h, "HAS_DUAL_SOURCE", two_colours && c.read != GS_MTL_READ_FETCH);
	if (c.read == GS_MTL_READ_FETCH)
		h = dk_glsl_cat(h, "layout(input_attachment_index = 0, binding = 2) uniform subpassInput RtInput;\n"
			"#define LAST_FRAG_COLOR subpassLoad(RtInput)\n");
#define MTL_GLSL_FIELD(name, field, bits) \
	place = gs_dynamic_key_place(&at, bits); \
	fixed = dk_glsl_tfx_fixed(&d, #field); \
	if (fixed >= 0) \
		snprintf(buf, sizeof(buf), "#define " #name " %d\n", fixed); \
	else \
		snprintf(buf, sizeof(buf), "#define " #name " int((PsKey[%u] >> %uu) & %uu)\n", (unsigned)(place >> 5), \
			(unsigned)(place & 31u), (unsigned)((1u << bits) - 1u)); \
	h = dk_glsl_cat(h, buf);
	GS_DYNAMIC_PS_FIELDS(MTL_GLSL_FIELD)
#undef MTL_GLSL_FIELD

	s = dk_glsl_varyings(s, "in", "PSin", "\t", "\t\t");
	s = dk_glsl_replace(s, "\nlayout(location = 2) in vec4 dk_v_c;\n",
		"\nlayout(location = 2) in vec4 dk_v_c;\nlayout(location = 3) flat in vec4 mtl_v_f;\n", 0);
	s = dk_glsl_replace(s, "tfx(T, dk_v_c)", "tfx(T, (PS_IIP != 0) ? dk_v_c : mtl_v_f)", 0);
	/* an index is an 8-bit texture's red, or a target's alpha */
	s = dk_glsl_replace(s, "vec4 fetch_rt()\n", "float mtl_index(vec4 c) { return (VsKey.y & 1u) != 0u ? c.r : c.a; }\n\n"
		"vec4 fetch_rt()\n", 0);
	s = dk_glsl_replace(s, "sample_c(uv.xy).a", "mtl_index(sample_c(uv.xy))", 0);
	s = dk_glsl_replace(s, "sample_c(uv.zy).a", "mtl_index(sample_c(uv.zy))", 0);
	s = dk_glsl_replace(s, "sample_c(uv.xw).a", "mtl_index(sample_c(uv.xw))", 0);
	s = dk_glsl_replace(s, "sample_c(uv.zw).a", "mtl_index(sample_c(uv.zw))", 0);
	s = dk_glsl_replace(s, "texelFetch(TextureSampler, p, 0).a", "mtl_index(texelFetch(TextureSampler, p, 0))", 0);
	/* the alpha test's verdict on the alpha, which goes to the blend by the
	 * second colour where there is one */
	s = dk_glsl_replace(s, "	#if !IF_NO_COLOR1 && HAS_DUAL_SOURCE\n",
		"	#if HAS_FRAMEBUFFER_FETCH\n"
		"		if (PS_AFAIL == 3 && !atst_pass)\n"
		"			SV_Target0.a = fetch_rt().a;\n"
		"	#endif\n"
		"	#if !IF_NO_COLOR1 && HAS_DUAL_SOURCE\n", 0);
	/* What the class rules out, whatever the fields say */
	s = dk_glsl_replace(s, "#define IF_NEEDS_RT 1\n", d.reads_target ? "#define IF_NEEDS_RT 1\n" : "#define IF_NEEDS_RT 0\n", 0);
	if (c.tex == GS_MTL_TEX_NONE)
		s = dk_glsl_replace(s, "#define IF_NEEDS_TEX 1\n", "#define IF_NEEDS_TEX 0\n", 0);
	if (!c.may_discard)
		s = dk_glsl_replace(s, "discard;", ";", 0);
	h = dk_glsl_cat(h, s);
	free(s);
	return h;
}

/* A function's source (the caller's to free): the vertex ones, then the
 * pixel ones from GS_MTL_VS_COUNT, then those with one colour */
static char* mtl_glsl_program(u32 function)
{
	const u32 program = gs_mtl_program_of(function);
	static const char* const convert_names[] = {GS_SHADER_CONVERT_NAMES};
	char entry[64];
	char* s;
	u32 ps;
	if (program == GS_MTL_VS_CONVERT)
	{
		s = dk_glsl_cat(NULL, mtl_glsl_header);
		return dk_glsl_cat(s, mtl_glsl_convert_vs);
	}
	if (program < GS_MTL_VS_COUNT)
		return mtl_glsl_tfx_vs();
	ps = program - GS_MTL_VS_COUNT;
	if (ps < GS_MTL_PS_MERGE)
		return mtl_glsl_util(convert_glsl_shader_raw, convert_names[ps]);
	if (ps < GS_MTL_PS_VR)
	{
		const int merge = ps < GS_MTL_PS_INTERLACE;
		snprintf(entry, sizeof(entry), "ps_main%u", (unsigned)(ps - (merge ? GS_MTL_PS_MERGE : GS_MTL_PS_INTERLACE)));
		return mtl_glsl_util(merge ? merge_glsl_shader_raw : interlace_glsl_shader_raw, entry);
	}
	if (ps < GS_MTL_PS_FETCH)
		return mtl_glsl_util(vr_glsl_shader_raw, ps == GS_MTL_PS_VR ? "ps_vr_range" : "ps_vr_eye");
	if (ps == GS_MTL_PS_FETCH)
	{
		s = dk_glsl_cat(NULL, mtl_glsl_header);
		return dk_glsl_cat(s, mtl_glsl_fetch_ps);
	}
	return mtl_glsl_tfx_ps(ps - GS_MTL_PS_TFX, function == program);
}

/* FNV-1a of every function's source: what a bank says it was made from */
static unsigned long long mtl_glsl_hash(void)
{
	unsigned long long h = 14695981039346656037ULL;
	u32 i;
	for (i = 0; i < GS_MTL_FUNCTIONS; i++)
	{
		char* s = mtl_glsl_program(i);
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
