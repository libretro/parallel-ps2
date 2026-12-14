/* SPDX-License-Identifier: GPL-3.0+ */
#ifndef GS_SPRITE_GRID_H
#define GS_SPRITE_GRID_H
#include "gs_vertex.h"

/* Verify a complete row-major affine grid before edge snapping. Shared
 * edges, attributes and index order must agree. Display transforms can
 * round an affine boundary by one GS subpixel. Reads existing vertices
 * directly: no allocation, staging, state mutation or callbacks. */
static int gs_sprite_grid_axis(unsigned p, unsigned t, unsigned p0,
 unsigned t0, unsigned p1, unsigned t1)
{
 int64_t error;
 if (p < p0 || p > p1 || t < t0 || t > t1 || p0 >= p1 || t0 >= t1)
  return 0;
 error = (int64_t)(p - p0) * (t1 - t0) -
  (int64_t)(t - t0) * (p1 - p0);
 return error >= -(int64_t)(t1 - t0) && error <= (int64_t)(t1 - t0);
}

static int gs_sprite_grid(const union gs_vertex *v, const uint16_t *indices,
 unsigned count)
{
 unsigned i, columns, rows, row, column;
 const struct gs_vertex_fields *first, *last;
 if (!v || !indices || count < 8 || (count & 1u)) return 0;
 first = &v[0].f;
 last = &v[count - 1].f;
 columns = 1;
 while (columns < count / 2 && v[columns * 2].f.XYZ.Y == first->XYZ.Y)
  columns++;
 if (columns < 2 || count / 2 % columns || count / 2 == columns) return 0;
 rows = count / 2 / columns;
 for (i = 0; i < count; i++)
 {
  const struct gs_vertex_fields *p = &v[i].f;
  if (indices[i] != i || memcmp(&p->RGBAQ, &first->RGBAQ, sizeof(p->RGBAQ)) ||
   p->XYZ.Z != first->XYZ.Z || p->FOG != first->FOG)
   return 0;
 }
 i = 0;
 for (row = 0; row < rows; row++)
 for (column = 0; column < columns; column++, i++)
 {
  const struct gs_vertex_fields *a = &v[i * 2].f, *b = &v[i * 2 + 1].f;
  const struct gs_vertex_fields *x, *y, *xb, *yb;
  x = &v[column * 2].f;
  y = &v[row * columns * 2].f;
  xb = &v[column * 2 + 1].f;
  yb = &v[row * columns * 2 + 1].f;
  if (a->XYZ.X >= b->XYZ.X || a->XYZ.Y >= b->XYZ.Y || a->U >= b->U || a->V >= b->V ||
   a->XYZ.X != x->XYZ.X || b->XYZ.X != xb->XYZ.X || a->U != x->U || b->U != xb->U ||
   a->XYZ.Y != y->XYZ.Y || b->XYZ.Y != yb->XYZ.Y || a->V != y->V || b->V != yb->V)
   return 0;
  /* The first row/column proves the affine axes. Every other edge is
   * checked against those below, so no per-vertex products/divisions. */
  if ((!row &&
   (!gs_sprite_grid_axis(a->XYZ.X, a->U, first->XYZ.X, first->U, last->XYZ.X, last->U) ||
    !gs_sprite_grid_axis(b->XYZ.X, b->U, first->XYZ.X, first->U, last->XYZ.X, last->U))) ||
   (!column &&
   (!gs_sprite_grid_axis(a->XYZ.Y, a->V, first->XYZ.Y, first->V, last->XYZ.Y, last->V) ||
    !gs_sprite_grid_axis(b->XYZ.Y, b->V, first->XYZ.Y, first->V, last->XYZ.Y, last->V))))
   return 0;
  if (column && (a->XYZ.X != v[i * 2 - 1].f.XYZ.X || a->U != v[i * 2 - 1].f.U)) return 0;
  if (row && (a->XYZ.Y != v[(i - columns) * 2 + 1].f.XYZ.Y ||
   a->V != v[(i - columns) * 2 + 1].f.V)) return 0;
 }
 return 1;
}
#endif
