/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_SHADER_NAMES_H
#define GS_SHADER_NAMES_H

/* The convert shaders' entry points, in enum gs_shader_convert's order:
 * gs_shader_convert_name's, and tools/deko3d's, which is no part of the
 * core */
#define GS_SHADER_CONVERT_NAMES \
	"ps_copy", \
	"ps_convert_rgba8_16bits", \
	"ps_datm1", \
	"ps_datm0", \
	"ps_datm1_rta_correction", \
	"ps_datm0_rta_correction", \
	"ps_colclip_init", \
	"ps_colclip_resolve", \
	"ps_rta_correction", \
	"ps_rta_decorrection", \
	"ps_filter_transparency", \
	"ps_convert_float32_32bits", \
	"ps_convert_float32_32bits", \
	"ps_convert_float32_rgba8", \
	"ps_convert_float32_rgba8", \
	"ps_convert_float16_rgb5a1", \
	"ps_convert_rgba8_float32", \
	"ps_convert_rgba8_float24", \
	"ps_convert_rgba8_float16", \
	"ps_convert_rgb5a1_float16", \
	"ps_convert_rgba8_float32_biln", \
	"ps_convert_rgba8_float24_biln", \
	"ps_convert_rgba8_float16_biln", \
	"ps_convert_rgb5a1_float16_biln", \
	"ps_convert_float32_float24", \
	"ps_depth_copy", \
	"ps_downsample_copy", \
	"ps_convert_rgba_8i", \
	"ps_move_texels", \
	"ps_convert_clut_4", \
	"ps_convert_clut_8", \
	"ps_yuv", \
	"ps_rr5_depth_to_native"

#endif
