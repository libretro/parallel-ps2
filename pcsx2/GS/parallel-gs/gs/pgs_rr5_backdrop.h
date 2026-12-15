/* SPDX-License-Identifier: LGPL-3.0+ */

/* Ridge Racer V's backdrop on a widened field (pgs_rr5_backdrop.c, was
 * part of GSInterface::drawing_kick_append): its triangles span the
 * game's six columns of a repeating texture; widened, they are spread
 * over @columns of them (the screen's aspect) and cut along each
 * column's edges, so every piece samples one repeat. */

#ifndef PGS_RR5_BACKDROP_H_
#define PGS_RR5_BACKDROP_H_

#include <stdint.h>
#include "shaders/data_structures.h"

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

/* At most this many triangles per column: a triangle cut twice is a
 * pentagon. */
#define PGS_RR5_BACKDROP_TILE_TRIANGLES 3

typedef struct pgs_rr5_backdrop
{
	VertexPosition pos[3];
	VertexAttribute attr[3];  /* T the column phase times Q */
	float columns;
	float max_phase;
	int first_tile;           /* the tiles are first_tile up to max_phase, below columns */
} pgs_rr5_backdrop;

/* The triangle @pos @attr spread over @columns (more than six; @pal the
 * PAL layout, which spans six). */
void pgs_rr5_backdrop_prepare(const VertexPosition *pos, const VertexAttribute *attr, float columns, int pal,
	pgs_rr5_backdrop *bd);

/* The pieces of it in column @tile, as triangles of three vertices in
 * @pos @attr (each PGS_RR5_BACKDROP_TILE_TRIANGLES * 3 long), with T
 * back in the texture's repeat. Pieces with no area are left out.
 * Returns the number of triangles. */
unsigned pgs_rr5_backdrop_tile(const pgs_rr5_backdrop *bd, int tile, VertexPosition *pos, VertexAttribute *attr);

#ifdef __cplusplus
}
}
#endif

#endif
