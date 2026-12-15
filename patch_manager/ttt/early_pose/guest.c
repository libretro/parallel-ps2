#include "profile.h"

#include <stdint.h>
static struct {uint32_t magic,hz,phase,active,last_active,history,attempts,blends[2],unowned,fence_timeout;} early;
static uint32_t early_address(uint32_t a) {
 switch(a){case 0x879640u:return EARLY_PLAYER0;case 0x884ee0u:return EARLY_PLAYER1;case 0x4334c0u:return EARLY_PROJECTION;case 0x5f5c20u:return EARLY_MODE;case 0x5f5c18u:return EARLY_TICK;case 0x1fab068u:return EARLY_MODEL_TABLE;default:return a;}
}
#define POSE_GAME_ADDR(a) early_address(a)
/* USA SLUS-20001, render-only supplement to the 90/120 Hz patch.
 * All persistent state lives in reserved guest RAM and is saved with it.
 * See docs/patch-ttt-pose.md for hook ownership, bounds and regeneration. */
#include <stddef.h>
#include <stdint.h>
#if defined(TTT_POSE_HOST_TEST) || defined(TTT_POSE_NATIVE)
#include <math.h>
#ifdef TTT_POSE_NATIVE
static unsigned char *pose_native_ram;
#define MEM(a) (pose_native_ram + (uint32_t)(a))
#else
extern unsigned char *pose_test_ram;
#define MEM(a) (pose_test_ram + (uint32_t)(a))
#endif
#ifndef POSE_SQRT
#define POSE_SQRT(x) ((float)sqrt((double)(x)))
#endif
#else
#define MEM(a) ((unsigned char *)(uintptr_t)(a))
extern float ttt_pose_sqrt(float);
#define POSE_SQRT(x) ttt_pose_sqrt(x)
#endif
#include "affine.h"
#ifndef POSE_API
#define POSE_API
#endif
#define NODES 162u
#define ROOT 162u
#define NONE 255u
#define LOG_BEGIN 0xCC200u
#define LOG_END 0xDE000u
#define OLD0 0xCAF00u
/* Regional adapters change only verified game-owned data addresses. */
#ifndef POSE_GAME_ADDR
#define POSE_GAME_ADDR(a) (a)
#endif
#ifndef POSE_EXTRA_HZ
#define POSE_EXTRA_HZ(hz) 0
#endif
#define MAGIC 0x504F5345u
#define VERSION 0x90000u
#define POSE0 0xDE000u
#define U32(a) (*(uint32_t *)MEM(a))
#define HWU32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define U16(a) (*(uint16_t *)MEM(a))
typedef struct pose_cache
{
   float affine1[99][12];
   uint32_t magic, tag, phase, hz;
   unsigned char valid[2], parent[2][NODES], head[2][NODES + 1], next[2][NODES],
       kind[2][NODES];
   float lighting[2][12];
} pose_cache;
#ifdef TTT_POSE_NATIVE
#include "generated.h"
#define cache (*(pose_cache *)MEM(TTT_POSE_CACHE_BEGIN))
#define ttt_pose_restores ((uint32_t *)MEM(TTT_POSE_FLAGS))
#define ttt_pose_counts ((uint32_t *)MEM(TTT_POSE_COUNTS))
typedef char pose_native_layout[(sizeof(pose_cache) == TTT_POSE_CACHE_SIZE) ? 1 : -1];
#else
static pose_cache cache;
uint32_t ttt_pose_restores[2];
uint32_t ttt_pose_counts[2];
#endif
typedef char pose_size_check[(OLD0 + 64u * 48u < LOG_BEGIN &&
    POSE0 + (NODES + 1u) * 48u <= 0xE0000u) ? 1 : -1];
