/* USA SLUS-20001, render-only supplement to the 90/120 Hz patch.
 * All persistent state lives in reserved guest RAM and is saved with it.
 * See docs/patch-ttt-pose.md for hook ownership, bounds and regeneration. */
#include <stddef.h>
#include <stdint.h>
#ifdef TTT_POSE_HOST_TEST
#include <math.h>
extern unsigned char *pose_test_ram;
#define MEM(a) (pose_test_ram + (uint32_t)(a))
#define POSE_SQRT(x) ((float)sqrt((double)(x)))
#else
#define MEM(a) ((unsigned char *)(uintptr_t)(a))
extern float ttt_pose_sqrt(float);
#define POSE_SQRT(x) ttt_pose_sqrt(x)
#endif
#include "affine.h"
#define NODES 98u
#define ROOT 98u
#define NONE 255u
#define LOG_BEGIN 0xCC000u
#define LOG_END 0xDFFF8u
#define OLD0 0xCAD00u
#define MAGIC 0x504F5345u
#define VERSION 0x80000u
#define U32(a) (*(uint32_t *)MEM(a))
#define U16(a) (*(uint16_t *)MEM(a))
typedef struct pose_cache
{
   float affine1[NODES + 1][12];
   uint32_t magic, tag, phase, hz;
   unsigned char valid[2], parent[2][NODES], head[2][NODES + 1], next[2][NODES],
       kind[2][NODES];
   float lighting[2][12];
} pose_cache;
static pose_cache cache;
uint32_t ttt_pose_restores[2];
typedef char pose_size_check[(OLD0 + 99u * 48u < LOG_BEGIN) ? 1 : -1];
static uint32_t fighter(unsigned s)
{
   return s ? 0x884EE0u : 0x879640u;
}
static uint32_t previous(unsigned s)
{
   return s ? 0xC24D0u : 0xB9EF0u;
}
static float *cached_words(unsigned s, unsigned j)
{
   return s ? cache.affine1[j] : (float *)MEM(OLD0 + j * 48u);
}
static void cache_matrix(unsigned s, unsigned j, const float *m)
{
   unsigned c, r;
   float *p = cached_words(s, j);
   for (c = 0; c < 3; c++)
      for (r = 0; r < 3; r++)
         p[c * 3 + r] = m[c * 4 + r];
   for (r = 0; r < 3; r++)
      p[9 + r] = m[12 + r];
}
static void load_cached(unsigned s, unsigned j, float *m)
{
   unsigned c, r;
   const float *a = cached_words(s, j);
   for (c = 0; c < 3; c++)
   {
      for (r = 0; r < 3; r++)
         m[c * 4 + r] = a[c * 3 + r];
      m[c * 4 + 3] = 0;
   }
   for (r = 0; r < 3; r++)
      m[12 + r] = a[9 + r];
   m[15] = 1;
}
static const float *matrix(uint32_t f, unsigned j)
{
   return (const float *)MEM(f + (j == ROOT ? 0x560u : 0xDB0u + j * 0xC0u));
}
static int relative(float *local, uint32_t f, unsigned side, unsigned j)
{
   float inv[16];
   if (j == ROOT)
   {
      unsigned i;
      for (i = 0; i < 16; i++)
         local[i] = matrix(f, j)[i];
      return 1;
   }
   if (!pose_inverse(inv, matrix(f, cache.parent[side][j])))
      return 0;
   pose_mul(local, inv, matrix(f, j));
   return 1;
}
static int light(float *out, uint32_t f)
{
   float inv[16];
   const float *m = (const float *)MEM(f + 0xDB0u + 0x80u);
   unsigned c, r;
   if (!pose_inverse(inv, matrix(f, 0)))
      return 0;
   for (c = 0; c < 3; c++)
      for (r = 0; r < 4; r++)
         out[c * 4 + r] = m[r] * inv[c * 4] + m[4 + r] * inv[c * 4 + 1] +
                          m[8 + r] * inv[c * 4 + 2];
   return 1;
}
void ttt_pose_prepare(void)
{
   unsigned s, j, k, depth, changed;
   uint32_t f, p, a, b;
   float m[16], old[16], dot, t, lit[12];
   ttt_pose_transform cur, older;
   cache.magic = 0;
   cache.valid[0] = cache.valid[1] = 0;
   cache.tag = U32(0xFFF18u);
   cache.phase = U32(0xFFF00u);
   cache.hz = U32(0xF8478u) & 65535u;
   /* The old FPS snapshot owns the generation. Reset newly reserved
    * scratch flags when booting or upgrading an older saved patch. */
   if ((cache.tag & 0xFFFF0000u) != VERSION)
   {
      ttt_pose_restores[0] = ttt_pose_restores[1] = 0;
      return;
   }
   /* Menus, loading, entrances and camera transitions keep the legacy
    * path. Spend the additional pose work on live combat only. */
   if (U32(0x5F5C20u) != 0x00080004u)
      return;
   if ((cache.hz != 90 && cache.hz != 120) || !cache.phase ||
       cache.phase >= cache.hz || cache.tag != (VERSION | U16(0x5F5C18u)) ||
       !U32(0xFFF08u) || U32(0xFFF0Cu) || ttt_pose_restores[0] ||
       ttt_pose_restores[1])
      return;
   t = (float)cache.phase / (float)cache.hz;
   for (s = 0; s < 2; s++)
   {
      f = fighter(s);
      p = previous(s);
      if (!MEM(f)[0x127] || !MEM(p)[0x127] ||
          U32(f + 0x1Cu) != U32(p + 0x1Cu) || U32(f + 0x20u) != U32(p + 0x20u))
         continue;
      changed = 0;
      for (j = 0; j <= NODES && !changed; j++)
         for (k = 0; k < 16; k++)
            if (((const uint32_t *)matrix(f, j))[k] !=
                ((const uint32_t *)matrix(p, j))[k])
            {
               changed = 1;
               break;
            }
      if (!changed)
         continue;
      for (j = 0; j < NODES; j++)
      {
         a = U32(f + 0xDB0u + j * 0xC0u + 0xB0u);
         b = U32(p + 0xDB0u + j * 0xC0u + 0xB0u);
         if (a != b)
            break;
         if (a == f + 0x560u)
            k = ROOT;
         else if (a >= f + 0xDB0u && a < f + 0xDB0u + NODES * 0xC0u &&
                  !((a - f - 0xDB0u) % 0xC0u))
            k = (a - f - 0xDB0u) / 0xC0u;
         else
            break;
         cache.parent[s][j] = (unsigned char)k;
      }
      if (j != NODES)
         continue;
      for (j = 0; j < NODES; j++)
      {
         k = j;
         depth = 0;
         while (k != ROOT && ++depth <= 16)
            k = cache.parent[s][k];
         if (k != ROOT)
            break;
      }
      if (j != NODES)
         continue;
      for (j = 0; j <= NODES; j++)
      {
         if (!relative(m, p, s, j))
         {
            if (j == ROOT)
               break;
            cache.kind[s][j] = 2;
            continue;
         }
         for (k = 0; k < 16; k++)
            old[k] = m[k];

         if (!relative(m, f, s, j))
         {
            if (j == ROOT)
               break;
            cache.kind[s][j] = 2;
            continue;
         }
         /* Most of the 98 records are static helper/attachment joints. Avoid
          * quaternion extraction when the two local bases already agree. */
         for (k = 0; k < 12; k++)
            if ((k & 3u) != 3u && pose_abs(m[k] - old[k]) > 0.00001f)
               break;
         if (k == 12 && j != ROOT)
         {
            cache.kind[s][j] = 1;
            goto translation;
         }
         k = pose_decompose(&older, old);
         if (!pose_decompose(&cur, m) || !k)
         {
            if (j == ROOT)
               break;
            cache.kind[s][j] = 1;
            goto translation;
         }
         dot = 0.0f;
         for (k = 0; k < 4; k++)
            dot += older.q[k] * cur.q[k];
         if (pose_abs(dot) < 0.2f || older.s[2] * cur.s[2] <= 0.0f)
         {
            if (j == ROOT)
               break;
            cache.kind[s][j] = 1;
            goto translation;
         }
         if (!pose_render_blend(m, &older, &cur, t))
            break;
         if (j != ROOT)
            cache.kind[s][j] = 0;
         goto save;
      translation:
         for (k = 0; k < 3; k++)
            m[12 + k] = old[12 + k] + t * (m[12 + k] - old[12 + k]);
      save:
         cache_matrix(s, j, m);
      }
      if (j != NODES + 1)
         continue;
      for (k = 0; k < 3; k++)
         if (pose_abs(older.t[k] - cur.t[k]) > 1024.0f)
            break;
      if (k != 3 || !light(cache.lighting[s], p) || !light(lit, f))
         continue;
      for (k = 0; k < 12; k++)
         cache.lighting[s][k] += t * (lit[k] - cache.lighting[s][k]);
      for (j = 0; j <= NODES; j++)
         cache.head[s][j] = NONE;
      for (j = NODES; j > 0; j--)
      {
         k = cache.parent[s][j - 1];
         cache.next[s][j - 1] = cache.head[s][k];
         cache.head[s][k] = (unsigned char)(j - 1);
      }
      cache.valid[s] = 1;
   }
   cache.magic = MAGIC;
}
static int emit(unsigned s, unsigned off, const float *m, unsigned count,
                int commit)
{
   unsigned i;
   union
   {
      float f;
      uint32_t u;
   } v;
   for (i = 0; i < count; i++, off += 4)
   {
      /* Projected GS depth legitimately exceeds the world-pose bound. */
      if (!(m[i] >= -1.0e30f && m[i] <= 1.0e30f))
         return 0;
      if (commit)
      {
         v.f = m[i];
         if (U32(fighter(s) + off) != v.u)
            U32(fighter(s) + off) = v.u;
      }
   }
   return 1;
}
/* Build once, in parent order, without touching live render state. Reuse
 * each cached local matrix for its validated world matrix. A failed side
 * can therefore discard the entire result without a partial live write. */
