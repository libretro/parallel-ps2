/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* What a draw's registers make of its primitives (pgs_prim_state.c, was
 * GSInterface::drawing_kick_update_state and
 * drawing_kick_update_state_vector): the state vector, the template's
 * texture and state words, and the per-primitive record's base. Registers
 * are their 64 bits. */

#ifndef PGS_PRIM_STATE_H_
#define PGS_PRIM_STATE_H_

#include <stdint.h>
#include "shaders/data_structures.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* The registers a draw reads: its context's, then the global ones. */
typedef struct pgs_prim_regs
{
	uint64_t prim, test, alpha, fba, tex0, tex1, clamp, zbuf, frame;
	uint64_t texa, dthe, dimx, pabe, colclamp, scanmsk, fogcol;
} pgs_prim_regs;

/* The blend and combiner state the draw's pixels take. */
void pgs_state_vector_build(const pgs_prim_regs *regs, StateVector *state);

/* A textured draw's tex and tex2 words, for texture @tex_index (its
 * per-sample array and forced sample mapping as its info has them). */
void pgs_prim_texture_words(const pgs_prim_regs *regs, uint32_t tex_index, int per_sample, int force_sample_mapping,
	int disable_mipmaps, uint32_t *tex, uint32_t *tex2);

/* What the draw's state word says beyond the state vector's index
 * (@state_index): depth test and write, opaque (unless it blends from the
 * frame, tests destination alpha, can mask by the alpha test, or samples
 * its own frame or depth per pixel, @pixel_feedback), AA1, the scan mask,
 * perspective, Gouraud and fixed point. @aa1 and @scanmsk are set where
 * the draw takes them, @tall_scanmsk where a scan-masked box (y, w of
 * @bb) is over 400 lines tall. */
uint32_t pgs_prim_state_word(const pgs_prim_regs *regs, uint32_t state_index, int pixel_feedback, const int32_t *bb,
	int *aa1, int *scanmsk, int *tall_scanmsk);

/* The per-primitive record's part a state change decides. */
void pgs_prim_attribute_base(const pgs_prim_regs *regs, uint32_t tex, uint32_t tex2, uint32_t state,
	PrimitiveAttribute *base);

#ifdef __cplusplus
}
}
#endif

#endif
