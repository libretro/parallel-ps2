/*
 * The sources a frame ends with (GSTargetBudget.c, gs_source_trim_age):
 * past what the cache keeps, the oldest go, a whole age at a time, until
 * no more than it keeps are left - but never one used in the frame just
 * ended, however many those are. The pool holds 384 and a draw whose
 * source finds none left goes without, so a game streaming a new texture
 * every few draws must end each frame with room for the next.
 */

#include <stdio.h>
#include <string.h>

#include "../../pcsx2/GS/Renderers/HW/GSTargetBudget.c"

static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("  FAIL: %s\n", m); fails++; } } while (0)

static unsigned left(const unsigned *by_age, unsigned from)
{
   unsigned a, n = 0;
   for (a = 0; a < GS_SOURCE_AGES && a < from; a++)
      n += by_age[a];
   return n;
}

int main(void)
{
   unsigned by_age[GS_SOURCE_AGES];
   unsigned t, a, live;

   /* Under what it keeps: none go. */
   memset(by_age, 0, sizeof(by_age));
   by_age[1] = 100; by_age[3] = 50;
   CHECK(gs_source_trim_age(by_age, GS_SOURCE_AGES, 150, 192) == GS_SOURCE_AGES, "under: none go");
   CHECK(gs_source_trim_age(by_age, GS_SOURCE_AGES, 192, 192) == GS_SOURCE_AGES, "at: none go");

   /* A texture streamer: 20 new a frame, kept 30 frames for preloading,
    * 600 in all - the oldest go until 192 are left. */
   memset(by_age, 0, sizeof(by_age));
   for (a = 1; a <= 30; a++)
      by_age[a] = 20;
   live = 600;
   t = gs_source_trim_age(by_age, GS_SOURCE_AGES, live, 192);
   CHECK(left(by_age, t) <= 192, "streamer: no more than kept are left");
   CHECK(left(by_age, t + 1) > 192, "streamer: no age goes that needs not");
   CHECK(t == 10, "streamer: ages 10 and older go");

   /* The frame just ended used more than are kept: all of those stay,
    * every older one goes. */
   memset(by_age, 0, sizeof(by_age));
   by_age[1] = 250; by_age[2] = 40; by_age[5] = 3;
   t = gs_source_trim_age(by_age, GS_SOURCE_AGES, 293, 192);
   CHECK(t == 2, "a busy frame: back to age 2, never age 1");
   CHECK(left(by_age, t) == 250, "a busy frame: its own sources all stay");

   /* The last age counts that age and older. */
   memset(by_age, 0, sizeof(by_age));
   by_age[1] = 100; by_age[GS_SOURCE_AGES - 1] = 200;
   t = gs_source_trim_age(by_age, GS_SOURCE_AGES, 300, 192);
   CHECK(t == GS_SOURCE_AGES - 1, "the oldest bucket goes first");

   /* Exactly at a boundary: the age that brings it to what is kept is
    * the last to go. */
   memset(by_age, 0, sizeof(by_age));
   by_age[1] = 92; by_age[2] = 100; by_age[3] = 100;
   t = gs_source_trim_age(by_age, GS_SOURCE_AGES, 292, 192);
   CHECK(t == 3 && left(by_age, t) == 192, "boundary: down to exactly what is kept");

   printf(fails ? "source_trim: FAILED (%d)\n" : "source_trim: ok\n", fails);
   return fails != 0;
}
