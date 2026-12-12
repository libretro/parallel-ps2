/* Execute actual patched words and original branch delay slots. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../patch_manager/ttt/early_jp_codeopt.h"
static unsigned char data[4096],expected[4096];
static uint32_t regs[32];
static uint32_t word(unsigned version,int enabled,uint32_t a)
{
 const lrps2_patch_write_t* rows;unsigned i;uint32_t bias=version?0x30u:0;
 rows=version?(enabled?ttt_jp200_lz_on:ttt_jp200_lz_off):(enabled?ttt_jp120_lz_on:ttt_jp120_lz_off);
 for(i=0;i<8;i++)if(rows[i].address==a)return rows[i].value;
 a-=bias;if(a==0x423150u)return 0x24840001u;if(a==0x423154u)return 0;if(a==0x423158u)return 0x90e30000u;assert(0);return 0;
}
static void op(uint32_t w)
{
 unsigned code=w>>26,rs=(w>>21)&31u,rt=(w>>16)&31u,rd=(w>>11)&31u;
 int imm=(int)(int16_t)w;uint32_t p=regs[rs]+imm;
 if(!w)return;
 if(code==9)regs[rt]=p;
 else if(code==36){assert(p<sizeof(data));regs[rt]=data[p];}
 else if(code==40){assert(p<sizeof(data));data[p]=(unsigned char)regs[rt];}
 else if(code==0 && (w&63u)==0x21u)regs[rd]=regs[rs]+regs[rt];
 else if(code==0 && (w&63u)==0x2au)regs[rd]=(int32_t)regs[rs]<(int32_t)regs[rt];
 else assert(0);
 regs[0]=0;
}
static void policy(void)
{
 static const uint32_t crcs[8]={0x67454c1eu,0xe84c9242u,0x0dd8941cu,0xd07e8f35u,0x06979f19u,0xd73a8856u,0x40da9bb8u,0x844b58eeu};
 unsigned i;size_t n;const lrps2_patch_write_t* rows;
 for(i=0;i<8;i++){
  const char* serial=i<2?"SLUS-20001":i<4?"SCES-50001":i==5?"SCPS-56002":"SLPS-20015";
  assert(lrps2_patch_manager_ttt_graphics_supported(serial,crcs[i]));
  assert(lrps2_patch_manager_ttt_native_vu1_supported(serial,crcs[i])==(i<6));
  assert(!lrps2_patch_manager_ttt_native_vu1_supported("WRONG",crcs[i]));
 }
 for(i=0;i<2;i++){
  uint32_t crc=i?0x844b58eeu:0x40da9bb8u;
  assert(lrps2_patch_manager_find("SLPS-20015",crc)>=0); /* Typed FPS has an independent verified boot gate. */
  assert(!lrps2_patch_manager_ttt_fps_boot_verified(crc));
  rows=lrps2_patch_manager_ttt_graphics("SLPS-20015",crc,1,&n);assert(rows && n==8);
  assert(!memcmp(rows,i?ttt_jp200_lz_on:ttt_jp120_lz_on,n*sizeof(*rows)));
  rows=lrps2_patch_manager_ttt_graphics("SLPS-20015",crc,0,&n);assert(rows && n==8);
  assert(!memcmp(rows,i?ttt_jp200_lz_off:ttt_jp120_lz_off,n*sizeof(*rows)));
  assert(!lrps2_patch_manager_ttt_graphics("WRONG",crc,1,&n) && n==0);
 }
}
int main(void)
{
 unsigned version,enabled,dist,len,i,steps,cases=0;uint32_t pc,bias,v;
 policy();
 for(version=0;version<2;version++)for(enabled=0;enabled<2;enabled++)
 for(dist=1;dist<=2048;dist++)for(len=1;len<=32;len++){
  for(i=0;i<sizeof(data);i++)data[i]=(unsigned char)((i*197u+dist*11u)^(i>>3));
  memcpy(expected,data,sizeof(data));for(i=0;i<len;i++)expected[2048+i]=expected[2048+i-dist];
  memset(regs,0,sizeof(regs));regs[4]=0x10000;regs[5]=2048;regs[6]=len;regs[7]=2048-dist;
  bias=version?0x30u:0;pc=0x42314cu+bias;steps=0;
  while(pc!=0x423174u+bias){
   assert(pc>=0x42314cu+bias && pc<=0x423170u+bias && steps<300);v=word(version,enabled,pc);
   if(v>>26==4 || v>>26==5){
    int take=regs[(v>>21)&31u]==regs[(v>>16)&31u];if(v>>26==5)take=!take;
    op(word(version,enabled,pc+4));steps+=2;pc=take?pc+4+(int16_t)v*4:pc+8;
   }else{op(v);pc+=4;steps++;}
  }
  assert(steps==(enabled?5*len+5:7*len+3));assert(regs[5]==2048+len && regs[7]==2048+len-dist && regs[4]==0x10001);
  assert(!memcmp(data,expected,sizeof(data)));cases++;
 }
 printf("earlyjplz: %u original/optimized overlap cases; 7n+3 to 5n+5 instructions, exact bytes and guards passed\n",cases);return 0;
}
