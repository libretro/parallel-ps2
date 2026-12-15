/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* The pipeline variants built ahead of the first frames (pgs_prebuild.c,
 * was the variant lists and loops of GSRenderer::kick_compilation_tasks):
 * each as the specialisation constants its dispatch sets, and whether
 * the frames wait for it. MSVC C89. */

#ifndef PGS_PREBUILD_H_
#define PGS_PREBUILD_H_

#include <stdint.h>

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* An ubershader variant: its eight specialisation constants (sampling
 * rate X and Y, colour and depth PSM, VRAM mask, VARIANT_FLAG_*,
 * feedback PSM and CPSM), and @small: built before the first frame (the
 * plain variants nearly every draw takes) rather than behind it. */
typedef struct pgs_ubershader_variant
{
	uint32_t spec[8];
	int small;
} pgs_ubershader_variant;

/* The most there are at one sampling rate. */
#define PGS_UBERSHADER_VARIANTS_MAX (13 * 8 * 9 * 4)

/* The ubershader variants at sampling rate 2^@sample_x_log2 by
 * 2^@sample_y_log2 in @vram_mask's memory: every common colour and depth
 * format with AA1, SCANMSK and feedback (from formats that share the
 * colour's swizzle) on or off; at a super-sampled rate, the texture
 * array and the pass's single-sample dispatch as well, and at the native
 * rate the super-sample reference where the pass can super-sample.
 * Written to @out in the order they are built; returns how many. */
uint32_t pgs_ubershader_variants(uint32_t sample_x_log2, uint32_t sample_y_log2, uint32_t vram_mask,
	int can_super_sample, pgs_ubershader_variant *out);

/* Another program's variant: its specialisation constants (those its
 * dispatch sets), and @program: which of the program's builds (the
 * upload's plain or super-sampled one) or, for binning, the
 * hierarchical binning size its subgroup setup takes. All are built
 * before the first frame. */
typedef struct pgs_pipeline_variant
{
	uint32_t spec[8];
	uint32_t program;
} pgs_pipeline_variant;

/* The VRAM copy shader (constants 0-6), in @vram_mask's memory, super-
 * sampling possible or not (@super_sample): host transfers and local
 * copies of each format, their first pass and the copy, and a local
 * copy's dynamic-source variant (@dynamic_source, its source format).
 * @out holds PGS_COPY_VARIANTS_MAX. */
#define PGS_COPY_VARIANTS_MAX (2 * 14 * 3)
uint32_t pgs_copy_variants(uint32_t vram_mask, int super_sample, uint32_t dynamic_source, pgs_pipeline_variant *out);

/* The texture upload shaders (constants 0-3): each format with its
 * palette's, reading a page (@page_mask) or all memory (@vram_mask), on
 * both builds, with indirection or without. */
#define PGS_UPLOAD_VARIANTS_MAX (18 * 2 * 2 * 2)
uint32_t pgs_upload_variants(uint32_t page_mask, uint32_t vram_mask, pgs_pipeline_variant *out);

/* The binning shader (constants 1-4): flat and hierarchical (2 and 4),
 * native and super-sampled, every power-of-two shared size, feedback or
 * not. */
#define PGS_BINNING_VARIANTS_MAX (3 * 2 * 7 * 2)
uint32_t pgs_binning_variants(pgs_pipeline_variant *out);

#ifdef __cplusplus
}
}
#endif

#endif