static uint32_t fighter(unsigned s)
{
   return s ? POSE_GAME_ADDR(0x884EE0u) : POSE_GAME_ADDR(0x879640u);
}
static uint32_t previous(unsigned s)
{
   return s ? 0xC26D0u : 0xB9EF0u;
}
static float *cached_words(unsigned s, unsigned j)
{
   if (!s)
      return (float *)MEM(POSE0 + j * 48u);
   return j < 99u ? cache.affine1[j] : (float *)MEM(OLD0 + (j - 99u) * 48u);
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
   return (const float *)MEM(f + (j == ROOT ? 0x530u : 0xD80u + j * 0xC0u));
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
   const float *m = (const float *)MEM(f + 0xD80u + 0x80u);
   unsigned c, r;
   if (!pose_inverse(inv, matrix(f, 0)))
      return 0;
   for (c = 0; c < 3; c++)
      for (r = 0; r < 4; r++)
         out[c * 4 + r] = m[r] * inv[c * 4] + m[4 + r] * inv[c * 4 + 1] +
                          m[8 + r] * inv[c * 4 + 2];
   return 1;
}
POSE_API void ttt_pose_prepare(void)
{
   unsigned s, i, j, k, n, depth, changed;
   uint32_t f, p, a, b;
   float m[16], old[16], dot, t, lit[12];
   ttt_pose_transform cur, older;
   cache.magic = 0;
   cache.valid[0] = cache.valid[1] = 0;
   cache.tag = U32(0xFFF18u);
   cache.phase = U32(0xFFF00u);
   cache.hz = early.hz;
   /* The old FPS snapshot owns the generation. Reset newly reserved
    * scratch flags when booting or upgrading an older saved patch. */
   if ((cache.tag & 0xFFFF0000u) != VERSION)
   {
      ttt_pose_restores[0] = ttt_pose_restores[1] = 0;
      ttt_pose_counts[0] = ttt_pose_counts[1] = 0;
      return;
   }
   /* Menus, loading, entrances and camera transitions keep the legacy
    * path. Spend the additional pose work on live combat only. */
   if (U32(POSE_GAME_ADDR(0x5F5C20u)) != 0x00080004u)
      return;
   if ((cache.hz != 90 && cache.hz != 120 && !POSE_EXTRA_HZ(cache.hz)) || !cache.phase ||
       cache.phase >= cache.hz || cache.tag != (VERSION | U16(POSE_GAME_ADDR(0x5F5C18u))) ||
       !U32(0xFFF08u) || U32(0xFFF0Cu) || ttt_pose_restores[0] ||
       ttt_pose_restores[1])
      return;
   t = (float)cache.phase / (float)cache.hz;
   for (s = 0; s < 2; s++)
   {
      f = fighter(s);
      p = previous(s);
      if (!MEM(f)[0x123] || !MEM(p)[0x123] ||
          U32(f + 0x1Cu) != U32(p + 0x1Cu) || U32(f + 0x20u) != U32(p + 0x20u))
         continue;
      /* The palette includes up to 64 model-specific procedural joints. */
      k = U16(f + 0x22u);
      if (k >= 6u)
         continue;
      a = U32(POSE_GAME_ADDR(0x1FAB068u) + k * 4u);
      if (a < 0x100000u || a > 0x1FFFFF8u || (a & 3u))
         continue;
      n = U32(a + 4u);
      if (n > 64u)
         continue;
      n += 98u;
      ttt_pose_counts[s] = n;
      changed = 0;
      for (i = 0; i <= n && !changed; i++)
      {
         j = i == n ? ROOT : i;
         for (k = 0; k < 16; k++)
            if (((const uint32_t *)matrix(f, j))[k] !=
                ((const uint32_t *)matrix(p, j))[k])
            {
               changed = 1;
               break;
            }
      }
      if (!changed)
         continue;
      for (j = 0; j < n; j++)
      {
         a = U32(f + 0xD80u + j * 0xC0u + 0xB0u);
         b = U32(p + 0xD80u + j * 0xC0u + 0xB0u);
         if (a != b)
            break;
         if (a == f + 0x530u)
            k = ROOT;
         else if (a >= f + 0xD80u && a < f + 0xD80u + n * 0xC0u &&
                  !((a - f - 0xD80u) % 0xC0u))
            k = (a - f - 0xD80u) / 0xC0u;
         else
            break;
         cache.parent[s][j] = (unsigned char)k;
      }
      if (j != n)
         continue;
      for (j = 0; j < n; j++)
      {
         k = j;
         depth = 0;
         while (k != ROOT && ++depth <= NODES)
            k = cache.parent[s][k];
         if (k != ROOT)
            break;
      }
      if (j != n)
         continue;
      for (i = 0; i <= n; i++)
      {
         j = i == n ? ROOT : i;
         /* Procedural accessory joints keep the legacy world pose. Rebuild
          * their projection/lighting without feeding blended spring poses
          * into the next simulation update. */
         if (j >= 98u && j != ROOT)
         {
            cache.kind[s][j] = 2;
            continue;
         }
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
      if (i != n + 1)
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
      for (j = n; j > 0; j--)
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
   unsigned c, r;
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
   }
   if (!emit(s, 0, world, 16, 0))
      return 0;
   pose_mul(derived, (const float *)MEM(POSE_GAME_ADDR(0x4334C0u)), world);
   if (!emit(s, 0, derived, 16, 0))
      return 0;
   for (c = 0; c < 3; c++)
      for (r = 0; r < 4; r++)
         derived[c * 4 + r] = lighting[r] * world[c * 4] +
                              lighting[4 + r] * world[c * 4 + 1] +
                              lighting[8 + r] * world[c * 4 + 2];
   if (!emit(s, 0, derived, 12, 0))
      return 0;
   cache_matrix(s, j, world);
   return 1;
}
static int side_stage(unsigned s)
{
   float root[16], parent[16];
   unsigned char done[NODES];
   unsigned j, k, n, left, progress;
   n = ttt_pose_counts[s];
   if (n > NODES) return 0;
   load_cached(s, ROOT, root);
   if (!emit(s, 0, root, 16, 0)) return 0;
   for (j = 0; j < n; j++) done[j] = 0;
   left = n;
   while (left)
   {
      progress = 0;
      for (j = 0; j < n; j++) if (!done[j])
      {
         k = cache.parent[s][j];
         if (k == ROOT)
         {
            if (!stage(s, j, root)) return 0;
         }
         else
         {
            if (k >= n) return 0;
            if (!done[k]) continue;
            load_cached(s, k, parent);
            if (!stage(s, j, parent)) return 0;
         }
         done[j] = 1;
         progress++;
         left--;
      }
      if (!progress) return 0;
   }
   return 1;
}
static void side_commit(unsigned s)
{
   float world[16], derived[16];
   unsigned j, c, r;
   const float *lighting = cache.lighting[s];
   load_cached(s, ROOT, world);
   emit(s, 0x530u, world, 16, 1);
   for (j = 0; j < ttt_pose_counts[s]; j++)
      {
         load_cached(s, j, world);
         emit(s, 0xD80u + j * 0xC0u, world, 16, 1);
         pose_mul(derived, (const float *)MEM(POSE_GAME_ADDR(0x4334C0u)), world);
         emit(s, 0xD80u + j * 0xC0u + 64u, derived, 16, 1);
         for (c = 0; c < 3; c++)
            for (r = 0; r < 4; r++)
               derived[c * 4 + r] = lighting[r] * world[c * 4] +
                                    lighting[4 + r] * world[c * 4 + 1] +
                                    lighting[8 + r] * world[c * 4 + 2];
         emit(s, 0xD80u + j * 0xC0u + 128u, derived, 12, 1);
      }
}
POSE_API void ttt_pose_apply(void)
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
   unsigned s, i, j, k, off, count;
   for (s = 0; s < 2; s++)
      if (ttt_pose_restores[s] == MAGIC)
      {
         for (i = 0; i <= ttt_pose_counts[s]; i++)
         {
            j = i == ttt_pose_counts[s] ? ROOT : i;
            off = j == ROOT ? 0x530u : 0xD80u + j * 0xC0u;
            count = j == ROOT ? 16u : 44u;
            for (k = 0; k < count; k++)
               U32(fighter(s) + off + k * 4) = U32(previous(s) + off + k * 4);
         }
         ttt_pose_restores[s] = 0;
      }
}
#endif

