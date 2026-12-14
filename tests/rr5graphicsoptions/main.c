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
typedef struct selector_memory
{
 uint32_t gp, packet_globals, display, start, end, used, field;
} selector_memory;
static uint32_t selector_read(const selector_memory *m, uint32_t address)
{
 if(address==m->packet_globals) return m->start;
 if(address==m->packet_globals+4u) return m->end;
 if(address==m->display+4u) return m->field;
 if(address==m->display+32u) return ((m->field&1u)?m->end:m->start)+m->used;
 assert(0); return 0;
}
/* Execute the actual regional selector words, including branch delay slots.
 * The memory adapter supplies only its four native packet/list globals. */
static uint32_t selector_run(const lrps2_patch_write_t *p,size_t n,const selector_memory *m)
{
 uint32_t r[32],pc=0xfc02cu,pending=0,steps=0;
 memset(r,0,sizeof(r));r[28]=m->gp;r[31]=0x12345678u;
 while(pc!=r[31])
 {
  uint32_t w,op,rs,rt,rd,old_target=pending;
  int32_t immediate;
  pending=0;assert(steps++<64);
  w=effective(p,n,pc,0,1);op=w>>26;rs=(w>>21)&31u;rt=(w>>16)&31u;rd=(w>>11)&31u;
  immediate=(int16_t)(w&65535u);
  if(op==35) r[rt]=selector_read(m,r[rs]+(uint32_t)immediate);
  else if(op==15) r[rt]=(w&65535u)<<16;
  else if(op==9) r[rt]=r[rs]+(uint32_t)immediate;
  else if(op==12) r[rt]=r[rs]&(w&65535u);
  else if(op==5) { if(r[rs]!=r[rt]) pending=pc+4u+(uint32_t)(immediate*4); }
  else if(op==0)
  {
   unsigned f=w&63u,shift=(w>>6)&31u;
   if(f==0) r[rd]=r[rt]<<shift;
   else if(f==2) r[rd]=r[rt]>>shift;
   else if(f==8) pending=r[rs];
   else if(f==11) { if(r[rt]) r[rd]=r[rs]; }
   else if(f==35) r[rd]=r[rs]-r[rt];
   else if(f==43) r[rd]=r[rs]<r[rt];
   else assert(0);
  }
  else assert(0);
  r[0]=0;pc=old_target?old_target:pc+4u;
 }
 assert(r[28]==m->gp);return r[16];
}
static void selector_controls(const char *serial,const lrps2_patch_write_t *p,size_t n)
{
 selector_memory m;
 unsigned field,i;
 static const uint32_t used[]={0,0x37ffffu,0x380000u,0x380001u,0x4fffffu};
 m.gp=!strcmp(serial,"SLPS-20001")?0x338f70u:(!strcmp(serial,"SLUS-20002")?0x33a670u:0x342c70u);
 m.packet_globals=!strcmp(serial,"SLPS-20001")?0x333640u:(!strcmp(serial,"SLUS-20002")?0x334dd0u:0x33d5d0u);
 m.display=!strcmp(serial,"SLPS-20001")?0x345900u:(!strcmp(serial,"SLUS-20002")?0x347080u:0x34f880u);
 m.start=0x1000000u;m.end=m.start+0x500000u;
 for(field=0;field<2;field++) for(i=0;i<sizeof(used)/sizeof(used[0]);i++)
 {
  m.field=field;m.used=used[i];
  assert(selector_run(p,n,&m)==(0x500000u-m.used<0x180000u?0xfc110u:0xfc084u));
 }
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
  supported=lrps2_patch_manager_rr5_draw_distance_supported((int)game);
  assert(supported==(!strcmp(serial,"SLPS-20001") || !strcmp(serial,"SLUS-20002")));
  crc=(!strcmp(serial,"SLPS-20001"))?0x0021d900u:0x0021d8f8u;
  for(graphics=0;graphics<2;graphics++) for(distance=0;distance<2;distance++)
   for(lod=0;lod<2;lod++)
   {
    size_t i, oldn;
    int d=graphics && distance && supported, detail=lod;
    const lrps2_patch_write_t *p=lrps2_patch_manager_rr5_graphics(game,graphics,distance,lod,&n);
    const lrps2_patch_write_t *old=lrps2_patch_manager_graphics(game,1,&oldn);
    size_t aa0,aa1;
    const lrps2_patch_write_t *a0=lrps2_patch_manager_aa1(game,0,0,&aa0);
    const lrps2_patch_write_t *a1=lrps2_patch_manager_aa1(game,1,0,&aa1);
    assert(oldn==(supported?2u:1u));
    if(!d && !detail) assert(n==oldn && p==old);
    assert(!lrps2_patch_manager_aa1_enabled(graphics,0));
    assert(aa0==aa1 && a0==a1);
    for(i=0;i<aa0;i++) assert(a0[i].value==0x3c02303eu || a0[i].value==0x3405c6f9u);
    if(!supported)
    {
     assert(!strcmp(serial,"SCES-50000"));
     assert(n==(detail?93u:1u));
     assert(effective(p,n,0x2271ccu,0,detail)==(detail?0x0c03f00bu:0u));
     if(!detail) continue;
     assert(effective(p,n,0xfc02cu,0,1)==0x8f84a960u);
     assert(effective(p,n,0xfc030u,0,1)==0x8f85a964u);
     assert(effective(p,n,0xfc034u,0,1)==0x3c030035u);
     assert(effective(p,n,0xfc038u,0,1)==0x2463f880u);
    }
    if(!d && !detail) { assert(n==2); continue; }
    assert(n>(supported?400u:90u));
    selector_controls(serial,p,n);
    if(supported) assert(effective(p,n,crc,d,detail)==(d?0x0c03f000u:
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
