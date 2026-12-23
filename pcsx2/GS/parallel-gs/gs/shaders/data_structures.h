/* SPDX-FileCopyrightText: 2024 Arntzen Software AS */
/* SPDX-FileContributor: Hans-Kristian Arntzen */
/* SPDX-FileContributor: Runar Heyer */
/* SPDX-License-Identifier: LGPL-3.0+ */

#ifndef DATA_STRUCTURES_H_
#define DATA_STRUCTURES_H_

/* Header which is shared between CPU and GPU. */

#ifdef __cplusplus
#include <stdint.h>
#define CONSTEXPR static constexpr
#define PGS_CONST(name, value) static constexpr int name = value;
namespace ParallelGS {

/* GLSL's vector types as plain aggregates, for the half of this header that
 * is compiled as C++. Same scalars in the same order, so every struct below
 * keeps the layout the shader bank was compiled against -- the bank ships
 * precompiled, so a field moving here would corrupt draws with no compile
 * error anywhere. tests/pgs/pgs_layout_check.cpp pins the sizes and offsets.
 *
 * They carry no operators on purpose: anything arithmetic on a pair goes
 * through the kernels in pgs_vertex_kernels.h, which say what they do to
 * both halves. */
/* GLSL spells the 32-bit unsigned scalar this way. */
typedef uint32_t uint;

struct ivec2 { int32_t x, y; };
struct ivec3 { int32_t x, y, z; };
struct ivec4 { int32_t x, y, z, w; };
struct uvec2 { uint32_t x, y; };
struct uvec4 { uint32_t x, y, z, w; };
struct vec2 { float x, y; };
struct vec4 { float x, y, z, w; };
struct u16vec2 { uint16_t x, y; };
struct i16vec4 { int16_t x, y, z, w; };
#define PGS_U16VEC2 u16vec2
#define PGS_I16VEC4 i16vec4
#define PGS_DEVICE_ADDRESS uint64_t /* (VkDeviceAddress) */

#elif defined(__STDC__) || defined(_MSC_VER)
/* The same, for the core's C: the vector types as the C++ half has them,
 * every struct below named by a typedef, and the constants as unused-safe
 * statics. (GLSL compilers define neither of the two above; the shader
 * half below is untouched.) */
#include <stdint.h>
#include <boolean.h>
/* (an enum: a constant expression in C89, usable as a case label or an
 * array size, which a static const is not) */
#define PGS_CONST(name, value) enum { name = (value) };
typedef uint32_t uint;
typedef struct ivec2 { int32_t x, y; } ivec2;
typedef struct ivec3 { int32_t x, y, z; } ivec3;
typedef struct ivec4 { int32_t x, y, z, w; } ivec4;
typedef struct uvec2 { uint32_t x, y; } uvec2;
typedef struct uvec4 { uint32_t x, y, z, w; } uvec4;
typedef struct vec2 { float x, y; } vec2;
typedef struct vec4 { float x, y, z, w; } vec4;
typedef struct u16vec2 { uint16_t x, y; } u16vec2;
typedef struct i16vec4 { int16_t x, y, z, w; } i16vec4;
#define PGS_U16VEC2 u16vec2
#define PGS_I16VEC4 i16vec4
#define PGS_DEVICE_ADDRESS uint64_t
typedef struct PrimitiveSetup PrimitiveSetup;
typedef struct TransformedAttributes TransformedAttributes;
typedef struct VertexPosition VertexPosition;
typedef struct VertexAttribute VertexAttribute;
typedef struct PrimitiveAttribute PrimitiveAttribute;
typedef struct CLUTDescriptor CLUTDescriptor;
typedef struct TexInfo TexInfo;
typedef struct GlobalConstants GlobalConstants;
typedef struct StateVector StateVector;
typedef struct LocalDataStructure LocalDataStructure;
typedef struct TransferDescriptor TransferDescriptor;
typedef struct LinkedVRAMCopyWrite LinkedVRAMCopyWrite;
typedef struct SingleSampleHeuristic SingleSampleHeuristic;
typedef struct ShadingDescriptor ShadingDescriptor;
typedef struct ShadingVariant ShadingVariant;
#else
#define CONSTEXPR const
#define PGS_CONST(name, value) const int name = value;
#define VkDeviceAddress uvec2
#define PGS_DEVICE_ADDRESS VkDeviceAddress
#ifdef PGS_NO_16BIT
/* The same bytes as words; pgs_uv() and pgs_bb16() unpack them to */
/* uvec2 and ivec4. */
#define PGS_U16VEC2 uint
#define PGS_I16VEC4 uvec2
#define PGS_UV uvec2
#define pgs_uv(v) uvec2((v) & 0xffffu, (v) >> 16u)
#define pgs_bb16(v) ivec4(bitfieldExtract(ivec2(v), 0, 16), bitfieldExtract(ivec2(v), 16, 16)).xzyw
#else
#define PGS_U16VEC2 u16vec2
#define PGS_I16VEC4 i16vec4
#define PGS_UV u16vec2
#define pgs_uv(v) (v)
#define pgs_bb16(v) (v)
#endif
#endif

PGS_CONST(PGS_SUBPIXEL_BITS, 4)
PGS_CONST(PGS_SUBPIXELS, 1 << PGS_SUBPIXEL_BITS)

/* Allows us to interpolate and test rasterization with 1/8th pixel precision. */
/* Can allow for 8x upscale. */
PGS_CONST(PGS_RASTER_SUBSAMPLE_BITS, 3)
PGS_CONST(PGS_RASTER_SUBPIXELS, 1 << PGS_RASTER_SUBSAMPLE_BITS)

/* Used for triangle setup. Quantize the equations since we will never evaluate at full 16x grid. */
PGS_CONST(PGS_SUBPIXEL_QUANTIZE_BITS, PGS_SUBPIXEL_BITS - PGS_RASTER_SUBSAMPLE_BITS)
PGS_CONST(PGS_SUBPIXELS_RASTER_QUANTIZE, 1 << PGS_SUBPIXEL_QUANTIZE_BITS)

struct PrimitiveSetup
{
	ivec3 a; float inv_area;
	ivec3 b; float error_i;
	ivec3 c; float error_j;
	ivec4 bb; /* Also serves as scissor. */
	uvec4 z; /* Pack it here since we need to read it in early-Z. Better for cache. */
};

/* Each primitive's attribute setup consumes 64 bytes. */
/* Quite compact and nice cache line alignment. */
struct TransformedAttributes
{
	vec4 stqf0;
	vec4 stqf1;
	vec4 stqf2;
	uint rgba0;
	uint rgba1;
	uint rgba2;
	uint padding;
};

/* Affects rasterization. */
struct VertexPosition
{
	ivec2 pos; uint z; int padding;
};

/* Varyings, not accessed until we need to actually shade. */
struct VertexAttribute
{
	vec2 st;
	float q;
	uint rgba;
	float fog;
	PGS_U16VEC2 uv;
};

/* Primitive attributes which affect the entire primitive like state index / texture indices / etc. */
struct PrimitiveAttribute
{
	PGS_I16VEC4 bb; /* Scissor */
	uint state;
	uint tex;
	uint tex2;
	uint alpha;
	uint fbmsk;
	uint fogcol;
};

struct CLUTDescriptor
{
	uint tex_format;
	uint format;
	uint base_pointer;
	uint instance;
	uint csm;
	uint co_uv;
	uint cbw;
	uint csa;
	uint csm2_x_bias;
	uint csm1_reference_base;
	uint csm1_mask;
	uint padding;
	/* With csm1_mask set, the column of each of the 16 entries, a byte each */
	/* counted from csm2_x_bias. */
	uvec4 csm2_x_offsets;
};

struct TexInfo
{
	vec4 sizes;
	vec4 region;
	vec2 bias;
	int arrayed;
	int flags;
};

/* Without descriptor indexing, a render pass's textures are this many */
/* bindings of a fixed array. */
#define PGS_FIXED_TEXTURES 12

PGS_CONST(TEX_INFO_FORCE_SAMPLE_MAPPING, 0x1)
PGS_CONST(TEX_INFO_LONG_TERM_REFERENCE, 0x2)

PGS_CONST(PGS_FB_SWIZZLE_WIDTH_LOG2, 3)
PGS_CONST(PGS_FB_SWIZZLE_HEIGHT_LOG2, 3)
PGS_CONST(PGS_FB_SWIZZLE_WIDTH, 1 << PGS_FB_SWIZZLE_WIDTH_LOG2)
PGS_CONST(PGS_FB_SWIZZLE_HEIGHT, 1 << PGS_FB_SWIZZLE_HEIGHT_LOG2)
PGS_CONST(PGS_FB_SWIZZLE_BLOCK_SIZE, PGS_FB_SWIZZLE_WIDTH * PGS_FB_SWIZZLE_HEIGHT)

PGS_CONST(PGS_BLOCK_ALIGNMENT_WORDS, 64)
PGS_CONST(PGS_PAGE_ALIGNMENT_WORDS, 2048)
PGS_CONST(PGS_BLOCK_ALIGNMENT_BYTES, PGS_BLOCK_ALIGNMENT_WORDS * 4)
PGS_CONST(PGS_PAGE_ALIGNMENT_BYTES, PGS_PAGE_ALIGNMENT_WORDS * 4)
PGS_CONST(PGS_BLOCKS_PER_PAGE, PGS_PAGE_ALIGNMENT_WORDS / PGS_BLOCK_ALIGNMENT_WORDS)
PGS_CONST(PGS_CLUT_SIZE, 1024)
PGS_CONST(PGS_CLUT_INSTANCES, 1024)

/* FBW / TBW, etc. Basically intended to match page width, */
/* but edge case for tiny formats like PSMT4, etc. */
PGS_CONST(PGS_BUFFER_WIDTH_SCALE, 64)

struct GlobalConstants
{
	ivec2 base_pixel;
	int coarse_primitive_list_stride;
	int coarse_fb_width;
	int coarse_tile_size_log2;
	int fb_color_page;
	int fb_depth_page;
	int fb_page_stride;
	int bindless_base;
};

struct StateVector
{
	uint combiner;
	uint blend_mode;
	uvec2 dimx;
};

struct LocalDataStructure
{
	uint page_width;
	uint page_height;
	uint block_width;
	uint block_height;
	uint column_height;

