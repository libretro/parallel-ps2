#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../../patch_manager/patch_manager.h"
static uint32_t word(const lrps2_patch_write_t* p,size_t n,uint32_t a)
{
 size_t i;
 for(i=0;i<n;i++)if(p[i].address==a)return p[i].value;
 assert(0);return 0;
}
int main(void)
{
 static const uint32_t queue_reads[]={0xf8738u,0xf875cu,0xf87b0u,0xf883cu,0xf8840u,0xf8880u,0xf888cu};
 static const uint32_t table[]={0xfa2b0u,0xfa2b4u,0xfa2bcu,0xfa2d4u,0xfa2d8u,0xfa2e0u,
  0xfa2e8u,0xfa2f8u,0xfa308u,0xfa318u,0xfa328u,0xfa338u,0xfa348u,0xfa358u,0xfa368u,
  0xfa378u,0xfa388u,0xfa398u,0xfa3a8u,0xfa3b8u,0xfa3c8u};
 const lrps2_patch_write_t *p,*base,*off,*sixty;
 size_t n,bn,on,sn,i;
 unsigned fps;
 int index=lrps2_patch_manager_find("SLUS-20001",0xE84C9242u);
 assert(index>=0); /* Missing regional support fails here on the parent. */
 assert(lrps2_patch_manager_title(index)==LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT);
 assert(lrps2_patch_manager_find("SCES-50001",0xE84C9242u)<0);
 assert(lrps2_patch_manager_find("SLUS-20001",0xE84C9243u)<0);
 off=lrps2_patch_manager_fps_unlock(index,0,&on);
 sixty=lrps2_patch_manager_fps_unlock(index,60,&sn);
 assert(off==sixty && on==12 && sn==on);
 assert(word(off,on,0x3577b0u)==0x0C0D5EDEu);
 assert(word(off,on,0x3577e0u)==0x0C0D5E26u);
 assert(word(off,on,0x357bb8u)==0x0C0D7CC6u);
 for(fps=90;fps<=120;fps+=30)
 {
  p=lrps2_patch_manager_fps_unlock(index,fps,&n);
  base=lrps2_patch_manager_fps_unlock(lrps2_patch_manager_find("SLUS-20001",0x67454C1Eu),fps,&bn);
  assert(p && n==4426 && bn==n);
  assert(word(p,n,0x3577b0u)==0x0C03E904u);
  assert(word(p,n,0xf8478u)==(0x24030000u|fps));
  /* The USA 1.00 floor matrices keep their live owner at each phase. */
  assert(word(p,n,0xf8710u)==0u);
  assert(word(p,n,0xf8b94u)==0x12E30066u);
  assert(word(p,n,0xf9ee0u)==0x1000FFF9u);
  assert(word(p,n,0xf9ec8u)==0x8C680010u);
  assert(word(p,n,0xf898cu)==0xC463CD00u);
  assert(word(base,bn,0xf8710u)==0x51000061u);
  assert(word(base,bn,0xf8b94u)==0x12E30390u);
  assert(word(base,bn,0xf9ee0u)==0x10000031u);
  assert(word(base,bn,0xf898cu)==0xC463CC00u);
  for(i=0;i<sizeof(table)/sizeof(table[0]);i++)
   assert(word(p,n,table[i])==word(base,bn,table[i])-0x100u);
  for(i=0xfa3e0u;i<0xfa408u;i+=4)
   assert(word(p,n,(uint32_t)i)==word(base,bn,(uint32_t)i));
  assert(word(p,n,0xf8684u)==word(base,bn,0xf8684u));
  /* These reads use the slots written by the dispatcher. */
  assert(word(p,n,0xf8a30u)==0xACD10004u);
  assert(word(p,n,0xf8a34u)==0xACC30000u);
  for(i=0;i<sizeof(queue_reads)/sizeof(queue_reads[0]);i++)
   assert(word(p,n,queue_reads[i])==word(base,bn,queue_reads[i]));
  assert(word(p,n,0xf8750u)==0x26730001u);
  assert(word(p,n,0xf87d8u)==0xACE8D210u);
  assert(word(p,n,0xf8824u)==0xAC73D210u);
  assert(word(p,n,0xfa408u)!=word(base,bn,0xfa408u));
 }
 p=lrps2_patch_manager_graphics(index,1,&n);
 assert(n==1225 && word(p,n,0x398db4u)==0x0803FC9Cu);
 assert(word(p,n,0xfefbcu)==0x8C4261A4u);
 assert(word(p,n,0xff2dcu)==0x94425B20u);
 assert(word(p,n,0x364434u)==0x00A63021u);
 p=lrps2_patch_manager_graphics(index,0,&n);
 assert(n==10 && word(p,n,0x398db4u)==0x080D0C0Au);
 assert(word(p,n,0x364434u)==0x10C0000Eu);
 lrps2_patch_manager_display_profile(0xE84C9242u);
 lrps2_patch_manager_output_request(LRPS2_DISPLAY_OUTPUT_CABLE);
 lrps2_patch_manager_display_latch(LRPS2_PATCH_DISPLAY_AUTO_MAX_FX);
 assert(lrps2_patch_manager_display_boot(index,3,&n) && n);
 assert(lrps2_patch_manager_display_fps_word(3,0x39e20cu,0x3c020010u)==0x8e020018u);
 assert(!lrps2_patch_manager_display_fps_word(3,0x39e210u,0x8c42ff38u));
 assert(lrps2_patch_manager_display_fps_word(0,0x39e20cu,0x3c020010u)==0x3c020010u);
 puts("usa1features: exact revision, clock modes, snapshot pointers, literal pool, optimized hooks and display composition passed");
 return 0;
}
