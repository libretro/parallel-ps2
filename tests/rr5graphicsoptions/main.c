/* SPDX-License-Identifier: GPL-3.0+ */
#include "../../patch_manager/patch_manager.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t effective(const lrps2_patch_write_t *p, size_t n, uint32_t address,
 int distance, int detail)
{
 size_t i;
 for (i=0;i<n;i++) if (p[i].address==address)
  return lrps2_patch_manager_rr5_graphics_word(address,p[i].value,distance,detail);
 assert(0);
 return 0;
}
int main(void)
{
 unsigned game, graphics, distance, lod;
 size_t n;
 assert(!lrps2_patch_manager_rr5_graphics(-1,1,1,1,&n) && !n);
 for (graphics=0;graphics<2;graphics++)
 {
  assert(lrps2_patch_manager_rr5_draw_distance_visible(1,graphics)==(int)graphics);
  assert(!lrps2_patch_manager_rr5_draw_distance_visible(0,graphics));
 }
 for(game=0;game<lrps2_patch_manager_games();game++)
 {
  const char *serial;
  uint32_t crc;
  int supported;
  serial=lrps2_patch_manager_game(game,NULL);
  if(lrps2_patch_manager_title(game)!=LRPS2_PATCH_TITLE_RIDGE_RACER_V) continue;
  supported=!strcmp(serial,"SLPS-20001") || !strcmp(serial,"SLUS-20002");
  crc=(!strcmp(serial,"SLPS-20001"))?0x0021d900u:0x0021d8f8u;
  for(graphics=0;graphics<2;graphics++) for(distance=0;distance<2;distance++)
   for(lod=0;lod<2;lod++)
   {
    size_t i, oldn;
    int d=graphics && distance, detail=graphics && lod;
    const lrps2_patch_write_t *p=lrps2_patch_manager_rr5_graphics(game,graphics,distance,lod,&n);
    const lrps2_patch_write_t *old=lrps2_patch_manager_graphics(game,1,&oldn);
    size_t aa0,aa1;
    const lrps2_patch_write_t *a0=lrps2_patch_manager_aa1(game,0,0,&aa0);
    const lrps2_patch_write_t *a1=lrps2_patch_manager_aa1(game,1,0,&aa1);
    assert(oldn==0 || oldn==2);
    if(!d && !detail) assert(n==oldn && p==old);
    assert(!lrps2_patch_manager_aa1_enabled(graphics,0));
    assert(aa0==aa1 && a0==a1);
    for(i=0;i<aa0;i++) assert(a0[i].value==0x3c02303eu || a0[i].value==0x3405c6f9u);
    if(!supported) { assert(!n); continue; }
    if(!d && !detail) { assert(n==2); continue; }
    assert(n>400);
    assert(effective(p,n,crc,d,detail)==(d?0x0c03f000u:
     (crc==0x0021d900u?0x0c08742eu:0x0c08742cu)));
    /* Primary thresholds revert to native when only distance is requested.
     * Last cutoff is independent, and fallback rows always retain native LOD. */
    assert(effective(p,n,0xfc088u,d,detail)==(detail?0x40051eb8u:0x3f051eb8u));
    assert(effective(p,n,0xfc094u,d,detail)==(d?0x41800000u:0x41000000u));
    assert(effective(p,n,0xfc114u,d,detail)==0x3f051eb8u);
    for(i=0;i<7;i++)
    {
     unsigned column;
     for(column=0;column<4;column++)
     {
      uint32_t primary=0xfc084u+(uint32_t)i*20u+column*4u;
      uint32_t fallback=primary+140u;
      if(!detail) assert(effective(p,n,primary,d,detail)==effective(p,n,fallback,d,detail));
     }
     assert(effective(p,n,0xfc094u+(uint32_t)i*20u,d,detail)==(d?0x41800000u:0x41000000u));
     assert(effective(p,n,0xfc120u+(uint32_t)i*20u,d,detail)==(d?0x41800000u:0x41000000u));
    }
    for(i=0;i<n;i++)
     if(d && detail) assert(effective(p,n,p[i].address,d,detail)==p[i].value);
   }
 }
 puts("RR5 graphics: all option combinations, regional hooks, native fallback and AA1 restoration passed");
 return 0;
}
