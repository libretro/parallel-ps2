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
 const lrps2_patch_write_t *p,*base,*off,*sixty;
 size_t n,bn,on,sn,i;
 unsigned fps;
 int index=lrps2_patch_manager_find("SLPS-20015",0x06979F19u);
 assert(index>=0); /* Missing regional support fails here on the parent. */
 assert(lrps2_patch_manager_title(index)==LRPS2_PATCH_TITLE_TEKKEN_TAG_TOURNAMENT);
 assert(lrps2_patch_manager_find("SCES-50001",0x06979F19u)<0);
 assert(lrps2_patch_manager_find("SLUS-20001",0x06979F18u)<0);
 off=lrps2_patch_manager_fps_unlock(index,0,&on);
 sixty=lrps2_patch_manager_fps_unlock(index,60,&sn);
 assert(off==sixty && on==12 && sn==on);
 assert(word(off,on,0x357770u)==0x0C0D5ECEu);
 assert(word(off,on,0x3577A0u)==0x0C0D5E16u);
 assert(word(off,on,0x357B78u)==0x0C0D7C9Cu);
 for(fps=90;fps<=120;fps+=30)
 {
  p=lrps2_patch_manager_fps_unlock(index,fps,&n);
  base=lrps2_patch_manager_fps_unlock(lrps2_patch_manager_find("SLUS-20001",0x67454C1Eu),fps,&bn);
  assert(p && n==4426 && bn==n);
  assert(word(p,n,0x357770u)==0x0C03E904u);
  assert(word(p,n,0xf8478u)==(0x24030000u|fps));
  /* Retain live floor transforms: pre-logic floor snapshots can be zero. */
  assert(word(p,n,0xf8710u)==0u);
  assert(word(p,n,0xf8b94u)==0x12E30066u);
  /* The producer and consumer must both advance past the floor row. */
  assert(word(p,n,0xf9ee0u)==0x1000FFF9u);
  assert(word(p,n,0xf9ee4u)==0x24020048u);
  assert(word(p,n,0xf9ec8u)==0x8C680010u);
  /* The camera guard's relocated live base still reads history at 0xA0000. */
  assert(word(p,n,0xf8974u)==0x24422050u);
  assert(word(p,n,0xf8980u)==0x3C06FFC7u);
  assert(word(p,n,0xf898cu)==0xC463DFB0u);
  assert(word(p,n,0xfa3a4u)==0x80000000u); /* No unverified stage-object snapshot group. */
  for(i=0xfa3e0u;i<0xfa408u;i+=4)
   assert(word(p,n,(uint32_t)i)==word(base,bn,(uint32_t)i));
  assert(word(p,n,0xf8684u)==word(base,bn,0xf8684u));
  assert(word(p,n,0xf8750u)==0x26730001u);
  assert(word(p,n,0xf87d8u)==0xACE81010u);
  assert(word(p,n,0xf8824u)==0xAC731010u);
  assert(word(p,n,0xfa408u)!=word(base,bn,0xfa408u));
 }
 p=lrps2_patch_manager_graphics(index,1,&n);
 assert(word(p,n,0x341ca8u)==0x27bdff80u && word(p,n,0x341cacu)==0x24050070u);
 assert(n==1225 && word(p,n,0x39784cu)==0x0803FC9Cu);
 assert(word(p,n,0xfefbcu)==0x8C424EF4u);
 assert(word(p,n,0xff2dcu)==0x94425B20u);
 assert(word(p,n,0x363B04u)==0x00A63021u);
 p=lrps2_patch_manager_graphics(index,0,&n);
 assert(n==10 && word(p,n,0x39784cu)==0x080D0C00u);
 assert(word(p,n,0x363B04u)==0x10C0000Eu);
 puts("jp3features: exact revision, FPS clocks, stage-snapshot guard, literals and optimized hooks passed");
 return 0;
}
