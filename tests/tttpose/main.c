#define TTT_POSE_HOST_TEST
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
unsigned char *pose_test_ram;
#include "../../patch_manager/ttt/pose/guest.c"
static unsigned char before[2][0x8800];
static unsigned char legacy_extra[2][64][64];
static void identity(float *m)
{
   unsigned i;
   for (i = 0; i < 16; i++)
      m[i] = 0;
   m[0] = m[5] = m[10] = m[15] = 1;
}
static void zrot(float *m, float a, float y)
{
   identity(m);
   m[0] = (float)cos(a);
   m[1] = (float)sin(a);
   m[4] = -m[1];
   m[5] = m[0];
   m[13] = y;
}
static void make_pose(unsigned side, int older)
{
   uint32_t f = fighter(side), dest = older ? previous(side) : f;
   float local[16], world[16], root[16];
   unsigned j, k, parent;
   memset(MEM(dest), 0, 0x8800);
   MEM(dest)[0x127] = 1;
   U32(dest + 0x20) = side;
   U32(POSE_GAME_ADDR(0x1FAB068u) + U16(dest + 0x22u) * 4u) = 0x100000u;
   U32(0x100004u) = 64u;
   zrot(root, older ? -0.25f : 0.25f, 0);
   root[12] = (older ? 0.0f : 5.0f) + side * 500.0f;
   memcpy(MEM(dest + 0x560), root, 64);
   for (j = 0; j < NODES; j++)
   {
      parent = j ? (j - 1) / 2 : ROOT;
      zrot(local, older ? -0.035f : 0.035f, 30.0f);
      pose_mul(world, matrix(dest, parent), local);
      memcpy(MEM(dest + 0xDB0 + j * 0xC0), world, 64);
      memcpy(MEM(dest + 0xDB0 + j * 0xC0 + 64), world, 64);
      memcpy(MEM(dest + 0xDB0 + j * 0xC0 + 128), world, 48);
      U32(dest + 0xDB0 + j * 0xC0 + 0xB0) =
          f + (parent == ROOT ? 0x560 : 0xDB0 + parent * 0xC0);
      for (k = 0; k < 4; k++)
         assert(pose_finite(world[k]));
   }
}
static void setup(unsigned hz, unsigned phase)
{
   unsigned s;
   memset(pose_test_ram, 0, 0x2000000);
   memset(&cache, 0, sizeof(cache));
   memset(ttt_pose_restores, 0, sizeof(ttt_pose_restores));
   U32(0xF8478) = 0x24030000u | hz;
   U16(POSE_GAME_ADDR(0x5F5C18)) = 123;
   U32(0xFFF18) = VERSION | 123;
   U32(0xFFF00) = phase;
   U32(0xFFF08) = 1;
   U32(POSE_GAME_ADDR(0x5F5C20)) = 0x00080004u;
   identity((float *)MEM(POSE_GAME_ADDR(0x4334C0)));
   for (s = 0; s < 2; s++)
   {
      make_pose(s, 1);
      make_pose(s, 0);
      memcpy(before[s], MEM(fighter(s)), sizeof(before[s]));
   }
}
static void baseline(unsigned hz, unsigned phase)
{
   unsigned s, j, k, off, count;
   uint32_t log = LOG_BEGIN;
   union
   {
      float f;
      uint32_t u;
   } v;
   float t = (float)phase / (float)hz;
   for (s = 0; s < 2; s++)
   {
      for (j = 0; j <= NODES; j++)
      {
         off = j == ROOT ? 0x560u : 0xDB0u + j * 0xC0u;
         count = j == ROOT ? 16u : 44u;
         for (k = 0; k < count; k++)
         {
            float a = *(float *)MEM(previous(s) + off + 4 * k),
                  b = *(float *)MEM(fighter(s) + off + 4 * k);
            v.f = a + t * (b - a);
            if (v.u != U32(fighter(s) + off + 4 * k) && log + 8u <= LOG_END)
            {
               U32(log) = fighter(s) + off + 4 * k;
               U32(log + 4) = U32(fighter(s) + off + 4 * k);
               log += 8;
               U32(fighter(s) + off + 4 * k) = v.u;
            }
         }
      }
      memcpy(MEM(previous(s)), before[s], sizeof(before[s]));
   }
   assert(log <= LOG_END);
   U32(0xFFF10) = log;
   U32(0xFFF0C) = 1;
}
static float length_error(unsigned s)
{
   unsigned j, k;
   float error = 0, d[3], n;
   uint32_t f = fighter(s);
   for (j = 0; j < 98u; j++)
   {
      unsigned p = j ? (j - 1) / 2 : ROOT;
      for (k = 0; k < 3; k++)
         d[k] = matrix(f, j)[12 + k] - matrix(f, p)[12 + k];
      n = (float)sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
      if (pose_abs(n - 30) > error)
         error = pose_abs(n - 30);
   }
   return error;
}
static void replay_case(unsigned hz, unsigned phase)
{
   unsigned s, j, k;
   uint32_t p, initial;
   float old_error;
   setup(hz, phase);
   ttt_pose_prepare();
   assert(cache.valid[0] && cache.valid[1]);
   baseline(hz, phase);
   old_error = length_error(0);
   initial = U32(0xFFF10);
   for (s = 0; s < 2; s++)
      for (j = 98; j < NODES; j++)
         memcpy(legacy_extra[s][j - 98], matrix(fighter(s), j), 64);
   ttt_pose_apply();
   for (s = 0; s < 2; s++)
      for (j = 98; j < NODES; j++)
         assert(!memcmp(legacy_extra[s][j - 98], matrix(fighter(s), j), 64));
   assert(cache.valid[0] && cache.valid[1]);
   assert(U32(0xFFF10) == initial);
   for (s = 0; s < 2; s++)
   {
      assert(length_error(s) < 0.003f);
      assert(old_error > length_error(s) + 0.01f);
      assert(!memcmp(MEM(fighter(s)), before[s], 0x560));
      assert(
          !memcmp(MEM(fighter(s) + 0x5A0), before[s] + 0x5A0, 0xDB0 - 0x5A0));
      for (j = 0; j < NODES; j++)
      {
         const float *m = matrix(fighter(s), j);
         for (k = 0; j < 98u && k < 3; k++)
            assert(pose_abs(m[k * 4] * m[k * 4] + m[k * 4 + 1] * m[k * 4 + 1] +
                            m[k * 4 + 2] * m[k * 4 + 2] - 1) < 0.00005f);
         assert(!memcmp(MEM(fighter(s) + 0xDB0 + j * 0xC0),
                        MEM(fighter(s) + 0xDB0 + j * 0xC0 + 64), 64));
      }
   }
   for (p = LOG_BEGIN; p < U32(0xFFF10); p += 8)
      U32(U32(p)) = U32(p + 4);
   ttt_pose_restore();
   assert(!ttt_pose_restores[0] && !ttt_pose_restores[1]);
   for (s = 0; s < 2; s++)
      assert(!memcmp(MEM(fighter(s)), before[s], sizeof(before[s])));
}
int main(void)
{
   unsigned i;
   float a[16], b[16], r[16], inv[16], product[16];
   ttt_pose_transform pa, pb;
   pose_test_ram = (unsigned char *)calloc(1, 0x2000000);
   assert(pose_test_ram);
   for (i = 0; i < 360; i++)
   {
      zrot(a, (float)i * 0.01745329252f, 30);
      assert(pose_inverse(inv, a));
      pose_mul(product, inv, a);
      assert(pose_abs(product[0] - 1) < 0.00001f &&
             pose_abs(product[5] - 1) < 0.00001f &&
             pose_abs(product[12]) < 0.0001f);
      assert(pose_decompose(&pa, a));
      assert(pose_blend(r, &pa, &pa, 0.5f));
      assert(pose_abs(r[0] - a[0]) < 0.00001f);
   }
   /* Exercise every quaternion extraction branch with mixed 3D rotations. */
   for (i = 0; i < 720; i++)
   {
      float x[16], y[16], z[16], xy[16], angle;
      unsigned j;
      angle = (float)i * 0.01745329252f;
      identity(x);
      identity(y);
      zrot(z, angle * 0.7f, 0);
      x[5] = x[10] = (float)cos(angle);
      x[6] = (float)sin(angle);
      x[9] = -x[6];
      y[0] = y[10] = (float)cos(angle * 0.3f);
      y[8] = (float)sin(angle * 0.3f);
      y[2] = -y[8];
      pose_mul(xy, x, y);
      pose_mul(a, xy, z);
      for (j = 0; j < 3; j++)
      {
         a[j] *= 0.8f;
         a[4 + j] *= 1.2f;
         a[8 + j] *= 1.1f;
      }
      assert(pose_decompose(&pa, a));
      assert(pose_blend(r, &pa, &pa, 0.5f));
      for (j = 0; j < 16; j++)
         assert(pose_abs(r[j] - a[j]) < 0.00001f);
   }
   zrot(a, 0.3f, 4);
   a[4] += 0.4f;
   a[8] -= 0.2f;
   a[9] += 0.1f;
   assert(pose_decompose(&pa, a));
   assert(pose_blend(r, &pa, &pa, 0.5f));
   for (i = 0; i < 16; i++)
      assert(pose_abs(r[i] - a[i]) < 0.00001f);
   a[8] = -a[8];
   a[9] = -a[9];
   a[10] = -a[10];
   assert(pose_decompose(&pa, a));
   assert(pose_blend(r, &pa, &pa, 0.5f));
   for (i = 0; i < 16; i++)
      assert(pose_abs(r[i] - a[i]) < 0.00001f);
   zrot(a, 3.12413936f, 0);
   zrot(b, -3.12413936f, 0);
   assert(pose_decompose(&pa, a) && pose_decompose(&pb, b));
   assert(pose_blend(r, &pa, &pb, 0.5f) && r[0] < -0.9999f);
   replay_case(120, 60);
   replay_case(90, 30);
   replay_case(90, 60);
   setup(120, 60);
   ttt_pose_prepare();
   baseline(120, 60);
   U32(0xFFF10) = LOG_END;
   ttt_pose_apply();
   assert(cache.valid[0] && cache.valid[1]);
   assert(U32(0xFFF10) == LOG_END);
   ttt_pose_restore();
   assert(!memcmp(before[0], MEM(fighter(0)), sizeof(before[0])));
   setup(120, 60);
   ((float *)MEM(POSE_GAME_ADDR(0x4334C0)))[14] = 16400000.0f;
   ttt_pose_prepare();
   baseline(120, 60);
   ttt_pose_apply();
   assert(cache.valid[0] && cache.valid[1]);
   assert(((float *)MEM(fighter(0) + 0xDB0 + 64))[14] > 10000000.0f);
   ttt_pose_restore();
   assert(!memcmp(before[0], MEM(fighter(0)), sizeof(before[0])));
   setup(120, 60);
   {
      unsigned s, j, c;
      for (s = 0; s < 2; s++)
         for (j = 13; j <= 28; j++)
            if (j == 13 || j == 27 || j == 28)
            {
               for (c = 0; c < 12; c++)
                  if ((c & 3) != 3)
                  {
                     ((float *)MEM(fighter(s) + 0xDB0 + j * 0xC0))[c] = 0;
                     ((float *)MEM(previous(s) + 0xDB0 + j * 0xC0))[c] = 0;
                  }
            }
      for (s = 0; s < 2; s++)
         memcpy(before[s], MEM(fighter(s)), sizeof(before[s]));
   }
   ttt_pose_prepare();
   assert(cache.valid[0] && cache.valid[1]);
   assert(cache.kind[0][13] == 1 && cache.kind[0][27] == 2);
   baseline(120, 60);
   ttt_pose_apply();
   assert(cache.valid[0] && cache.valid[1]);
   ttt_pose_restore();
   assert(!memcmp(before[0], MEM(fighter(0)), sizeof(before[0])));
   /* Actual skeletons can name a parent later in the table. */
   setup(120, 60);
   U32(fighter(0) + 0xDB0 + 0xC0 + 0xB0) = fighter(0) + 0xDB0 + 2 * 0xC0;
   U32(previous(0) + 0xDB0 + 0xC0 + 0xB0) = fighter(0) + 0xDB0 + 2 * 0xC0;
   memcpy(before[0], MEM(fighter(0)), sizeof(before[0]));
   ttt_pose_prepare();
   assert(cache.valid[0] && cache.valid[1]);
   baseline(120, 60);
   ttt_pose_apply();
   assert(cache.valid[0] && cache.valid[1]);
   ttt_pose_restore();
   assert(!memcmp(before[0], MEM(fighter(0)), sizeof(before[0])));
   setup(120, 60);
   U32(fighter(0) + 0xDB0 + 0xB0) = fighter(0) + 0xDB0;
   ttt_pose_prepare();
   assert(!cache.valid[0] && cache.valid[1]);
   setup(120, 60);
   U32(previous(0) + 0x20) = 55;
   ttt_pose_prepare();
   assert(!cache.valid[0] && cache.valid[1]);
   setup(120, 60);
   ((float *)MEM(fighter(0) + 0x560))[12] += 2000;
   ttt_pose_prepare();
   assert(!cache.valid[0]);
   /* A corrupt camera rejects the whole side before any live pose write. */
   setup(120, 60);
   ttt_pose_prepare();
   baseline(120, 60);
   {
      unsigned char saved[64];
      memcpy(saved, MEM(fighter(0) + 0x560), 64);
      U32(POSE_GAME_ADDR(0x4334C0)) = 0x7FC00000u;
      ttt_pose_apply();
      assert(!cache.valid[0] && !cache.valid[1]);
      assert(!memcmp(saved, MEM(fighter(0) + 0x560), 64));
      assert(!ttt_pose_restores[0] && !ttt_pose_restores[1]);
   }
   /* Model-specific counts include the procedural skin/shadow palette. */
   for (i = 0; i <= 64; i++)
   {
      unsigned side;
      setup(120, 60);
      U32(0x100004u) = i;
      ttt_pose_prepare();
      assert(cache.valid[0] && cache.valid[1]);
      assert(ttt_pose_counts[0] == 98u + i && ttt_pose_counts[1] == 98u + i);
      baseline(120, 60);
      ttt_pose_apply();
      ttt_pose_restore();
      /* Legacy log owns untouched joints beyond this model's count. */
      for (side = 0; side < 2; side++)
         assert(!memcmp(MEM(fighter(side) + 0xDB0), before[side] + 0xDB0,
                        (98u + i) * 0xC0u));
   }
   setup(120, 60);
   U32(0x100004u) = 65u;
   ttt_pose_prepare();
   assert(!cache.valid[0] && !cache.valid[1]);
   setup(120, 60);
   U32(POSE_GAME_ADDR(0x1FAB068u)) = 0x1FFFFFCu;
   ttt_pose_prepare();
   assert(!cache.valid[0] && !cache.valid[1]);
   setup(120, 60);
   U32(0xFFF18) = 0x70000u | 123;
   ttt_pose_restores[0] = ttt_pose_restores[1] = MAGIC;
   ttt_pose_prepare();
   assert(cache.magic == 0);
   assert(!ttt_pose_restores[0] && !ttt_pose_restores[1]);
   setup(120, 60);
   U32(POSE_GAME_ADDR(0x5F5C20)) = 0x00070004u;
   ttt_pose_prepare();
   assert(cache.magic == 0);
   setup(120, 0);
   ttt_pose_prepare();
   assert(cache.magic == 0);
   setup(120, 120);
   ttt_pose_prepare();
   assert(cache.magic == 0);
   setup(60, 30);
   ttt_pose_prepare();
   assert(cache.magic == 0);
   free(pose_test_ram);
   puts("tttpose: affine/quaternion math, shortest arc, hierarchy, 90/120 "
        "phases, exact restore and bounded fallback passed");
   return 0;
}