static uint32_t live(unsigned s){return s?EARLY_PLAYER1:EARLY_PLAYER0;}
static uint32_t current(unsigned s){return s?0xa97e0u:0xa1000u;}
static void copy_words(uint32_t dst,uint32_t src,unsigned n){unsigned i;for(i=0;i<n;i++)U32(dst+i*4u)=U32(src+i*4u);}

static uint32_t queue_pool,queue_valid,queue_fail,queue_replays;
static int queue_pointer(uint32_t p,uint32_t pool){return p>=pool && p<pool+512u*0x160u && !((p-pool)%0x160u);}
static unsigned early_queue_update(unsigned apply){
 unsigned i,g,b,count,total,seen_count,index;
 uint32_t pool,p,next,last,head,tail,flags;
 unsigned char seen[512];
 pool=U32(EARLY_POOL_POINTER);
 if(pool<0x100000u || pool>0x2000000u-512u*0x160u || (pool&15u)){queue_valid=0;queue_fail++;return 0;}
 if(!early.history || early.last_active){
  queue_valid=0;for(i=0;i<512;i++)seen[i]=0;total=0;
  for(g=0;g<26;g++)for(b=0;b<46;b++){
   head=U32(EARLY_QUEUE_HEADERS+g*0x1ccu+b*4u);tail=U32(EARLY_QUEUE_HEADERS+g*0x1ccu+0xb8u+b*4u);
   count=U16(EARLY_QUEUE_HEADERS+g*0x1ccu+0x170u+b*2u);
   if(count>512u || (!head && (count||tail))){queue_fail++;return 0;}
   p=head;seen_count=0;last=0;
   while(p){
    if(!queue_pointer(p,pool)||seen_count>=count||total>=512u){queue_fail++;return 0;}
    index=(p-pool)/0x160u;if(seen[index]){queue_fail++;return 0;}seen[index]=1;seen_count++;total++;last=p;
    next=U32(p+12u);if(next==p)break;p=next;
   }
   if(seen_count!=count || (head && last!=tail)){queue_fail++;return 0;}
  }
  copy_words(0xb2000u,EARLY_QUEUE_HEADERS,0x2eb8u/4u);
  for(i=0;i<512;i++){U32(0xb5000u+i*4u)=U32(pool+i*0x160u+20u);U32(0xb5800u+i*4u)=U32(pool+i*0x160u+12u);}
  queue_pool=pool;queue_valid=1;return 1;
 }
 if(!queue_valid||pool!=queue_pool)return 0;
 for(i=0;i<0x2eb8u/4u;i++)if(U32(EARLY_QUEUE_HEADERS+i*4u)){queue_fail++;queue_valid=0;return 0;}
 for(i=0;i<512;i++){
  flags=U32(0xb5000u+i*4u);if(!(flags&64u))continue;
  if(((U32(pool+i*0x160u+20u)^flags)&~64u) || U32(pool+i*0x160u+12u)!=U32(0xb5800u+i*4u)){queue_fail++;queue_valid=0;return 0;}
 }
 if(!apply)return 1;
 copy_words(EARLY_QUEUE_HEADERS,0xb2000u,0x2eb8u/4u);
 for(i=0;i<512;i++){flags=U32(0xb5000u+i*4u);if(flags&64u)U32(pool+i*0x160u+20u)=flags;}
 queue_replays++;return 1;
}
static uint32_t saved_draw_flags;

