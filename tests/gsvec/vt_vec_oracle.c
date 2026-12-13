/* GSVertexTraceVec.h's x86 helpers against a scalar model of each, at
 * every tier: on SSE2 they are the shuffle / unpack / and forms that
 * stand in for insertps, pblendw, pextrd, pmovzxbd, pminud, pmaxud and
 * blendvps, and they must give those instructions' results exactly. */

#include "Renderers/Common/GSVertexTraceVec.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned long X = 0x9E3779B9ul;
static u32 rnd(void)
{
   X ^= (X << 13) & 0xfffffffful; X ^= X >> 17; X ^= (X << 5) & 0xfffffffful;
   return (u32)X;
}

static long total = 0, fails = 0;

static void chk(const char *name, const void *got, const u32 *want)
{
   total++;
   if (memcmp(got, want, 16))
   {
      const u32 *g = (const u32 *)got;
      if (fails++ < 10)
         printf("FAIL %s: got %08x %08x %08x %08x want %08x %08x %08x %08x\n", name,
                (unsigned)g[0], (unsigned)g[1], (unsigned)g[2], (unsigned)g[3],
                (unsigned)want[0], (unsigned)want[1], (unsigned)want[2], (unsigned)want[3]);
   }
}

static u32 fbits(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static float bitsf(u32 u) { float f; memcpy(&f, &u, 4); return f; }

/* Random bits, or a value from a small set of floats with NaN, -0, Inf. */
static u32 pick(void)
{
   static const u32 sp[] = { 0x7fc00000u, 0xffc00001u, 0x7f800001u, 0x80000000u,
                             0x00000000u, 0x7f800000u, 0xff800000u, 0x3f800000u,
                             0xbf800000u, 0x00000001u };
   u32 r = rnd();
   if ((r & 3) == 0) return sp[(r >> 2) % 10];
   return rnd();
}

int main(int argc, char **argv)
{
   int iters = argc > 1 ? atoi(argv[1]) : 200000;
   int k, j;
   u32 a[4], b[4], lo[4], hi[4], w[4], out[4];

#if defined(GS_VEC_CAN_SSE41)
   printf("tier: sse4.1+\n");
#else
   printf("tier: sse2\n");
#endif
   for (k = 0; k < iters; k++)
   {
      vt_f fa, fb;
      vt_i ia, ib;
      for (j = 0; j < 4; j++) { a[j] = pick(); b[j] = pick(); }
      for (j = 0; j < 4; j++)
      {
         /* lo <= hi, neither NaN, as the trace's bounds are */
         float x = (float)((int)(rnd() % 2001u) - 1000), y = (float)((int)(rnd() % 2001u) - 1000);
         lo[j] = fbits(x < y ? x : y);
         hi[j] = fbits(x < y ? y : x);
      }
      memcpy(&fa, a, 16); memcpy(&fb, b, 16);
      memcpy(&ia, a, 16); memcpy(&ib, b, 16);

      {
         vt_f flo, fhi, r;
         memcpy(&flo, lo, 16); memcpy(&fhi, hi, 16);
         r = vt_denan_sat(fa, flo, fhi);
         for (j = 0; j < 4; j++)
         {
            float v = bitsf(a[j]);
            u32 m;
            if (v != v) m = 0; else m = a[j];
            /* maxps(m, lo): lo where !(m > lo); minps(.., hi): hi where !(.. < hi) */
            m = (bitsf(m) > bitsf(lo[j])) ? m : lo[j];
            m = (bitsf(m) < bitsf(hi[j])) ? m : hi[j];
            w[j] = m;
         }
         memcpy(out, &r, 16); chk("denan_sat", out, w);
      }
      {
         vt_f r = vt_insert_z(fa, fb);
         w[0] = a[0]; w[1] = a[1]; w[2] = b[0]; w[3] = a[3];
         memcpy(out, &r, 16); chk("insert_z", out, w);
      }
      {
         vt_i r = vt_min_u32(ia, ib);
         for (j = 0; j < 4; j++) w[j] = a[j] < b[j] ? a[j] : b[j];
         memcpy(out, &r, 16); chk("min_u32", out, w);
         r = vt_max_u32(ia, ib);
         for (j = 0; j < 4; j++) w[j] = a[j] > b[j] ? a[j] : b[j];
         memcpy(out, &r, 16); chk("max_u32", out, w);
      }
      {
         vt_i r = vt_blend_zw(ia, ib);
         w[0] = a[0]; w[1] = a[1]; w[2] = b[2]; w[3] = b[3];
         memcpy(out, &r, 16); chk("blend_zw", out, w);
      }
      {
         u32 z = vt_extract_z(ia);
         total++;
         if (z != a[2] && fails++ < 10) printf("FAIL extract_z\n");
      }
      {
         vt_i r = vt_u8to32(ia);
         const unsigned char *pb = (const unsigned char *)a;
         for (j = 0; j < 4; j++) w[j] = pb[j];
         memcpy(out, &r, 16); chk("u8to32", out, w);
      }
   }
   printf("%s: vertex trace vec oracle, %ld comparisons, %ld mismatches\n",
          fails ? "FAIL" : "PASS", total, fails);
   return fails != 0;
}
