#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../../patch_manager/patch_manager.h"
static uint32_t word(const lrps2_patch_write_t*p,size_t n,uint32_t a)
{size_t i;for(i=0;i<n;i++)if(p[i].address==a)return p[i].value;assert(0);return 0;}
int main(void)
{
 static const uint32_t crc[]={0x0DD8941Cu,0xD07E8F35u};
 static const uint32_t cursor[]={0xf8738u,0xf875cu,0xf87b0u,0xf883cu,0xf8840u,0xf8880u,0xf888cu};
 unsigned rev,fps;size_t n,bn,i;int index,us;const lrps2_patch_write_t*p,*b;
 us=lrps2_patch_manager_find("SLUS-20001",0x67454C1Eu);
 for(rev=0;rev<2;rev++) {
  index=lrps2_patch_manager_find("SCES-50001",crc[rev]);assert(index>=0);
  assert(lrps2_patch_manager_game_pal_hz(index,0)==50);
  p=lrps2_patch_manager_fps_unlock(index,0,&n);assert(n==12);
  assert(word(p,n,0x357c10u)==(rev?0x0c0d7cdcu:0x0c0d7ce8u));
  assert(word(p,n,0x3578d4u)==(rev?0x0c0d61d6u:0x0c0d61dcu));
  for(fps=60;fps<=120;fps+=30) {
   p=lrps2_patch_manager_fps_unlock(index,fps,&n);
   b=lrps2_patch_manager_fps_unlock(us,90,&bn);assert(n==bn);
   assert(lrps2_patch_manager_game_pal_hz(index,fps)==fps);
   assert(word(p,n,0xf8478u)==(0x24030000u|fps));
   assert(word(p,n,0xf8728u)==0x24420032u);
   /* Preserve the previous endpoint on intermediate render-only passes.
    * Both outcomes continue at F8D08. Only a taken BNEL runs the store. */
   assert(word(p,n,0xf8490u)==0xac620000u);
   assert(word(p,n,0xf8b58u)==0x3c020010u);
   assert(word(p,n,0xf8b60u)==0x8c41ff30u);
   assert(word(p,n,0xf8d00u)==0x54200001u);
   assert(word(p,n,0xf8d04u)==0xadac0000u);
   /* Render-derived floor matrices must keep their live owner. */
   assert(word(p,n,0xf8710u)==0u);
   assert(word(p,n,0xf8b94u)==0x12e30066u);
   /* Both snapshot paths bypass the same floor row. */
   assert(word(p,n,0xf9ee0u)==0x1000fff9u);
   assert(word(p,n,0xf9ee4u)==0x24020048u);
   assert(word(p,n,0xf9ec8u)==0x8c680010u);
   /* The relocated camera guard still reads the fixed 0xA0000 history. */
   assert(word(p,n,0xf8974u)==0x24427720u);
   assert(word(p,n,0xf8980u)==0x3c06ffc7u);
   assert(word(p,n,0xf898cu)==0xc46388e0u);
   assert(word(p,n,0xf9d7cu)==0x24440032u);
   assert(word(p,n,0xf9f38u)==0x24440032u);
   assert(word(p,n,0xfa254u)==0x25ad0032u);
   assert(word(p,n,0xf9da0u)==(0x24420000u|((50u-fps)&65535u)));
   for(i=0;i<sizeof(cursor)/sizeof(cursor[0]);i++)
    assert(word(p,n,cursor[i])==word(b,bn,cursor[i]));
   assert(word(p,n,0xf87d8u)==0xace81210u);
  }
 }
 puts("palfeatures: revision guards, 50 Hz simulation quantum, rates, snapshot cursor offsets passed");return 0;
}
