/* The sample map's rows for a field shown whole.
 *
 * A game that draws fields puts every second one half a line down, and a
 * sprite that takes two texel rows a line gives one row to each field:
 * the field on whole lines reads the rows at its lines' positions, the
 * other the rows half a line below them. Shown non-interlaced, with both
 * fields on the whole lines, the second field's rows are never read.
 *
 * Drawn at scale, the rows of fragments between two lines are where the
 * second field's lines lie. The sample map then takes its native pixels
 * half a line tall (the offset of its grid 4096 up, tfx's NativeOffset),
 * and the sprite's edges sit on half lines (gs_sprite_snap_edge_half).
 *
 * Pinned here, at 2x, 4x and 8x, for sprites whose edges sit on whole and
 * on half lines: every row of fragments the sprite covers reads the row
 * the field owning that half line reads, all the sprite's rows are read
 * and none outside them; with whole-line pixels the second field's rows
 * are left out. The half-line edge is the next half line at or past the
 * coordinate, and the whole-line edge where the two agree.
 *
 * Build and run, from tests/gssamplemap:
 *   cc -O2 -std=c89 -pedantic -Wall -I../../pcsx2/GS/Renderers/HW \
 *      half_rows.c ../../pcsx2/GS/Renderers/HW/GSSpriteSnap.c -o half_rows -lm
 *   ./half_rows
 */
#include <math.h>
#include <stdio.h>

#include "GSSpriteSnap.h"

/* The texel row a fragment row reads: the coordinate at the first row of
 * fragments of its native pixel, `tall` fragments tall. v runs two rows a
 * line from the sprite's top edge y0 (1/16 line). */
static int row_of(int f, int s, int y0, int v0, double tall)
{
   const double frag = f + 0.5;
   const double v = v0 + (frag / s - y0 / 16.0) * 2.0;
   const double d = floor(frag / tall) * tall + 0.5 - frag;
   return (int)floor(v + d * 2.0 / s + 1e-9);
}

static int check(int s, int y0, int y1, int v0)
{
   const int ny0 = gs_sprite_snap_edge_half(y0, 0);
   const int ny1 = gs_sprite_snap_edge_half(y1, 0);
   const int rows = (ny1 - ny0) / 8; /* half lines covered */
   int f, bad = 0, seen = 0, odd_whole = 0, last = -1;

   for (f = ny0 * s / 16; f < ny1 * s / 16; f++)
   {
      /* the half line the fragment row lies in, and what its field reads */
      const int h = (int)floor((f + 0.5) / (s / 2.0));
      const int want = (int)floor(v0 + (h * 8 - y0) / 16.0 * 2.0 + 1e-9);
      const int got = row_of(f, s, y0, v0, s / 2.0);
      const int whole = row_of(f, s, y0, v0, (double)s);
      if (got != want)
         bad++;
      if (got != last)
      {
         seen++;
         last = got;
      }
      if (whole != want)
         odd_whole++;
   }
   if (bad || seen != rows)
   {
      printf("  scale %d, lines %g to %g: %d fragment rows off, %d of %d rows read\n", s, y0 / 16.0, y1 / 16.0, bad, seen, rows);
      return 1;
   }
   if (!odd_whole)
   {
      printf("  scale %d, lines %g to %g: whole-line pixels should leave rows out\n", s, y0 / 16.0, y1 / 16.0);
      return 1;
   }
   return 0;
}

int main(void)
{
   static const int scales[] = { 2, 4, 8 };
   /* top and bottom edges, 1/16 line: on whole lines and on half lines */
   static const int edges[][2] = { { 960, 1056 }, { 968, 1056 }, { 960, 1048 }, { 968, 1064 } };
   unsigned i, j;
   int v, fail = 0;

   for (i = 0; i < sizeof(scales) / sizeof(scales[0]); i++)
      for (j = 0; j < sizeof(edges) / sizeof(edges[0]); j++)
         fail += check(scales[i], edges[j][0], edges[j][1], 130);

   for (v = 0; v < 4096; v++)
   {
      const int h = gs_sprite_snap_edge_half(v, 0);
      if (h < v || h - v > 7 || (h & 7) || ((v & 15) == 0 && h != gs_sprite_snap_edge(v, 0)) || gs_sprite_snap_edge(v, 0) < h)
      {
         printf("  the half-line edge of %d is %d\n", v, h);
         fail++;
         break;
      }
   }
   if (gs_sprite_snap_edge_half(0xffff, 0) > 0xffff || (gs_sprite_snap_edge_half(0xffff, 0) & 7))
   {
      printf("  the half-line edge leaves the window\n");
      fail++;
   }

   printf("half rows: %s\n", fail ? "FAIL" : "ok");
   return fail ? 1 : 0;
}
