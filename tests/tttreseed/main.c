#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
static uint32_t image[0x100000/4];
static uint32_t loadword(uint32_t a) { assert(!(a&3u) && a<0x100000u); return image[a/4]; }
/* Independent bounded MIPS interpreter: execute the installed guest wrapper,
 * including branch/jump delay slots and its actual planned-phase load. */
static uint32_t run(unsigned phase)
{
 uint32_t r[32],pc=0xfff40u,pending=0;unsigned steps=0,has=0;
 memset(r,0,sizeof(r)); r[31]=0x12345678u;r[29]=0x01fff000u;image[0xfff30u/4]=phase;
 while(pc>=0xfff40u && pc<0xfff68u)
 {
  uint32_t ins=loadword(pc),next=pc+4u,target=0;unsigned op=ins>>26,rs=(ins>>21)&31u,rt=(ins>>16)&31u,branch=0;int16_t imm=(int16_t)ins;
  if(op==15)r[rt]=(ins&65535u)<<16;
  else if(op==13)r[rt]=r[rs]|(ins&65535u);
  else if(op==35)r[rt]=loadword(r[rs]+(int32_t)imm);
  else if(op==4){if(r[rs]==r[rt]){target=pc+4u+(int32_t)imm*4;branch=1;}}
  else if(!op && (ins&63u)==8u){target=r[rs];branch=1;}
  else assert(ins==0);
  r[0]=0;if(has)next=pending;has=branch;pending=target;pc=next;assert(++steps<16);
 }
 assert(!has && r[29]==0x01fff000u && r[31]==0x12345678u);return pc;
}
int main(void)
{
 static const struct {const char* serial;uint32_t crc,tail,helper;int pal;} profiles[]={
 {"SLUS-20001",0x67454c1eu,0x3578e8u,0x35c370u,0},
 {"SLUS-20001",0xe84c9242u,0x357890u,0x35c318u,0},
 {"SLPS-20015",0x06979f19u,0x357850u,0x35c260u,0},
 {"SCES-50001",0x0dd8941cu,0x3578e8u,0x35c388u,1},
 {"SCES-50001",0xd07e8f35u,0x3578e8u,0x35c370u,1}};
 unsigned p,hz;
 for(p=0;p<sizeof(profiles)/sizeof(profiles[0]);p++)
 {
  int ix=lrps2_patch_manager_find(profiles[p].serial,profiles[p].crc);assert(ix>=0);
  for(hz=60;hz<=120;hz+=30)
  {
   const lrps2_patch_write_t* words;size_t n,i;unsigned stub=0,tail=0;uint32_t value=0;
   memset(image,0,sizeof(image));words=lrps2_patch_manager_fps_unlock(ix,hz,&n);assert(words && n);
   for(i=0;i<n;i++)
   {
    if(words[i].address>=0xfff40u && words[i].address<0xfff68u){image[words[i].address/4]=words[i].value;stub++;}
    if(words[i].address==profiles[p].tail){value=words[i].value;tail++;}
   }
   assert(tail==1u);
   if(hz==60 && !profiles[p].pal){assert(!stub && value==(0x08000000u|(profiles[p].helper>>2)));continue;}
   assert(stub==10u && value==0x0803ffd0u);
   assert(run(0)==0x12345678u);assert(run(1)==profiles[p].helper);assert(run(7)==profiles[p].helper);
  }
  { const lrps2_patch_write_t* words;size_t n,i;unsigned found=0;
   words=lrps2_patch_manager_fps_unlock(ix,0,&n);assert(words && n);
   for(i=0;i<n;i++)if(words[i].address==profiles[p].tail){found++;assert(words[i].value==(0x08000000u|(profiles[p].helper>>2)));}
   assert(found==1);
  }
 }
 return 0;
}
