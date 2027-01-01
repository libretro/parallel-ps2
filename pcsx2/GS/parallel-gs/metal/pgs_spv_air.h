/* SPDX-License-Identifier: LGPL-3.0+ */

#ifndef PGS_SPV_AIR_H_
#define PGS_SPV_AIR_H_

/* SPIR-V as a compiler writes it (glslang, through spirv-opt), translated
 * to a Metal library: what paraLLEl-GS's shaders are, the compute ones and
 * the scanout's vertex and fragment shaders. No Metal source and no
 * compiler: pgs_air_writer.c writes the library. MSVC C89. After
 * parallel-n64's spvg_air.h.
 *
 * It takes a module of one function in SSA form with any structured
 * control flow. Specialization constants are folded, one library per set of
 * values, and what they leave no way to is not in it.
 *
 * What it does not know makes it refuse, never write a wrong shader:
 * spvg_air_refused_at says where.
 *
 * Metal has one row of places for buffers, one for textures and one for
 * samplers, and no descriptor sets. They are given out here in the order of
 * set and binding, each to what this variant reads or writes, the push
 * constants' after the last buffer's; spvg_air_info says which got which.
 * An array of textures has a place for each of those that are read.
 *
 * A texel buffer is a buffer too, read a word at a time and taken apart
 * here. So its format has to be known (spvg_air_texel), and where it is
 * bound be a multiple of 4.
 *
 * A memory barrier that is no control barrier has no equal in Metal before
 * 3.2 where a threadgroup has more than one thread, and is left out there.
 *
 * A subgroup is a SIMD group. Its functions are of the threads of it that
 * are there, as in Vulkan.
 *
 * Between a vertex and a fragment shader, location L is user(locnL). A
 * vertex shader's position has its y turned over: it is up in Metal's clip
 * space and down in Vulkan's. */

#include <stddef.h>
#include <stdint.h>

#include "pgs_air_writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* a specialization constant's value */
typedef struct spvg_spec { uint32_t id, value; } spvg_spec;

/* what the texels of the buffer at a set and binding are: @components of
 * @bits (8, 16 or 32) each */
typedef struct spvg_air_texel
{
	uint16_t set, binding;
	uint8_t  bits, components, is_signed;
} spvg_air_texel;

enum
{
	SPVG_AIR_BUFFER = 0,        /* a storage buffer */
	SPVG_AIR_CONSTANTS,         /* a uniform buffer */
	SPVG_AIR_PUSH,              /* the push constants: a buffer */
	SPVG_AIR_TEXELS,            /* a texel buffer: a buffer */
	SPVG_AIR_TEXTURE,
	SPVG_AIR_SAMPLER            /* of the texture of the same set and binding */
};

typedef struct spvg_air_place
{
	uint16_t set, binding;
	uint8_t  kind;              /* SPVG_AIR_* */
	uint8_t  index;             /* in Metal's row of buffers, textures or samplers */
	uint8_t  is_written;
	uint8_t  is_array;          /* a texture of layers */
} spvg_air_place;

#define SPVG_AIR_MAX_PLACES 64

typedef struct spvg_air_info
{
	unsigned stage;             /* 0 vertex, 4 fragment, 5 compute */
	uint32_t local_size[3];     /* threads in a threadgroup */
	unsigned uses_simd;         /* what the shader does depends on how many lanes a SIMD group has */
	unsigned n_places;
	spvg_air_place places[SPVG_AIR_MAX_PLACES];
} spvg_air_info;

/* What a library kept on disk was written by: another number whenever what
 * the translator writes changes. */
#define SPVG_AIR_WRITES 1u

/* Bytes of scratch a translation needs: allocated once by the caller. */
size_t spvg_air_scratch_size(void);

/* 0 on success, the library in @out (grown as needed, kept for reuse) and
 * what it takes in @info.
 * @system: AIR_MACOS_11 or AIR_IOS_14. @simd_width: the most lanes a SIMD
 * group has on the device.
 * @specs: the specialization constants that do not keep their defaults. */
int spvg_air_from_spirv(void *scratch, const uint32_t *words, unsigned count, int system, unsigned simd_width,
		const spvg_spec *specs, unsigned n_specs, const spvg_air_texel *texels, unsigned n_texels,
		spvg_air_info *info, air_blob *out);

/* The source line that refused the last module given @scratch, and the
 * SPIR-V opcode it was at (0: none). */
int spvg_air_refused_at(const void *scratch, unsigned *opcode);

#ifdef __cplusplus
}
#endif

#endif