static uint32_t hud_size,hud_valid,hud_fail,hud_replays,hud_mode,hud_display;
static unsigned early_hud_update(unsigned apply){
 uint32_t base,cur,size,mode,display;unsigned i;
 base=U32(EARLY_HUD_BASE);cur=U32(EARLY_HUD_CURSOR);mode=U32(EARLY_MODE);display=U32(0xfde88u);
 if((base!=EARLY_HUD_BUFFER0&&base!=EARLY_HUD_BUFFER1)||cur<base+0x30u||cur>base+0x8000u||(cur&15u)){hud_valid=0;hud_fail++;return 0;}
 size=cur-base;
 if(!early.history||early.last_active){copy_words(0xcc200u,base,size/4u);hud_size=size;hud_mode=mode;hud_display=display;hud_valid=1;return 1;}
 if(!hud_valid||hud_size<0x30u||hud_size>0x8000u||(hud_size&15u)||hud_mode!=mode||hud_display!=display)return 0;
 if(size!=0x30u)return 1;
 for(i=0;i<0x30u/4u;i++)if(U32(base+i*4u)!=U32(0xcc200u+i*4u)){hud_valid=0;hud_fail++;return 0;}
 if(!apply)return 1;
 copy_words(base,0xcc200u,hud_size/4u);U32(EARLY_HUD_CURSOR)=base+hud_size;hud_replays++;return 1;
}
void early_step(void){
 unsigned hz=U32(0xe7158u),partial=U32(0xe70e8u);
 if(hz!=90u&&hz!=120u)hz=120u;
 if(early.magic!=EARLY_MAGIC||early.hz!=hz){early.magic=EARLY_MAGIC;early.hz=hz;early.phase=partial?60u:0u;early.active=0;early.last_active=0;early.history=0;queue_valid=0;hud_valid=0;}
 else {early.last_active=early.active;early.phase+=60u;if(early.phase>=hz)early.phase-=hz;}
 early.active=early.phase==0u || early.phase+60u>hz;
 U32(0xe7140u)=early.active;U32(0xe70e0u)++;
}
unsigned early_prepare(void){
 unsigned s;
 U32(0xe7168u)=0;
 if(early.history&&!early.last_active){if(!early_queue_update(0)||!early_hud_update(0)){U32(0xe7160u)++;return 0;}}
 early_queue_update(1);
 early_hud_update(1);
 if(!early.history||early.last_active)saved_draw_flags=U32(EARLY_DRAW_FLAGS)&0x18u;else U32(EARLY_DRAW_FLAGS)|=saved_draw_flags;
 for(s=0;s<2;s++){
  if(!early.history){copy_words(current(s),live(s),0x87e0u/4u);copy_words(previous(s),live(s),0x87e0u/4u);}
  else if(early.last_active){copy_words(previous(s),current(s),0x87e0u/4u);copy_words(current(s),live(s),0x87e0u/4u);}
 }
 early.history=1;
 U32(0xfff18u)=VERSION|U16(EARLY_TICK);U32(0xfff00u)=early.phase;U32(0xfff08u)=1;U32(0xfff0cu)=0;U32(0xfff2cu)=0;
 U32(0xe7168u)=1;
 if(!early.phase)return 1;
 early.attempts++;ttt_pose_prepare();U32(0xfff0cu)=1;ttt_pose_apply();
 for(s=0;s<2;s++)if(ttt_pose_restores[s])early.blends[s]++;
 return 1;
}
unsigned early_restore(void){
 unsigned s,j,k,n,wait;
 if(ttt_pose_restores[0]||ttt_pose_restores[1]){
  for(wait=0;wait<400000u;wait++)if(!((HWU32(0x10009000u)|HWU32(0x1000a000u))&256u))break;
  if(wait==400000u){early.fence_timeout++;return 0;}
  __asm__ __volatile__("sync" ::: "memory");
  for(s=0;s<2;s++)if(ttt_pose_restores[s]){
   n=ttt_pose_counts[s];if(n<98u||n>162u){early.history=0;return 0;}
   for(k=0;k<16;k++)U32(live(s)+0x530u+k*4u)=U32(current(s)+0x530u+k*4u);
   for(j=0;j<n;j++)for(k=0;k<44;k++)U32(live(s)+0xd80u+j*0xc0u+k*4u)=U32(current(s)+0xd80u+j*0xc0u+k*4u);
   ttt_pose_restores[s]=0;
  }
 }
 if(early.active)U32(0xe70e8u)++;
 return early.active;
}

