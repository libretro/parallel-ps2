/* SPDX-License-Identifier: LGPL-3.0+ */

#include <stdio.h>
#include <string.h>

#include <libretro.h>

#include "GLShaderSource.h"
#include "GS/Renderers/Common/GSDynamicKey.h"

#define GL_CAT(out, s) (gs_str_cat(out, s) != 0)

static bool gl_header(gs_str_t* out, const gs_gl_shader_caps* caps, const char* entry, GLenum type, const char* macro)
{
	bool ok = true;
	gs_str_clear(out);

	if (caps->gles)
	{
		ok &= GL_CAT(out, GLAD_GL_ES_VERSION_3_2 ? "#version 320 es\n" : "#version 310 es\n");

		/* What 3.20 has in core, 3.10 takes from extensions: the shader
		 * interface blocks, and gl_PrimitiveID in a fragment shader. */
		if (!GLAD_GL_ES_VERSION_3_2)
		{
			if (GLAD_GL_EXT_shader_io_blocks)
				ok &= GL_CAT(out, "#extension GL_EXT_shader_io_blocks : require\n");
			else
				ok &= GL_CAT(out, "#extension GL_OES_shader_io_blocks : require\n");
			if (type == GL_FRAGMENT_SHADER && caps->primitive_id)
				ok &= GL_CAT(out, GLAD_GL_EXT_geometry_shader ? "#extension GL_EXT_geometry_shader : require\n"
				                                              : "#extension GL_OES_geometry_shader : require\n");
		}
		if (caps->dual_source_blend && type == GL_FRAGMENT_SHADER)
			ok &= GL_CAT(out, "#extension GL_EXT_blend_func_extended : require\n");
		if (caps->framebuffer_fetch && type == GL_FRAGMENT_SHADER)
			ok &= GL_CAT(out, "#extension GL_EXT_shader_framebuffer_fetch : require\n");

		/* ES has no default float precision in a fragment shader, and PS2
		 * depth and colour need all of it everywhere. */
		ok &= GL_CAT(out, "precision highp float;\n");
		ok &= GL_CAT(out, "precision highp int;\n");
		ok &= GL_CAT(out, "precision highp sampler2D;\n");
	}
	else
	{
		/* (Intel's driver takes no readonly qualifier with GLSL 3.30) */
		if (caps->vs_expand && GLAD_GL_VERSION_4_3)
			ok &= GL_CAT(out, "#version 430 core\n");
		else
		{
			ok &= GL_CAT(out, "#version 330 core\n");
			ok &= GL_CAT(out, "#extension GL_ARB_shading_language_420pack : require\n");
			if (GLAD_GL_ARB_gpu_shader5)
				ok &= GL_CAT(out, "#extension GL_ARB_gpu_shader5 : require\n");
			if (caps->vs_expand)
				ok &= GL_CAT(out, "#extension GL_ARB_shader_storage_buffer_object: require\n");
		}

		if (GLAD_GL_ARB_shader_draw_parameters)
			ok &= GL_CAT(out, "#extension GL_ARB_shader_draw_parameters : require\n");
		if (caps->framebuffer_fetch && GLAD_GL_EXT_shader_framebuffer_fetch)
			ok &= GL_CAT(out, "#extension GL_EXT_shader_framebuffer_fetch : require\n");
	}

	ok &= GL_CAT(out, caps->dual_source_blend ? "#define HAS_DUAL_SOURCE 1\n" : "#define HAS_DUAL_SOURCE 0\n");
	ok &= GL_CAT(out, caps->framebuffer_fetch ? "#define HAS_FRAMEBUFFER_FETCH 1\n" : "#define HAS_FRAMEBUFFER_FETCH 0\n");
	ok &= GL_CAT(out, caps->clip_control ? "#define HAS_CLIP_CONTROL 1\n" : "#define HAS_CLIP_CONTROL 0\n");

	/* (several shaders to a file) */
	switch (type)
	{
		case GL_VERTEX_SHADER:
			ok &= GL_CAT(out, "#define VERTEX_SHADER 1\n");
			break;
		case GL_GEOMETRY_SHADER:
			ok &= GL_CAT(out, "#define GEOMETRY_SHADER 1\n");
			break;
		case GL_FRAGMENT_SHADER:
			ok &= GL_CAT(out, "#define FRAGMENT_SHADER 1\n");
			break;
		default:
			break;
	}

	/* The entry point named main (and not main as main: the recursive
	 * macro breaks some Intel drivers) */
	if (strcmp(entry, "main") != 0)
	{
		ok &= GL_CAT(out, "#define ");
		ok &= GL_CAT(out, entry);
		ok &= GL_CAT(out, " main\n");
	}

	if (macro)
		ok &= GL_CAT(out, macro);

	return ok;
}

