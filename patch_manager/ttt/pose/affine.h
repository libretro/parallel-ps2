#ifndef LRPS2_TTT_POSE_AFFINE_H
#define LRPS2_TTT_POSE_AFFINE_H
/* Column-major affine transforms; render poses only. POSE_SQRT is supplied
 * by the embedding (EE sqrt.s in the guest, C89 sqrt in host tests). */
#ifndef POSE_SQRT
#include <math.h>
#define POSE_SQRT(x) ((float)sqrt((double)(x)))
#endif
typedef struct ttt_pose_transform
{
   float q[4];
   float t[3];
   float s[6];
} ttt_pose_transform;
static float pose_abs(float x)
{
   return x < 0.0f ? -x : x;
}
static int pose_finite(float x)
{
   return x >= -10000000.0f && x <= 10000000.0f;
}
#ifndef POSE_MUL_OVERRIDE
static void pose_mul(float *d, const float *a, const float *b)
{
   unsigned c, r;
   for (c = 0; c < 4; c++)
      for (r = 0; r < 4; r++)
         d[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] +
                        a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
}
#else
#define pose_mul POSE_MUL_OVERRIDE
#endif
static int pose_inverse(float *d, const float *m)
{
   float det, k;
   unsigned i;
   for (i = 0; i < 16; i++)
      if (!pose_finite(m[i]))
         return 0;
   if (pose_abs(m[3]) + pose_abs(m[7]) + pose_abs(m[11]) +
           pose_abs(m[15] - 1.0f) >
       0.001f)
      return 0;
   d[0] = m[5] * m[10] - m[9] * m[6];
   d[4] = m[8] * m[6] - m[4] * m[10];
   d[8] = m[4] * m[9] - m[8] * m[5];
   d[1] = m[9] * m[2] - m[1] * m[10];
   d[5] = m[0] * m[10] - m[8] * m[2];
   d[9] = m[8] * m[1] - m[0] * m[9];
   d[2] = m[1] * m[6] - m[5] * m[2];
   d[6] = m[4] * m[2] - m[0] * m[6];
   d[10] = m[0] * m[5] - m[4] * m[1];
   det = m[0] * d[0] + m[4] * d[1] + m[8] * d[2];
   if (!pose_finite(det) || pose_abs(det) < 0.000001f)
      return 0;
   k = 1.0f / det;
   for (i = 0; i < 3; i++)
   {
      d[i] *= k;
      d[4 + i] *= k;
      d[8 + i] *= k;
      d[12 + i] = -(d[i] * m[12] + d[4 + i] * m[13] + d[8 + i] * m[14]);
   }
   d[3] = d[7] = d[11] = 0.0f;
   d[15] = 1.0f;
   return 1;
}
static int pose_decompose(ttt_pose_transform *p, const float *m)
{
   float r[9], v, k, det, norm;
   unsigned c, j, a, b;
   for (c = 0; c < 16; c++)
      if (!pose_finite(m[c]))
         return 0;
   if (pose_abs(m[3]) + pose_abs(m[7]) + pose_abs(m[11]) +
           pose_abs(m[15] - 1.0f) >
       0.001f)
      return 0;
   /* QR separates rotation from authored scale and shear. */
   for (c = 0; c < 3; c++)
      p->t[c] = m[12 + c];
   v = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
   if (!(v > 0.000001f && v < 10000.0f))
      return 0;
   p->s[0] = POSE_SQRT(v);
   for (j = 0; j < 3; j++)
      r[j] = m[j] / p->s[0];
   p->s[3] = r[0] * m[4] + r[1] * m[5] + r[2] * m[6];
   for (j = 0; j < 3; j++)
      r[3 + j] = m[4 + j] - r[j] * p->s[3];
   v = r[3] * r[3] + r[4] * r[4] + r[5] * r[5];
   if (!(v > 0.000001f && v < 10000.0f))
      return 0;
   p->s[1] = POSE_SQRT(v);
   for (j = 0; j < 3; j++)
      r[3 + j] /= p->s[1];
   p->s[4] = r[0] * m[8] + r[1] * m[9] + r[2] * m[10];
   p->s[5] = r[3] * m[8] + r[4] * m[9] + r[5] * m[10];
   for (j = 0; j < 3; j++)
      r[6 + j] = m[8 + j] - r[j] * p->s[4] - r[3 + j] * p->s[5];
   v = r[6] * r[6] + r[7] * r[7] + r[8] * r[8];
   if (!(v > 0.000001f && v < 10000.0f))
      return 0;
   p->s[2] = POSE_SQRT(v);
   for (j = 0; j < 3; j++)
      r[6 + j] /= p->s[2];
   det = r[0] * (r[4] * r[8] - r[7] * r[5]) -
         r[3] * (r[1] * r[8] - r[7] * r[2]) +
         r[6] * (r[1] * r[5] - r[4] * r[2]);
   if (pose_abs(det) < 0.97f || pose_abs(det) > 1.03f)
      return 0;
   if (det < 0.0f)
   {
      p->s[2] = -p->s[2];
      for (j = 0; j < 3; j++)
         r[6 + j] = -r[6 + j];
   }
   v = r[0] + r[4] + r[8];
   if (v > 0.0f)
   {
      k = POSE_SQRT(v + 1.0f) * 2.0f;
      p->q[3] = 0.25f * k;
      p->q[0] = (r[5] - r[7]) / k;
      p->q[1] = (r[6] - r[2]) / k;
      p->q[2] = (r[1] - r[3]) / k;
   }
   else
   {
      c = 0;
      if (r[4] > r[0])
         c = 1;
      if (r[8] > r[c * 3 + c])
         c = 2;
      a = (c + 1) % 3;
      b = (a + 1) % 3;
      k = POSE_SQRT(1.0f + r[c * 3 + c] - r[a * 3 + a] - r[b * 3 + b]) * 2.0f;
      p->q[c] = 0.25f * k;
      p->q[a] = (r[a * 3 + c] + r[c * 3 + a]) / k;
      p->q[b] = (r[b * 3 + c] + r[c * 3 + b]) / k;
      p->q[3] = (r[a * 3 + b] - r[b * 3 + a]) / k;
   }
   norm = 0.0f;
   for (c = 0; c < 4; c++)
      norm += p->q[c] * p->q[c];
   if (!(norm > 0.1f && norm < 4.0f))
      return 0;
   norm = 1.0f / POSE_SQRT(norm);
   for (c = 0; c < 4; c++)
      p->q[c] *= norm;
   return 1;
}
static int pose_blend(float *m, const ttt_pose_transform *a,
                      const ttt_pose_transform *b, float t)
{
   float q[4], scale[6], dot = 0.0f, n = 0.0f, x, y, z, w;
   unsigned i;
   for (i = 0; i < 4; i++)
      dot += a->q[i] * b->q[i];
   /* Huge changes may be cuts; preserve the existing interpolation then. */
   if (pose_abs(dot) < 0.2f || a->s[2] * b->s[2] <= 0.0f)
      return 0;
   for (i = 0; i < 4; i++)
   {
      q[i] = a->q[i] + t * ((dot < 0.0f ? -b->q[i] : b->q[i]) - a->q[i]);
      n += q[i] * q[i];
   }
   if (!(n > 0.01f && n < 4.0f))
      return 0;
   n = 1.0f / POSE_SQRT(n);
   x = q[0] * n;
   y = q[1] * n;
   z = q[2] * n;
   w = q[3] * n;
   for (i = 0; i < 6; i++)
      scale[i] = a->s[i] + t * (b->s[i] - a->s[i]);
   for (i = 0; i < 3; i++)
      m[12 + i] = a->t[i] + t * (b->t[i] - a->t[i]);
   m[0] = 1.0f - 2.0f * (y * y + z * z);
   m[1] = 2.0f * (x * y + z * w);
   m[2] = 2.0f * (x * z - y * w);
   m[3] = 0.0f;
   m[4] = 2.0f * (x * y - z * w);
   m[5] = 1.0f - 2.0f * (x * x + z * z);
   m[6] = 2.0f * (y * z + x * w);
   m[7] = 0.0f;
   m[8] = 2.0f * (x * z + y * w);
   m[9] = 2.0f * (y * z - x * w);
   m[10] = 1.0f - 2.0f * (x * x + y * y);
   m[11] = 0.0f;
   m[15] = 1.0f;
   for (i = 0; i < 3; i++)
   {
      m[8 + i] = m[i] * scale[4] + m[4 + i] * scale[5] + m[8 + i] * scale[2];
      m[4 + i] = m[i] * scale[3] + m[4 + i] * scale[1];
      m[i] *= scale[0];
   }
   return 1;
}
/* Keep the current matrix's quantization when its rotation is unchanged.
 * It avoids alternating normalized/quantized poses during a static limb. */
static int pose_render_blend(float *m, const ttt_pose_transform *a,
                             const ttt_pose_transform *b, float t)
{
   float dot = 0.0f;
   unsigned i;
   for (i = 0; i < 4; i++)
      dot += a->q[i] * b->q[i];
   for (i = 0; i < 6; i++)
      if (pose_abs(a->s[i] - b->s[i]) > 0.00001f)
         break;
   if (pose_abs(dot) < 0.9999999f || i != 6)
      return pose_blend(m, a, b, t);
   for (i = 0; i < 3; i++)
      m[12 + i] = a->t[i] + t * (b->t[i] - a->t[i]);
   return 1;
}
#endif
