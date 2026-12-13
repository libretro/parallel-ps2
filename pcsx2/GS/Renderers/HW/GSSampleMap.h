/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef GS_SAMPLE_MAP_H
#define GS_SAMPLE_MAP_H

/* The sample map shifts a divided texture coordinate with derivatives.
 * That shift is exact only for affine coordinates. GS sprites use the
 * second vertex's Q throughout; fixed UV and constant-Q triangles are
 * affine too. Perspective triangles use the ordinary texture sampler. */
static __inline int gs_sample_map_affine(int sprite, int fixed_uv, int constant_q)
{
	return sprite || fixed_uv || constant_q;
}
#endif