bool gs_gl_shader_source(gs_str_t* out, const gs_gl_shader_caps* caps, const char* entry, GLenum type,
	const char* code, const char* macro)
{
	return gl_header(out, caps, entry, type, macro) && (!code || GL_CAT(out, code));
}

/* "#define name value\n" onto macro */
static bool gl_macro(gs_str_t* macro, const char* name, int value)
{
	return GL_CAT(macro, "#define ") && GL_CAT(macro, name) && GL_CAT(macro, " ") && gs_str_cat_int(macro, value)
		&& GL_CAT(macro, "\n");
}

bool gs_gl_vs_source(gs_str_t* out, const gs_gl_shader_caps* caps, gs_hw_vs_selector sel, const char* code)
{
	log_cb(RETRO_LOG_INFO, "Compiling new vertex shader with selector 0x%X\n", (unsigned)sel.key);

	/* (the macros straight after the header, as gs_gl_shader_source puts
	 * them: no string of their own to grow) */
	return gl_header(out, caps, "vs_main", GL_VERTEX_SHADER, NULL) && gl_macro(out, "VS_FST", sel.fst)
		&& gl_macro(out, "VS_IIP", sel.iip) && gl_macro(out, "VS_POINT_SIZE", sel.point_size)
		&& gl_macro(out, "VS_EXPAND", (int)sel.expand) && GL_CAT(out, code);
}

void gs_gl_dynamic_key(const gs_hw_ps_selector* sel, gs_hw_vs_selector vs, u32 key[8])
{
	gs_dynamic_key_pack(sel, vs, key);
}

bool gs_gl_ps_source(gs_str_t* out, const gs_gl_shader_caps* caps, const gs_hw_ps_selector* sel, const char* code)
{
	bool ok;

	log_cb(RETRO_LOG_INFO, "Compiling new pixel shader with selector 0x%X%08X\n", (unsigned)sel->key_hi,
		(unsigned)sel->key_lo);

	ok = gl_header(out, caps, "ps_main", GL_FRAGMENT_SHADER, NULL);
#define GL_MACRO(name, field, bits) ok = ok && gl_macro(out, #name, (int)sel->field);
	GS_DYNAMIC_PS_FIELDS(GL_MACRO)
#undef GL_MACRO
	return ok && GL_CAT(out, code);
}

bool gs_gl_dynamic_sources(gs_str_t* vs, gs_str_t* ps, const gs_gl_shader_caps* caps, u32 iip, u32 expand,
	u32 date, const char* vs_code, const char* ps_code)
{
	char buf[128]; /* (a line is under 64) */
	u32 at = 0, place;
	bool ok;

	ok = gl_header(vs, caps, "vs_main", GL_VERTEX_SHADER, NULL) && gl_macro(vs, "VS_DYNAMIC", 1)
		&& gl_macro(vs, "VS_IIP", (int)iip) && gl_macro(vs, "VS_EXPAND", (int)expand) && GL_CAT(vs, vs_code);
	ok = ok && gl_header(ps, caps, "ps_main", GL_FRAGMENT_SHADER, NULL) && gl_macro(ps, "PS_DYNAMIC", 1)
		&& gl_macro(ps, "IF_IIP", (int)iip) && gl_macro(ps, "IF_PRIMID", date != 0)
		&& gl_macro(ps, "IF_DATE3", date == 2) && gl_macro(ps, "IF_ZCLAMP", date != 1);
#define GL_DYN(name, field, bits) \
	place = gs_dynamic_key_place(&at, bits); \
	sprintf(buf, "#define " #name " int((PsKey[%u] >> %uu) & %uu)\n", (unsigned)(place >> 5), (unsigned)(place & 31u), \
		(unsigned)((1u << bits) - 1u)); \
	ok = ok && GL_CAT(ps, buf);
	GS_DYNAMIC_PS_FIELDS(GL_DYN)
#undef GL_DYN
	return ok && GL_CAT(ps, ps_code);
}

u32 gs_gl_dynamic_date(u32 date)
{
	return (date == 1 || date == 2) ? 1u : (date == 3) ? 2u : 0u;
}