/* Keep display timer updates on the original logic tick. */
#ifdef TTT_EARLY_REV200
#define TTT_DAMAGE_CONTEXT 0x004ec2d8u
#define TTT_DAMAGE_CURSOR 0x0089a748u
#define TTT_DAMAGE_BANK 0x006c9a80u
#else
#define TTT_DAMAGE_CONTEXT 0x004ebe58u
#define TTT_DAMAGE_CURSOR 0x0089a248u
#define TTT_DAMAGE_BANK 0x006c9580u
#endif

/* Kept above the original BSS, inside the existing owned arena. */
#define ttt_damage_seen_context U32(0xe68c0u)
#define ttt_damage_seen_frame U32(0xe68c4u)
#define ttt_damage_seen_mode U32(0xe68c8u)

__attribute__((section(".damage_guard"))) uint32_t early_damage_context(void)
{
    const uint32_t now = U32(0xe70e0u);
    const uint32_t selected = U32(TTT_DAMAGE_CURSOR + 16);
    const uint32_t cursor = U32(TTT_DAMAGE_CURSOR);
    const uint32_t bank = TTT_DAMAGE_BANK + selected * 0x30000u;
    const volatile uint8_t *context = (const volatile uint8_t *)TTT_DAMAGE_CONTEXT;
    if (early.last_active || U32(0xe7158u) != 120u ||
        ttt_damage_seen_context != TTT_DAMAGE_CONTEXT ||
        ttt_damage_seen_frame + 2u != now || ttt_damage_seen_mode != 0x80004u ||
        ttt_damage_seen_mode != U32(EARLY_MODE) ||
        context[0] > 1 || context[1] > 1 || selected > 1 || U32(TTT_DAMAGE_CURSOR + 60) != 1 ||
        cursor != bank)
        return 0;
    return TTT_DAMAGE_CONTEXT;
}
