#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/patch_manager.h"
static unsigned char actual[4096],expected[4096];
static uint32_t regs[32],words[7];
static uint32_t find(int enabled,uint32_t address,uint32_t fallback)
{
 size_t n,i;const lrps2_patch_write_t* p=lrps2_patch_manager_ttt_graphics("SCPS-56002",0xD73A8856u,enabled,&n);
 assert(p && n==6);for(i=0;i<n;i++)if(p[i].address==address)return p[i].value;return fallback;
}
static void operation(uint32_t w)
{
 unsigned op=w>>26,rs=(w>>21)&31u,rt=(w>>16)&31u;int imm=(int)(int16_t)w;uint32_t a;
 if(!w)return;
 if(op==9)regs[rt]=regs[rs]+imm;
 else if(op==36 || op==40){a=regs[rs]+imm;assert(a<sizeof(actual));if(op==36)regs[rt]=actual[a];else actual[a]=(unsigned char)regs[rt];}
 else if(op==0 && (w&63u)==42)regs[(w>>11)&31u]=(int32_t)regs[rs]<(int32_t)regs[rt];
 else assert(0);
 regs[0]=0;
}
static void existing_profiles(void)
{
 static const struct {const char* serial;uint32_t crc;} builds[]={
 {"SLUS-20001",0x67454c1eu},{"SLUS-20001",0xe84c9242u},
 {"SCES-50001",0x0dd8941cu},{"SCES-50001",0xd07e8f35u},{"SLPS-20015",0x06979f19u}};
 unsigned i,enabled;size_t a,b;const lrps2_patch_write_t *x,*y;int index;
 for(i=0;i<sizeof(builds)/sizeof(builds[0]);i++)for(enabled=0;enabled<2;enabled++){
  index=lrps2_patch_manager_find(builds[i].serial,builds[i].crc);assert(index>=0);
  assert(lrps2_patch_manager_ttt_graphics_supported(builds[i].serial,builds[i].crc));
  x=lrps2_patch_manager_graphics(index,enabled,&a);y=lrps2_patch_manager_ttt_graphics(builds[i].serial,builds[i].crc,enabled,&b);assert(x==y && a==b);
 }
 index=lrps2_patch_manager_find("SLUS-20002",0x06ad9ca0u);assert(index>=0);
 assert(lrps2_patch_manager_graphics(index,1,&a) && a);
 assert(!lrps2_patch_manager_ttt_graphics_supported("SLUS-20002",0x06ad9ca0u));
 assert(!lrps2_patch_manager_ttt_graphics("SLUS-20002",0x06ad9ca0u,1,&b) && !b);
}
int main(void)
{
 static const uint32_t original[7]={0x90e30000u,0x24e70001u,0x25290001u,0x0126102au,0xa0a30000u,0x1440fffau,0x24a50001u};
 unsigned mode,dist,len,i,pc,next,steps,cases=0;uint32_t w;size_t n;
 existing_profiles();
 assert(lrps2_patch_manager_find("SCPS-56002",0xD73A8856u)>=0); /* FPS has an independent verified boot gate. */
 assert(!lrps2_patch_manager_ttt_fps_boot_verified(0xD73A8856u));
 assert(lrps2_patch_manager_ttt_graphics_supported("SCPS-56002",0xD73A8856u));
 assert(!lrps2_patch_manager_ttt_graphics_supported("SLPS-20015",0xD73A8856u));
 assert(!lrps2_patch_manager_ttt_graphics_supported("SCPS-56002",0xD73A8857u));
 assert(!lrps2_patch_manager_ttt_graphics("wrong",0xD73A8856u,1,&n) && !n);
 assert(find(0,0x364cfc,0)==0x10c00009u && find(1,0x364cfc,0)==0x00a63021u);
 for(mode=0;mode<2;mode++){
  for(i=0;i<7;i++)words[i]=find(mode,0x364d08u+i*4u,original[i]);
  for(dist=1;dist<=2048;dist++)for(len=1;len<=32;len++){
   for(i=0;i<sizeof(actual);i++)actual[i]=expected[i]=(unsigned char)(i*37u+len*11u);
   for(i=0;i<len;i++)expected[2050+i]=expected[2050-dist+i];
   memset(regs,0,sizeof(regs));regs[5]=2050;regs[7]=2050-dist;regs[6]=mode?2050+len:len;pc=steps=0;
   while(pc<7){assert(++steps<300);w=words[pc];if(w>>26==5){next=regs[(w>>21)&31u]!=regs[(w>>16)&31u]?pc+1+(int16_t)w:pc+2;operation(words[pc+1]);pc=next;}else{operation(w);pc++;}}
   assert(!memcmp(actual,expected,sizeof(actual)));assert(regs[5]==2050+len && regs[7]==2050-dist+len);cases++;
  }
 }
 puts("koreacodeopt: exact CRC policy, reversible words and 131072 forward-overlap cases passed");assert(cases==131072);return 0;
}
