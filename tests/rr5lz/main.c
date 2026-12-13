#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../patch_manager/ridge_racer_v/code_optimizations.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
static unsigned char ram[0x230000], saved[0x230000];
static unsigned writes;
static void put(uint32_t p, uint32_t v) { memcpy(ram+p,&v,4); writes++; }
static const uint32_t native[31] = {
 0x92040000u,0x0000302du,0x26100001u,0x92030000u,0x00042200u,
 0x26100001u,0x00641825u,0x00771024u,0x02c32007u,0x00e2100au,
 0x0184200au,0x10800008u,0x02222823u,0x90a30000u,0x24c60001u,
 0x24a50001u,0x00c4102bu,0xa2230000u,0x1440fffau,0x26310001u,
 0x0214102bu,0x10400003u,0x023e102bu,0x14400005u,0x2529ffffu,
 0x0c088768u,0,0x1000000eu,0x0220102du,0x1d20ffd9u,0x32420001u
};
static unsigned char a[65536], b[65536];
static uint32_t hot_original[7], hot_optimized[7];

/* Execute the emitted words, including each branch delay slot. The
 * following guarded instruction overwrites v0; a2 is caller-clobbered.
 * Both loops must preserve source/destination advancement and memory. */
static unsigned execute(const uint32_t *code, unsigned char *mem,
 unsigned distance, unsigned length, uint32_t *end_source, uint32_t *end_dest)
{
 uint32_t r[32], pc=0, pending=0, next, ins, op, rs, rt, rd, addr;
 unsigned steps=0;
 int branch=0, old_branch, imm;
 memset(r,0,sizeof(r)); r[4]=length; r[5]=16384-distance; r[17]=16384;
 while (pc<28) {
  CHECK(!(pc&3)); CHECK(steps++<300000u);
  ins=code[pc/4];op=ins>>26;rs=(ins>>21)&31;rt=(ins>>16)&31;rd=(ins>>11)&31;
  imm=(int)(ins&65535u);if(imm&32768)imm-=65536;
  next=pc+4;old_branch=branch;branch=0;
  if(old_branch)next=pending;
  if(op==0) {
   if((ins&63)==0x21)r[rd]=r[rs]+r[rt];
   else if((ins&63)==0x2b)r[rd]=r[rs]<r[rt];
   else CHECK(ins==0);
  } else if(op==9)r[rt]=r[rs]+(uint32_t)imm;
  else if(op==0x24 || op==0x28) {
   addr=r[rs]+(uint32_t)imm;CHECK(addr<65536);
   if(op==0x24)r[rt]=mem[addr];else mem[addr]=(unsigned char)r[rt];
  } else if(op==5) {
   CHECK(!old_branch);
   if(r[rs]!=r[rt]) {pending=pc+4+(uint32_t)(imm*4);branch=1;}
  } else CHECK(0);
  r[0]=0;pc=next;
 }
 *end_source=r[5];*end_dest=r[17];return steps;
}
static void copy_case(unsigned distance,unsigned length)
{
 unsigned i,n1,n2;uint32_t s1,d1,s2,d2;
 for(i=0;i<65536;i++)a[i]=(unsigned char)((i*37u+(i>>5)*17u)^0x69u);
 memcpy(b,a,sizeof(a));
 n1=execute(hot_original,a,distance,length,&s1,&d1);
 n2=execute(hot_optimized,b,distance,length,&s2,&d2);
 CHECK(s1==s2 && d1==d2 && d1==16384+length);
 CHECK(!memcmp(a,b,sizeof(a)));
 CHECK(n1==7*length && n2==5*length+2 && n2<=n1);
}
int main(void)
{
 static const uint32_t crcs[3]={0x4f9c7fcfu,0x06ad9ca0u,0x5bbc2f40u};
 static const uint32_t bases[3]={0x221fd4u,0x221f8cu,0x221fccu};
 static const unsigned distances[]={1,2,3,7,8,15,16,31,32,63,64,127,128,255,256,511,512,1023,1024,2047,2048,4095,4096};
 unsigned region,i,j,n;uint32_t base,v;
 for(region=0;region<3;region++) {
  base=bases[region];memset(ram,0xa5,sizeof(ram));
  memcpy(ram+base,native,sizeof(native));v=0x0c000000u|((base-0x234u)>>2);memcpy(ram+base+100,&v,4);
  memcpy(saved,ram,sizeof(ram));writes=0;
  CHECK(rr5_code_apply(crcs[region],0,ram,sizeof(ram),0,0,put)==1 && !writes);
  CHECK(!rr5_code_apply(0,1,ram,sizeof(ram),0,0,put) && !writes);
  CHECK(!rr5_code_apply(crcs[region],1,ram,base+123,0,0,put) && !writes);
  CHECK(rr5_code_apply(crcs[region],1,ram,sizeof(ram),base,0,put)==2 && !writes);
  CHECK(rr5_code_apply(crcs[region],1,ram,sizeof(ram),0,base,put)==2 && !writes);
  CHECK(rr5_code_apply(crcs[region],1,ram,sizeof(ram),0,0,put)==1 && writes==7);
  memcpy(hot_original,native+13,sizeof(hot_original));memcpy(hot_optimized,ram+base+52,sizeof(hot_optimized));
  writes=0;CHECK(rr5_code_apply(crcs[region],1,ram,sizeof(ram),base,base,put)==1 && !writes);
  CHECK(rr5_code_apply(crcs[region],0,ram,sizeof(ram),0,0,put)==1 && writes==7);
  CHECK(!memcmp(ram,saved,sizeof(ram)));
  for(i=0;i<31;i++) {
   ram[base+i*4]^=1;writes=0;
   CHECK(!rr5_code_apply(crcs[region],1,ram,sizeof(ram),0,0,put) && !writes);
   ram[base+i*4]^=1;
  }
  for(i=0;i<7;i++) {
   if(hot_optimized[i]==native[13+i])continue;
   memcpy(ram+base+52+i*4,hot_optimized+i,4);writes=0;
   CHECK(!rr5_code_apply(crcs[region],0,ram,sizeof(ram),0,0,put) && !writes);
   memcpy(ram,saved,sizeof(ram));
  }
 }
 n=0;
 for(i=0;i<sizeof(distances)/sizeof(distances[0]);i++)
  for(j=1;j<=512;j++){copy_case(distances[i],j);n++;}
 for(i=0;i<sizeof(distances)/sizeof(distances[0]);i++){copy_case(distances[i],32768);n++;}
 printf("LZ byte-copy: %u exact MIPS delay-slot cases; three regional guards, restoration, corruption and suspended decoder checks passed\n",n);
 return 0;
}