static int stage(unsigned s, unsigned j, const float *parent)
{
   float local[16], world[16], derived[16];
   unsigned child, c, r;
   const float *lighting = cache.lighting[s];
   if (cache.kind[s][j] == 2)
   {
      const float *original = matrix(fighter(s), j);
      for (c = 0; c < 16; c++)
         world[c] = original[c];
   }
   else
   {
      load_cached(s, j, local);
      pose_mul(world, parent, local);
      if (!emit(s, 0, world, 16, 0))
         return 0;
      pose_mul(derived, (const float *)MEM(0x4334C0u), world);
      if (!emit(s, 0, derived, 16, 0))
         return 0;
      for (c = 0; c < 3; c++)
         for (r = 0; r < 4; r++)
            derived[c * 4 + r] = lighting[r] * world[c * 4] +
                                 lighting[4 + r] * world[c * 4 + 1] +
                                 lighting[8 + r] * world[c * 4 + 2];
      if (!emit(s, 0, derived, 12, 0))
         return 0;
   }
   cache_matrix(s, j, world);
   child = cache.head[s][j];
   while (child != NONE)
   {
      if (!stage(s, child, world))
         return 0;
      child = cache.next[s][child];
   }
   return 1;
}
static int side_stage(unsigned s)
{
   float root[16];
   unsigned j;
   load_cached(s, ROOT, root);
   if (!emit(s, 0, root, 16, 0))
      return 0;
   j = cache.head[s][ROOT];
   while (j != NONE)
   {
      if (!stage(s, j, root))
         return 0;
      j = cache.next[s][j];
   }
   return 1;
}
static void side_commit(unsigned s)
{
   float world[16], derived[16];
   unsigned j, c, r;
   const float *lighting = cache.lighting[s];
   load_cached(s, ROOT, world);
   emit(s, 0x560u, world, 16, 1);
   for (j = 0; j < NODES; j++)
      if (cache.kind[s][j] != 2)
      {
         load_cached(s, j, world);
         emit(s, 0xDB0u + j * 0xC0u, world, 16, 1);
         pose_mul(derived, (const float *)MEM(0x4334C0u), world);
         emit(s, 0xDB0u + j * 0xC0u + 64u, derived, 16, 1);
         for (c = 0; c < 3; c++)
            for (r = 0; r < 4; r++)
               derived[c * 4 + r] = lighting[r] * world[c * 4] +
                                    lighting[4 + r] * world[c * 4 + 1] +
                                    lighting[8 + r] * world[c * 4 + 2];
         emit(s, 0xDB0u + j * 0xC0u + 128u, derived, 12, 1);
      }
}
void ttt_pose_apply(void)
{
   unsigned s;
   if (cache.magic != MAGIC || cache.tag != U32(0xFFF18u) ||
       cache.phase != U32(0xFFF00u) || !U32(0xFFF0Cu) || U32(0xFFF2Cu))
      return;
   for (s = 0; s < 2; s++)
      if (cache.valid[s])
      {
         if (!side_stage(s))
         {
            cache.valid[s] = 0;
            continue;
         }
         /* The first pass validates the complete immutable pose. The existing
          * snapshot already owns every original render word; a fenced restore
          * copies back those words after the normal interpolation log restores.
          */
         ttt_pose_restores[s] = MAGIC;
         side_commit(s);
      }
   cache.magic = 0;
}
#ifdef TTT_POSE_HOST_TEST
/* entry.S implements this with integer copies after the guest's DMA fence. */
void ttt_pose_restore(void)
{
   unsigned s, j, k, off, count;
   for (s = 0; s < 2; s++)
      if (ttt_pose_restores[s] == MAGIC)
      {
         for (j = 0; j <= NODES; j++)
         {
            off = j == ROOT ? 0x560u : 0xDB0u + j * 0xC0u;
            count = j == ROOT ? 16u : 44u;
            for (k = 0; k < count; k++)
               U32(fighter(s) + off + k * 4) = U32(previous(s) + off + k * 4);
         }
         ttt_pose_restores[s] = 0;
      }
}
#endif