	uint page_width_log2;
	uint page_height_log2;
	uint block_width_log2;
	uint block_height_log2;
	uint column_height_log2;
};

struct TransferDescriptor
{
	uint source_addr;
	uint source_stride;
	uint dest_addr;
	uint dest_stride;
	uint source_x;
	uint source_y;
	uint dest_x;
	uint dest_y;
	uint width;
	uint height;
	uint host_offset_qwords;
	uint dispatch_order;
	PGS_DEVICE_ADDRESS source_bda;
	uint source_size;
	uint source_psm;
};

#define PGS_LINKED_VRAM_COPY_WRITE_LIST_OFFSET 4096
#define PGS_VALID_PAGE_COPY_WRITE_OFFSET 256
PGS_CONST(LINKED_VRAM_COPY_DISPATCH_ORDER_OFFSET, 22)
PGS_CONST(LINKED_VRAM_COPY_DISPATCH_ORDER_BITS, 10)
struct LinkedVRAMCopyWrite
{
	uint write_mask;
	uint next;
};

struct SingleSampleHeuristic
{
	uvec4 single_sample_fixup_indirect;
	uint active_depth_range_mask_atomic[8];
	uint depth_range_offset[256];
};

struct ShadingDescriptor
{
	ivec2 snap_raster_mask;
	uint color_preserve_samples;
	uint lo_primitive_index;
	uint hi_primitive_index;
	uint fb_index_depth_offset;
};

/* What the dynamic ubershader reads in place of its specialisation */
/* constants 2, 3, 5, 6 and 7, after the ShadingDescriptor. */
struct ShadingVariant
{
	uint fb_fmt;
	uint zb_fmt;
	uint flags;
	uint feedback_psm;
	uint feedback_cpsm;
};

/* PrimitiveAttribute::state */
/* If set, performs a greater-than or greater-or-equals test. If false, depth test always passes. */
PGS_CONST(STATE_BIT_Z_TEST, 12)
/* If set, writes depth if pixel tests pass. Can be used with Z_TEST = false. */
PGS_CONST(STATE_BIT_Z_WRITE, 13)
/* If opaque, the pixel is considered opaque and early ZS update is considered safe. */
/* An opaque pixel cannot blend or perform alpha testing. */
PGS_CONST(STATE_BIT_OPAQUE, 14)
PGS_CONST(STATE_BIT_PARALLELOGRAM, 15)
PGS_CONST(STATE_BIT_MULTISAMPLE, 16)
PGS_CONST(STATE_BIT_Z_TEST_GREATER, 17)
PGS_CONST(STATE_BIT_PERSPECTIVE, 18)
PGS_CONST(STATE_BIT_IIP, 19)
PGS_CONST(STATE_BIT_FIX, 20)
PGS_CONST(STATE_BIT_SPRITE, 21)
PGS_CONST(STATE_BIT_LINE, 22)
PGS_CONST(STATE_BIT_SCANMSK_EVEN, 23)
PGS_CONST(STATE_BIT_SCANMSK_ODD, 24)
PGS_CONST(STATE_BIT_SNAP_RASTER, 25)
PGS_CONST(STATE_BIT_SNAP_ATTRIBUTE, 26)
PGS_CONST(STATE_PARALLELOGRAM_PROVOKING_OFFSET, 27)
PGS_CONST(STATE_PARALLELOGRAM_PROVOKING_COUNT, 2)
PGS_CONST(STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET, 29)
PGS_CONST(STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT, 3)

PGS_CONST(ZTST_GEQUALS, 0)
PGS_CONST(ZTST_GREATER, 1)

PGS_CONST(STATE_INDEX_BIT_OFFSET, 0)
PGS_CONST(STATE_INDEX_BIT_COUNT, 12)
/* --- */

/* PrimitiveAttribute::tex */
PGS_CONST(TEX_TEXTURE_INDEX_OFFSET, 0)
PGS_CONST(TEX_TEXTURE_INDEX_BITS, 16)
PGS_CONST(SAMPLER_NEAREST, 0)
PGS_CONST(SAMPLER_LINEAR, 1)
PGS_CONST(SAMPLER_COUNT, 2)
PGS_CONST(TEX_SAMPLER_MAG_LINEAR_BIT, 1 << 16)
PGS_CONST(TEX_SAMPLER_MIN_LINEAR_BIT, 1 << 17)
PGS_CONST(TEX_SAMPLER_MIPMAP_LINEAR_BIT, 1 << 18)
PGS_CONST(TEX_SAMPLER_CLAMP_S_BIT, 1 << 19)
PGS_CONST(TEX_SAMPLER_CLAMP_T_BIT, 1 << 20)
PGS_CONST(TEX_MAX_MIP_LEVEL_OFFSET, 21)
PGS_CONST(TEX_MAX_MIP_LEVEL_BITS, 3)
PGS_CONST(TEX_PER_SAMPLE_BIT, 1 << 24)
PGS_CONST(TEX_SAMPLE_MAPPING_BIT, 1 << 25)
PGS_CONST(TEX_SAMPLE_RESOLVED_BIT, 1 << 26)
/* --- */

/* PrimitiveAttribute::tex2 */
PGS_CONST(TEX2_FIXED_LOD_OFFSET, 0)
PGS_CONST(TEX2_FIXED_LOD_BITS, 1)
PGS_CONST(TEX2_L_OFFSET, 1)
PGS_CONST(TEX2_L_BITS, 2)
PGS_CONST(TEX2_K_OFFSET, 3)
PGS_CONST(TEX2_K_BITS, 12)
PGS_CONST(TEX2_FEEDBACK_AEM_OFFSET, 15)
PGS_CONST(TEX2_FEEDBACK_TA0_OFFSET, 16)
PGS_CONST(TEX2_FEEDBACK_TA1_OFFSET, 24)
/* --- */

/* PrimitiveAttribute::alpha */
PGS_CONST(ALPHA_AREF_OFFSET, 0)
PGS_CONST(ALPHA_AREF_BITS, 8)
PGS_CONST(ALPHA_AFIX_OFFSET, 8)
PGS_CONST(ALPHA_AFIX_BITS, 8)
/* --- */

/* StateVector::combiner */
PGS_CONST(COMBINER_MODE_OFFSET, 0)
PGS_CONST(COMBINER_MODE_BITS, 2)
PGS_CONST(COMBINER_MODULATE, 0)
PGS_CONST(COMBINER_DECAL, 1)
PGS_CONST(COMBINER_HIGHLIGHT, 2)
PGS_CONST(COMBINER_HIGHLIGHT2, 3)
PGS_CONST(COMBINER_TME_BIT, 1 << 2)
PGS_CONST(COMBINER_FOG_BIT, 1 << 3)
PGS_CONST(COMBINER_TCC_BIT, 1 << 4)
/* --- */

/* StateVector::blend_mode */
PGS_CONST(BLEND_MODE_ATE_BIT, 1 << 1)
PGS_CONST(BLEND_MODE_ATE_MODE_OFFSET, 2)
PGS_CONST(BLEND_MODE_ATE_MODE_BITS, 3)
PGS_CONST(BLEND_MODE_AFAIL_MODE_OFFSET, 5)
PGS_CONST(BLEND_MODE_AFAIL_MODE_BITS, 2)
PGS_CONST(BLEND_MODE_DATE_BIT, 1 << 7)
PGS_CONST(BLEND_MODE_DATM_BIT, 1 << 8)
PGS_CONST(BLEND_MODE_ABE_BIT, 1 << 9)
PGS_CONST(BLEND_MODE_PABE_BIT, 1 << 10)
PGS_CONST(BLEND_MODE_A_MODE_OFFSET, 11)
PGS_CONST(BLEND_MODE_A_MODE_BITS, 2)
PGS_CONST(BLEND_MODE_B_MODE_OFFSET, 13)
PGS_CONST(BLEND_MODE_B_MODE_BITS, 2)
PGS_CONST(BLEND_MODE_C_MODE_OFFSET, 15)
PGS_CONST(BLEND_MODE_C_MODE_BITS, 2)
PGS_CONST(BLEND_MODE_D_MODE_OFFSET, 17)
PGS_CONST(BLEND_MODE_D_MODE_BITS, 2)
PGS_CONST(BLEND_MODE_COLCLAMP_BIT, 1 << 19)
PGS_CONST(BLEND_MODE_FB_ALPHA_BIT, 1 << 20)
PGS_CONST(BLEND_MODE_DTHE_BIT, 1 << 21)
/* --- */

/* PSM */
PGS_CONST(PSMCT32, 0x00)
PGS_CONST(PSMCT24, 0x01)
PGS_CONST(PSMCT16, 0x02)
PGS_CONST(PSMCT16S, 0x0a)
PGS_CONST(PSMT8, 0x13)
PGS_CONST(PSMT4, 0x14)
PGS_CONST(PSMT8H, 0x1b)
PGS_CONST(PSMT4HL, 0x24)
PGS_CONST(PSMT4HH, 0x2c)
PGS_CONST(PSMZ32, 0x30)
PGS_CONST(PSMZ24, 0x31)
PGS_CONST(PSMZ16, 0x32)
PGS_CONST(PSMZ16S, 0x3a)
PGS_CONST(PS_GPU24, 0x12) /* Only used by CRTC? */
/* --- */

/* XDIR */
PGS_CONST(HOST_TO_LOCAL, 0)
PGS_CONST(LOCAL_TO_HOST, 1)
PGS_CONST(LOCAL_TO_LOCAL, 2)
PGS_CONST(TRX_DEACTIVATED, 3)
/* --- */

/* BLEND */
PGS_CONST(BLEND_RGB_SOURCE, 0)
PGS_CONST(BLEND_RGB_DEST, 1)
PGS_CONST(BLEND_RGB_ZERO, 2)
PGS_CONST(BLEND_RGB_RESERVED, 3)

PGS_CONST(BLEND_ALPHA_SOURCE, 0)
PGS_CONST(BLEND_ALPHA_DEST, 1)
PGS_CONST(BLEND_ALPHA_FIX, 2)
PGS_CONST(BLEND_ALPHA_RESERVED, 3)
/* --- */

/* ATST */
PGS_CONST(ATST_NEVER, 0)
PGS_CONST(ATST_ALWAYS, 1)
PGS_CONST(ATST_LESS, 2)
PGS_CONST(ATST_LEQUAL, 3)
PGS_CONST(ATST_EQUAL, 4)
PGS_CONST(ATST_GEQUAL, 5)
PGS_CONST(ATST_GREATER, 6)
PGS_CONST(ATST_NOTEQUAL, 7)
/* --- */

/* AFAIL */
PGS_CONST(AFAIL_KEEP, 0)
PGS_CONST(AFAIL_FB_ONLY, 1)
PGS_CONST(AFAIL_ZB_ONLY, 2)
PGS_CONST(AFAIL_RGB_ONLY, 3)
/* --- */

#define BINDING_VRAM 0
#define BINDING_COARSE_TILE_LIST 1
#define BINDING_CONSTANTS 2
#define BINDING_COARSE_PRIMITIVE_COUNT 3
#define BINDING_PRIMITIVE_SETUP 4
#define BINDING_VERTEX_POSITION 5
#define BINDING_VERTEX_ATTRIBUTES 6
#define BINDING_TRANSFORMED_ATTRIBUTES 7
#define BINDING_PRIMITIVE_ATTRIBUTES 8
#define BINDING_STATE_VECTORS 9
#define BINDING_FIXED_RCP_LUT 10
#define BINDING_FLOAT_RCP_LUT 11

#define BINDING_SAMPLER_BASE 12
#define BINDING_SAMPLER_NEAREST 12
#define BINDING_SAMPLER_LINEAR 13
#define BINDING_SAMPLER_COUNT 2

#define BINDING_CLUT 14
#define BINDING_TEXTURE_INFO 15


/* (sampler_feedback.comp without buffer device addresses) */
#define BINDING_ANALYSIS_DISPATCHES 16
#define BINDING_ANALYSIS_LISTS 17
#define BINDING_SINGLE_SAMPLE_HEURISTIC 20
#define BINDING_OPAQUE_FBMASKS 21
#define BINDING_PHASE_LUT 22

#define DESCRIPTOR_SET_IMAGES 1
#define DESCRIPTOR_SET_WORKGROUP_LIST 2

PGS_CONST(VARIANT_FLAG_FEEDBACK_BIT, 1 << 0)
PGS_CONST(VARIANT_FLAG_HAS_AA1_BIT, 1 << 1)
PGS_CONST(VARIANT_FLAG_HAS_SCANMSK_BIT, 1 << 2)
PGS_CONST(VARIANT_FLAG_HAS_PRIMITIVE_RANGE_BIT, 1 << 3)
PGS_CONST(VARIANT_FLAG_HAS_SUPER_SAMPLE_REFERENCE_BIT, 1 << 4)
PGS_CONST(VARIANT_FLAG_FEEDBACK_DEPTH_BIT, 1 << 5)
PGS_CONST(VARIANT_FLAG_HAS_TEXTURE_ARRAY_BIT, 1 << 6)

#ifdef __cplusplus
}
#endif

#endif
