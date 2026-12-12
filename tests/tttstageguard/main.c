#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
static uint32_t word(const lrps2_patch_write_t* p,size_t n,uint32_t a)
{
 size_t i;for(i=0;i<n;i++)if(p[i].address==a)return p[i].value;
 return 0;
}
int main(void)
{
 const lrps2_patch_write_t* p;
 size_t n;
 unsigned mode,steps,i,region;
 uint32_t pc,w,op,rs,rt,target,r[32],saved[32];
 for(region=0;region<5;region++) {
 p=lrps2_patch_manager_graphics(lrps2_patch_manager_find(region==4?"SLPS-20015":region>=2?"SCES-50001":"SLUS-20001",region==4?0x06979F19u:region==0?0x67454C1Eu:region==1?0xE84C9242u:region==2?0x0DD8941Cu:0xD07E8F35u),1,&n);
 if(region==4){assert(word(p,n,0x341ca8u)==0x27bdff80u);continue;}
 assert(word(p,n,0x341cd0u)==0x0803fca6u);
 assert(word(p,n,0xff2a0u)==0x0c03fcb6u);
 for(mode=0;mode<32;mode++) {
  for(i=0;i<32;i++)r[i]=saved[i]=0x12340000u+i;
  r[0]=0;r[31]=0xf0000u;pc=0xff2d8u;
  for(steps=0;steps<32;steps++) {
   w=word(p,n,pc);op=w>>26;rs=(w>>21)&31;rt=(w>>16)&31;
   if(op==15)r[rt]=w<<16;
   else if(op==37){assert(r[rs]+(uint32_t)(int32_t)(int16_t)w==(region==4?0x5e5b20u:region>=2?0x5f9b20u:region?0x5f5b20u:0x5f5c20u));r[rt]=mode;}
   else if(op==9)r[rt]=r[rs]+(uint32_t)(int32_t)(int16_t)w;
   else if(op==4||op==2||(!op&&(w&63)==8)) {
    assert(!word(p,n,pc+4));
    target=op==2?(w&0x3ffffffu)*4u:op==4?(r[rs]==r[rt]?pc+4u+(uint32_t)((int32_t)(int16_t)w*4):pc+8u):r[rs];
    pc=target;if(pc==0xff060u||pc==0xf0000u)break;continue;
   }else assert(!w);
   pc+=4;
  }
  assert(steps<32&&pc==(mode==8?0xf0000u:0xff060u));
  for(i=4;i<31;i++)assert(r[i]==saved[i]);
 }
 p=lrps2_patch_manager_graphics(lrps2_patch_manager_find(region==4?"SLPS-20015":region>=2?"SCES-50001":"SLUS-20001",region==4?0x06979F19u:region==0?0x67454C1Eu:region==1?0xE84C9242u:region==2?0x0DD8941Cu:0xD07E8F35u),0,&n);
 assert(word(p,n,region==4?0x341ca8u:0x341cd0u)==0x27bdff80u&&!word(p,n,0xff2d8u));
 }
 return 0;
}
