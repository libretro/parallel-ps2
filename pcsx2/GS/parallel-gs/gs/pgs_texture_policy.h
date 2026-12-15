/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* How a draw's texture is cached and what of it is read
 * (pgs_texture_policy.c, was the middle of
 * GSInterface::drawing_kick_update_texture): whether it is held past the
 * render pass, and the CLAMP and TEX1 its upload is keyed on. Registers
 * are their 64 bits. */

#ifndef PGS_TEXTURE_POLICY_H_
#define PGS_TEXTURE_POLICY_H_

#include <stdint.h>

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

typedef struct pgs_texture_policy_input
{
	uint32_t feedback_mode;       /* PGS_FB_FEEDBACK_* */
	uint64_t prim;                /* PRIM */
	uint64_t frame;               /* the context's FRAME */
	uint64_t tex0;                /* the upload's TEX0 */
	int channel_shuffle;          /* the primitive is a channel shuffle */
	int parallelogram_candidate;  /* the last triangle looked like half a sprite */
	int potential_feedback;       /* the texture could straddle into a buffer */
	int disable_mipmaps;
	const int32_t *uv_bb;         /* the texels read, x y z w */
	const int32_t *bb;            /* the pixels drawn */
} pgs_texture_policy_input;

typedef struct pgs_texture_policy
{
	int long_term;           /* cached past the render pass */
	int track_source_pages;  /* not cached long term, but its pages checked for this pass's writes */
} pgs_texture_policy;

/* The policy, with @clamp (the context's in, the upload's out) narrowed to
 * what is read and normalised, and @tex1's levels cleared where mipmaps
 * are never read. */
void pgs_texture_cache_policy(const pgs_texture_policy_input *in, uint64_t *clamp, uint64_t *tex1,
	pgs_texture_policy *out);

#ifdef __cplusplus
}
}
#endif

#endif
